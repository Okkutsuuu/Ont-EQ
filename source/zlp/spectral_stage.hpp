// Ont-EQ spectral dynamics: for bands with "Spectral" on, the band's dynamic range is applied
// per frequency bin (only the bins that exceed the threshold move), instead of to the whole band.
// STFT: 2048-point, hop 512, sqrt-Hann analysis + synthesis, fixed latency of 2048 samples while
// any spectral band is active. A band works on its own channel (stereo, left, right, mid or side), and
// only on the shapes it has a weight for (zlp::spectralShape). Switching the stage in or out fades over
// 5 ms. Own implementation.
// Part of a derivative of ZLEqualizer (AGPLv3).

#pragma once

#include <juce_audio_processors/juce_audio_processors.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <memory>
#include <vector>

#include "../dsp/fft/zldsp_fft_include.hpp"
#include "../dsp/histogram/histogram.hpp"
#include "zlp_definitions.hpp"

namespace zlp {
    class SpectralStage {
    public:
        static constexpr size_t kOrder = 11;
        static constexpr size_t kSize = size_t(1) << kOrder; // 2048
        static constexpr size_t kHop = kSize / 4;
        static constexpr size_t kBins = kSize / 2 + 1;

        // Reads band settings straight from the plug-in parameters (raw atomics, audio-thread safe).
        void bind(juce::AudioProcessorValueTreeState& p) {
            gain_scale_ = p.getRawParameterValue(PGainScale::kID);
            for (size_t i = 0; i < kBandNum; ++i) {
                const auto s = std::to_string(i);
                auto& b = bands_[i];
                b.status = p.getRawParameterValue(PFilterStatus::kID + s);
                b.dynamic_on = p.getRawParameterValue(PDynamicON::kID + s);
                b.spectral_on = p.getRawParameterValue(PSpectralON::kID + s);
                b.density = p.getRawParameterValue(PSpectralDensity::kID + s);
                b.type = p.getRawParameterValue(PFilterType::kID + s);
                b.freq = p.getRawParameterValue(PFreq::kID + s);
                b.q = p.getRawParameterValue(PQ::kID + s);
                b.gain = p.getRawParameterValue(PGain::kID + s);
                b.target = p.getRawParameterValue(PTargetGain::kID + s);
                b.threshold = p.getRawParameterValue(PThreshold::kID + s);
                b.learn = p.getRawParameterValue(PDynamicLearn::kID + s);
                b.knee = p.getRawParameterValue(PKneeW::kID + s);
                b.attack = p.getRawParameterValue(PAttack::kID + s);
                b.release = p.getRawParameterValue(PRelease::kID + s);
                b.lr = p.getRawParameterValue(PLRMode::kID + s);
            }
        }

        void prepare(const double sample_rate) {
            sample_rate_ = sample_rate;
            fft_ = std::make_unique<zldsp::fft::RFFT<float>>(kOrder);
            frame_.assign(kSize, 0.f);
            re_.assign(kSize, 0.f);
            im_.assign(kSize, 0.f);
            window_.resize(kSize);
            for (size_t i = 0; i < kSize; ++i) {
                const double hann = 0.5 - 0.5 * std::cos(2.0 * kPi * static_cast<double>(i) / kSize);
                window_[i] = static_cast<float>(std::sqrt(hann));
            }
            // measure the FFT round-trip gain once so any normalisation convention works
            std::fill(frame_.begin(), frame_.end(), 0.f);
            frame_[3] = 1.f;
            fft_->forward(frame_.data(), {re_.data(), im_.data()});
            fft_->backward({re_.data(), im_.data()}, frame_.data());
            const double round_trip = frame_[3] != 0.f ? frame_[3] : 1.0;
            // sqrt-Hann squared at 75 % overlap sums to 2
            output_scale_ = static_cast<float>(1.0 / (2.0 * round_trip));
            fade_len_ = std::max(1, static_cast<int>(std::round(0.005 * sample_rate)));
            fade_in_ = fade_len_;
            direct_out_ = 0;
            leave_pos_ = -1;
            // amplitude of a full-scale sine in one bin is about sum(window)/2
            double wsum = 0.0;
            for (const auto w : window_) wsum += w;
            level_norm_ = 2.0 / wsum;
            for (auto& c : channels_) {
                c.input.assign(kSize, 0.0);
                c.output.assign(2 * kSize, 0.0);
            }
            for (auto& v : spec_re_) v.assign(kSize, 0.f);
            for (auto& v : spec_im_) v.assign(kSize, 0.f);
            env_.fill({});
            for (auto& e : env_) e.assign(kBins, 0.0);
            for (auto& v : power_) v.assign(kBins, 0.0);
            for (auto& v : gain_db_) v.assign(kBins, 0.0);
            smoothed_.assign(kBins, 0.0);
            weight_.assign(kBins, 0.0);
            contrib_.assign(kBins, 0.0);
            hist_.assign(kBandNum, zldsp::histogram::Histogram<double>(-80.0, 0.0, 80));
            heard_.fill(0.0);
            held_.fill(-40.0);
            was_learn_.fill(false);
            { // which bins each point of the interface's frequency grid (20 Hz to 20 kHz, log) stands for
                const double step = std::pow(1000.0, 0.5 / (kGrid - 1)), bin_hz = sample_rate / static_cast<double>(kSize);
                for (int g = 0; g < kGrid; ++g) {
                    const double f = 20.0 * std::pow(1000.0, static_cast<double>(g) / (kGrid - 1));
                    const auto nearest = static_cast<size_t>(std::clamp(std::round(f / bin_hz), 1.0, static_cast<double>(kBins - 1)));
                    grid_lo_[static_cast<size_t>(g)] = std::min(nearest, static_cast<size_t>(std::clamp(std::ceil(f / step / bin_hz), 1.0, static_cast<double>(kBins - 1))));
                    grid_hi_[static_cast<size_t>(g)] = std::max(nearest, static_cast<size_t>(std::clamp(std::floor(f * step / bin_hz), 1.0, static_cast<double>(kBins - 1))));
                }
            }
            time_ = 0;
            active_.store(false, std::memory_order::relaxed);
        }

