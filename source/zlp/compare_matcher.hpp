// Ont-EQ "Honest Compare": measures the K-weighted loudness of the processed and the dry signal so
// the dry signal can be played back at the same loudness. Louder always sounds better, so an
// unmatched bypass misleads; this one does not. Part of a derivative of ZLEqualizer (AGPLv3).

#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <span>
#include <vector>

#include "../dsp/loudness/k_weighting_filter.hpp"

namespace zlp {
    class CompareMatcher {
    public:
        void prepare(const double sample_rate, const size_t max_num_samples) {
            sample_rate_ = sample_rate;
            for (auto& v : scratch_) v.resize(max_num_samples);
            dry_filter_.prepare(sample_rate, 2);
            wet_filter_.prepare(sample_rate, 2);
            reset();
        }

        void reset() {
            dry_filter_.reset();
            wet_filter_.reset();
            dry_ms_ = wet_ms_ = 0.0;
            gain_ = 1.0;
            gain_db_.store(0.f, std::memory_order::relaxed);
        }

        // dry and wet: two stereo blocks of the same length, measured before they are mixed
        void process(std::array<double*, 2> dry, std::array<double*, 2> wet, const size_t n) {
            if (n == 0 || n > scratch_[0].size()) return;
            const auto measure = [this, n](std::array<double*, 2> src, zldsp::loudness::KWeightingFilter<double>& filter) {
                for (size_t c = 0; c < 2; ++c) std::copy(src[c], src[c] + n, scratch_[c].data());
                std::array<double*, 2> ptrs{scratch_[0].data(), scratch_[1].data()};
                filter.process(ptrs, n);
                double e = 0.0;
                for (size_t c = 0; c < 2; ++c) {
                    for (size_t i = 0; i < n; ++i) e += scratch_[c][i] * scratch_[c][i];
                }
                return e / static_cast<double>(2 * n);
            };
            const auto dry_block = measure(dry, dry_filter_);
            const auto wet_block = measure(wet, wet_filter_);
            // ~3 s exponential average: stable enough to judge, quick enough to follow a song
            const auto a = 1.0 - std::exp(-static_cast<double>(n) / (3.0 * sample_rate_));
            dry_ms_ += a * (dry_block - dry_ms_);
            wet_ms_ += a * (wet_block - wet_ms_);
            if (dry_ms_ > 1e-9 && wet_ms_ > 1e-9) { // hold the last match through silence
                gain_ = std::clamp(std::sqrt(wet_ms_ / dry_ms_), 0.25, 4.0); // +-12 dB at most
                gain_db_.store(static_cast<float>(20.0 * std::log10(gain_)), std::memory_order::relaxed);
            }
        }

        // linear gain that brings the dry signal to the processed signal's loudness
        double getGain() const { return gain_; }

        // thread-safe, for the UI: how much the dry signal is being turned up (+) or down (-)
        float getGainDB() const { return gain_db_.load(std::memory_order::relaxed); }

    private:
        double sample_rate_{48000.0};
        std::array<std::vector<double>, 2> scratch_;
        zldsp::loudness::KWeightingFilter<double> dry_filter_, wet_filter_;
        double dry_ms_{0.0}, wet_ms_{0.0}, gain_{1.0};
        std::atomic<float> gain_db_{0.f};
    };
}