        // ---- what the interface shows for a spectral band (written by the audio thread, read by anyone) ----
        static constexpr int kGrid = 240;

        // the band's level in dB, on the same scale as its threshold
        float level(const size_t band) const { return level_db_[band].load(std::memory_order::relaxed); }

        // the threshold in use, the automatic one included
        float threshold(const size_t band) const { return threshold_db_[band].load(std::memory_order::relaxed); }

        // 0 = nothing is being reduced, 1 = the strongest frequency is at the end of the range
        float depth(const size_t band) const { return depth_[band].load(std::memory_order::relaxed); }

        // the gain in dB the band applies right now around grid point g (20 Hz * 1000 ^ (g / 239))
        float applied(const size_t band, const int g) const { return applied_[band][static_cast<size_t>(g)].load(std::memory_order::relaxed); }

        int getLatency() const { return active_.load(std::memory_order::relaxed) ? static_cast<int>(kSize) : 0; }

        // is any band asking for the stage (reads the parameters only: safe on any thread)
        bool wanted() const { return anySpectralBand(); }

        // Returns true when the active state changed (latency must be re-reported).
        // With bypass the signal still passes through the STFT (same delay) but no gain is applied.
        // Switching in: the direct signal fades out over 5 ms and the stage's input fades in, so after the
        // latency the delayed signal starts with a fade, not an edge. Switching out: the delayed signal
        // cross-fades into the direct one over 5 ms (what was still in the delay is skipped).
        bool process(std::array<double*, 2> buffers, const size_t num_samples, const bool bypass = false) {
            const bool want = anySpectralBand();
            bypass_ = bypass;
            bool changed = false;
            const bool active = active_.load(std::memory_order::relaxed);
            if (want && !active) {
                active_.store(true, std::memory_order::relaxed);
                changed = true;
                for (auto& c : channels_) {
                    std::fill(c.input.begin(), c.input.end(), 0.0);
                    std::fill(c.output.begin(), c.output.end(), 0.0);
                }
                for (auto& e : env_) std::fill(e.begin(), e.end(), 0.0);
                fade_in_ = 0;
                direct_out_ = fade_len_;
                leave_pos_ = -1;
            } else if (!want && active && leave_pos_ < 0) {
                leave_pos_ = 0; // a fade out, once started, runs to its end
            }
            if (!active_.load(std::memory_order::relaxed)) return changed;

            const auto fade = static_cast<double>(fade_len_);
            for (size_t i = 0; i < num_samples; ++i) {
                const size_t in_pos = time_ % kSize;
                const size_t out_pos = time_ % (2 * kSize);
                const double in_gain = fade_in_ < fade_len_ ? static_cast<double>(fade_in_ + 1) / fade : 1.0;
                const double direct = direct_out_ > 0 ? static_cast<double>(direct_out_ - 1) / fade : 0.0;
                const double leave = leave_pos_ >= 0 ? static_cast<double>(leave_pos_ + 1) / fade : 0.0;
                for (size_t ch = 0; ch < 2; ++ch) {
                    auto& c = channels_[ch];
                    const double x = buffers[ch][i];
                    c.input[in_pos] = x * in_gain;
                    double y = c.output[out_pos] + x * direct;
                    if (leave_pos_ >= 0) y += (x - y) * leave;
                    buffers[ch][i] = y;
                    c.output[out_pos] = 0.0;
                }
                if (fade_in_ < fade_len_) ++fade_in_;
                if (direct_out_ > 0) --direct_out_;
                ++time_;
                if (time_ % kHop == 0) processFrame();
                if (leave_pos_ >= 0 && ++leave_pos_ >= fade_len_) { // faded out: the rest of the block is the direct signal
                    leave_pos_ = -1;
                    active_.store(false, std::memory_order::relaxed);
                    return true;
                }
            }
            return changed;
        }

    private:
        static constexpr double kPi = 3.14159265358979323846;

        struct BandRefs {
            std::atomic<float>*status{}, *dynamic_on{}, *spectral_on{}, *density{}, *type{}, *freq{}, *q{},
                *gain{}, *target{}, *threshold{}, *knee{}, *attack{}, *release{}, *learn{}, *lr{};
        };

        struct Channel {
            std::vector<double> input, output;
        };

        std::array<BandRefs, kBandNum> bands_{};
        std::atomic<float>* gain_scale_{};
        std::unique_ptr<zldsp::fft::RFFT<float>> fft_;
        std::vector<float> frame_, re_, im_, window_;
        std::array<Channel, 2> channels_{};
        std::array<std::vector<double>, kBandNum> env_{};
        // per channel view (stereo, left, right, mid, side): detection power and the gain applied, per bin
        std::array<std::vector<double>, 5> power_{}, gain_db_{};
        std::array<bool, 5> have_power_{};
        std::vector<double> smoothed_, weight_, contrib_;
        std::vector<zldsp::histogram::Histogram<double>> hist_; // per band: its level over time, for the automatic threshold
        std::array<double, kBandNum> heard_{}, held_{};
        std::array<bool, kBandNum> was_learn_{};
        std::array<std::atomic<float>, kBandNum> level_db_{}, threshold_db_{}, depth_{};
        std::array<std::array<std::atomic<float>, kGrid>, kBandNum> applied_{};
        std::array<size_t, kGrid> grid_lo_{}, grid_hi_{};
        std::array<std::vector<float>, 2> spec_re_{}, spec_im_{};
        double sample_rate_{48000.0}, level_norm_{1.0};
        float output_scale_{1.f};
        size_t time_{0};
        std::atomic<bool> active_{false};
        bool bypass_{false};
        int fade_len_{240}, fade_in_{240}, direct_out_{0}, leave_pos_{-1};

        static float ld(const std::atomic<float>* a) { return a != nullptr ? a->load(std::memory_order::relaxed) : 0.f; }

        bool isSpectral(const BandRefs& b) const {
            return b.status != nullptr && ld(b.status) > 1.5f && ld(b.dynamic_on) > .5f && ld(b.spectral_on) > .5f
                   && spectralShape(static_cast<int>(std::round(ld(b.type))));
        }

        // the detection power of one channel view, worked out once per frame when a band needs it
        const std::vector<double>& viewPower(const int view) {
            auto& p = power_[static_cast<size_t>(view)];
            if (have_power_[static_cast<size_t>(view)]) return p;
            have_power_[static_cast<size_t>(view)] = true;
            const auto& lr = spec_re_[0], &li = spec_im_[0], &rr = spec_re_[1], &ri = spec_im_[1];
            for (size_t k = 0; k < kBins; ++k) {
                const double a_re = lr[k], a_im = li[k], b_re = rr[k], b_im = ri[k];
                switch (view) {
                case 1: p[k] = a_re * a_re + a_im * a_im; break;
                case 2: p[k] = b_re * b_re + b_im * b_im; break;
                case 3: p[k] = .25 * ((a_re + b_re) * (a_re + b_re) + (a_im + b_im) * (a_im + b_im)); break;
                case 4: p[k] = .25 * ((a_re - b_re) * (a_re - b_re) + (a_im - b_im) * (a_im - b_im)); break;
                default: p[k] = .5 * (a_re * a_re + a_im * a_im + b_re * b_re + b_im * b_im); break;
                }
            }
            return p;
        }

        bool anySpectralBand() const {
            for (const auto& b : bands_) {
                if (isSpectral(b)) return true;
            }
            return false;
        }

        // How much of the band's dynamic action reaches a bin (0..1), from the band shape.
        static double bandWeight(const int type, const double f, const double f0, const double q) {
            const double oct = std::log2(std::max(f, 1.0) / f0);
            switch (type) {
            case 0: case 5: case 6: { // Bell, Notch, Band Pass: Gaussian in octaves with the band's width
                const double bw_oct = 2.0 * std::asinh(1.0 / (2.0 * std::max(q, 0.025))) / std::log(2.0);
                const double sigma = std::max(bw_oct / 2.355, 0.02);
                return std::exp(-0.5 * (oct / sigma) * (oct / sigma));
            }
            case 1: return 1.0 / (1.0 + std::exp2(2.0 * oct)); // Low Shelf
            case 3: case 7: return 1.0 - 1.0 / (1.0 + std::exp2(2.0 * oct)); // High Shelf, Tilt Shelf
            default: return 0.0;
            }
        }

        void processFrame() {
            // spectra of both channels
            for (size_t ch = 0; ch < 2; ++ch) {
                auto& c = channels_[ch];
                const size_t start = time_ % kSize; // oldest sample of the last kSize
                for (size_t j = 0; j < kSize; ++j) {
                    frame_[j] = static_cast<float>(c.input[(start + j) % kSize]) * window_[j];
                }
                fft_->forward(frame_.data(), {spec_re_[ch].data(), spec_im_[ch].data()});
            }
            have_power_.fill(false);
            for (auto& v : gain_db_) std::fill(v.begin(), v.end(), 0.0);
            if (bypass_) {
                resynthesise();
                return;
            }
            const double scale = ld(gain_scale_) / 100.0;
            const double hop_seconds = static_cast<double>(kHop) / sample_rate_;
            const double bin_hz = sample_rate_ / static_cast<double>(kSize);

            for (size_t band = 0; band < kBandNum; ++band) {
                const auto& b = bands_[band];
                if (!isSpectral(b)) continue;
                const int type = static_cast<int>(std::round(ld(b.type)));
                const int view = std::clamp(static_cast<int>(std::round(ld(b.lr))), 0, 4);
                const auto& power = viewPower(view);
                auto& gain_db = gain_db_[static_cast<size_t>(view)];
                const double f0 = ld(b.freq), q = ld(b.q);
                const double range_db = (ld(b.target) - ld(b.gain)) * scale;
                const double knee = std::max(1.0, static_cast<double>(ld(b.knee)));
                const double attack = std::exp(-hop_seconds / std::max(1e-3, ld(b.attack) * 1e-3));
                const double release = std::exp(-hop_seconds / std::max(1e-3, ld(b.release) * 1e-3));
                // density 0..100: low = wide triggering regions (more smoothing across bins)
                const auto half_width = static_cast<size_t>(std::round(1.0 + (1.0 - ld(b.density) / 100.0) * 12.0));
                double running = 0.0;
                size_t lo = 0, hi = 0;
                for (size_t k = 0; k < kBins; ++k) { // moving average of power over +-half_width bins
                    const size_t want_hi = std::min(kBins - 1, k + half_width);
                    const size_t want_lo = k > half_width ? k - half_width : 0;
                    while (hi <= want_hi) running += power[hi++];
                    while (lo < want_lo) running -= power[lo++];
                    smoothed_[k] = std::max(0.0, running) / static_cast<double>(hi - lo);
                }
                // The band's own level, on the scale of the normal detector and of the threshold bar: the mean
                // square of the part of the signal the band covers, both channels. (It used to compare each
                // bin's own level with the threshold: a different scale, far below any threshold set by ear or
                // by the automatic threshold, so on normal material nothing was ever reduced.)
                double band_power = 0.0, weight = 0.0, mean = 0.0;
                for (size_t k = 1; k < kBins; ++k) {
                    const double w = bandWeight(type, static_cast<double>(k) * bin_hz, f0, q);
                    weight_[k] = w;
                    band_power += w * power[k];
                    weight += w;
                    mean += w * smoothed_[k];
                }
                mean = weight > 0.0 ? mean / weight : 0.0;
                const double band_level = 10.0 * std::log10(8.0 * band_power / (static_cast<double>(kSize) * static_cast<double>(kSize)) + 1e-20);
                // the automatic threshold: the band's median level, learned from sound only, then held
                const bool learn = ld(b.learn) > .5f;
                if (learn != was_learn_[band]) {
                    was_learn_[band] = learn;
                    hist_[band].reset();
                    heard_[band] = 0.0;
                    held_[band] = -40.0;
                }
                if (learn && band_level > -70.0) {
                    hist_[band].setDecay(std::pow(0.9, hop_seconds));
                    hist_[band].push(band_level);
                    heard_[band] += hop_seconds;
                    const double median = hist_[band].getPercentile(0.5);
                    if (heard_[band] < 8.0 || std::abs(median - held_[band]) > 6.0) held_[band] = std::clamp(median, -70.0, 0.0);
                }
                const double threshold = learn ? held_[band] + ld(b.threshold) + 40.0 : static_cast<double>(ld(b.threshold));
                auto& env = env_[band];
                double deepest = 0.0;
                for (size_t k = 1; k < kBins; ++k) {
                    const double w = weight_[k];
                    contrib_[k] = 0.0;
                    if (w < 1e-3) {
                        env[k] *= release;
                        continue;
                    }
                    // a frequency at the band's average sits at the band's level; what stands out stands above it
                    const double level = band_level + 10.0 * std::log10((smoothed_[k] + 1e-30) / (mean + 1e-30));
                    const double amount = std::clamp((level - threshold) / knee + 0.5, 0.0, 1.0);
                    const double coeff = amount > env[k] ? attack : release;
                    env[k] = coeff * env[k] + (1.0 - coeff) * amount;
                    contrib_[k] = range_db * env[k] * w;
                    gain_db[k] += contrib_[k];
                    deepest = std::max(deepest, env[k] * w);
                }
                level_db_[band].store(static_cast<float>(band_level), std::memory_order::relaxed);
                threshold_db_[band].store(static_cast<float>(threshold), std::memory_order::relaxed);
                depth_[band].store(static_cast<float>(deepest), std::memory_order::relaxed);
                for (size_t g = 0; g < static_cast<size_t>(kGrid); ++g) { // the strongest change among the bins the grid point stands for
                    double v = 0.0;
                    for (size_t k = grid_lo_[g]; k <= grid_hi_[g]; ++k) if (std::abs(contrib_[k]) > std::abs(v)) v = contrib_[k];
                    applied_[band][g].store(static_cast<float>(v), std::memory_order::relaxed);
                }
            }
            resynthesise();
        }

        // apply the gains of each channel view, inverse FFT and overlap-add into the output queue:
        // stereo and left / right first, then mid / side
        void resynthesise() {
            auto &lr = spec_re_[0], &li = spec_im_[0], &rr = spec_re_[1], &ri = spec_im_[1];
            for (size_t k = 0; k < kBins; ++k) {
                const double st = gain_db_[0][k], l = st + gain_db_[1][k], r = st + gain_db_[2][k], m = gain_db_[3][k], s = gain_db_[4][k];
                if (l != 0.0) {
                    const auto g = static_cast<float>(std::pow(10.0, l / 20.0));
                    lr[k] *= g;
                    li[k] *= g;
                }
                if (r != 0.0) {
                    const auto g = static_cast<float>(std::pow(10.0, r / 20.0));
                    rr[k] *= g;
                    ri[k] *= g;
                }
                if (m != 0.0 || s != 0.0) {
                    const auto gm = static_cast<float>(std::pow(10.0, m / 20.0)), gs = static_cast<float>(std::pow(10.0, s / 20.0));
                    const float m_re = .5f * (lr[k] + rr[k]) * gm, m_im = .5f * (li[k] + ri[k]) * gm;
                    const float s_re = .5f * (lr[k] - rr[k]) * gs, s_im = .5f * (li[k] - ri[k]) * gs;
                    lr[k] = m_re + s_re;
                    li[k] = m_im + s_im;
                    rr[k] = m_re - s_re;
                    ri[k] = m_im - s_im;
                }
            }
            for (size_t ch = 0; ch < 2; ++ch) {
                fft_->backward({spec_re_[ch].data(), spec_im_[ch].data()}, frame_.data());
                auto& out = channels_[ch].output;
                // frame sample j belongs to input time (time_ - kSize + j) and is played kSize later
                for (size_t j = 0; j < kSize; ++j) {
                    out[(time_ + j) % (2 * kSize)] += static_cast<double>(frame_[j] * window_[j] * output_scale_);
                }
            }
        }
    };
}
