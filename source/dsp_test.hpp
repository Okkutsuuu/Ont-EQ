// Ont-EQ objective DSP test suite, run with `Ont-EQ --dsptest` (standalone binary, no audio device).
// Drives the real processor through its parameters, like a host would, and checks it against math.
// This file is part of a derivative of ZLEqualizer (AGPLv3).
#pragma once

#include <chrono>
#include <cmath>
#include <complex>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <memory>
#include <random>
#include <vector>

#include "PluginProcessor.hpp"

namespace ont_test {
    constexpr double kPi = 3.141592653589793;

    // One processor instance fed mono-identical stereo, rendered in host-sized blocks.
    struct Rig {
        std::unique_ptr<juce::AudioProcessor> proc;
        double sr;
        int block;
        juce::AudioBuffer<float> buf;
        juce::MidiBuffer midi;

        Rig(const double sample_rate, const int block_size)
            : proc(juce::createPluginFilterOfType(juce::AudioProcessor::wrapperType_Standalone)),
              sr(sample_rate), block(block_size), buf(2, block_size) {
            proc->setPlayConfigDetails(2, 2, sr, block);
            proc->prepareToPlay(sr, block);
        }

        ~Rig() { proc->releaseResources(); }

        void set(const juce::String& id, const float v) {
            for (auto* p : proc->getParameters()) {
                if (auto* r = dynamic_cast<juce::RangedAudioParameter*>(p); r != nullptr && r->getParameterID() == id) {
                    r->setValueNotifyingHost(r->convertTo0to1(v));
                    return;
                }
            }
            std::printf("WARN unknown parameter %s\n", id.toRawUTF8());
        }

        // Renders `total` samples and returns the left output. `per_block(i)` runs before block i.
        std::vector<float> render(const int total, const std::function<float(int)>& gen,
                                  const std::function<void(int)>& per_block = nullptr) {
            std::vector<float> out;
            out.reserve(static_cast<size_t>(total));
            for (int start = 0; start < total; start += block) {
                if (per_block) per_block(start / block);
                for (int i = 0; i < block; ++i) {
                    const float x = gen(start + i);
                    buf.setSample(0, i, x);
                    buf.setSample(1, i, x);
                }
                proc->processBlock(buf, midi);
                out.insert(out.end(), buf.getReadPointer(0), buf.getReadPointer(0) + block);
            }
            return out;
        }

        // Renders silence, then waits so the latency update (posted to the message thread) lands.
        void settle(const double seconds = 0.5) {
            render(static_cast<int>(sr * seconds), [](int) { return 0.f; });
            juce::Thread::sleep(80);
        }

        void bell(const int band, const float freq, const float gain, const float q, const int type = 0) {
            const auto b = juce::String(band);
            set("filter_status" + b, 2.f); set("filter_type" + b, static_cast<float>(type));
            set("freq" + b, freq); set("gain" + b, gain); set("q" + b, q);
            set("dynamic_on" + b, 0.f); set("spectral_on" + b, 0.f); set("lr_mode" + b, 0.f);
        }
    };

    // Amplitude of frequency f in v[from, from + n) (Goertzel; n should hold whole cycles).
    inline double amplitude(const std::vector<float>& v, const size_t from, const size_t n, const double f, const double sr) {
        const double w = 2.0 * kPi * f / sr, c = 2.0 * std::cos(w);
        double s1 = 0.0, s2 = 0.0;
        for (size_t i = from; i < from + n && i < v.size(); ++i) {
            const double s0 = v[i] + c * s1 - s2;
            s2 = s1; s1 = s0;
        }
        const double re = s1 - s2 * std::cos(w), im = s2 * std::sin(w);
        return 2.0 * std::sqrt(re * re + im * im) / static_cast<double>(n);
    }

    inline double db(const double x) { return 20.0 * std::log10(std::max(x, 1e-30)); }

    // Analog prototype magnitudes (the ideal the digital filters aim for), x = f / f0.
    inline double targetDb(const int type, const double x, const double gain_db, const double q) {
        const std::complex<double> s(0.0, x);
        const double A = std::pow(10.0, gain_db / 40.0), sa = std::sqrt(A);
        std::complex<double> h;
        switch (type) {
        case 0: h = (s * s + s * (A / q) + 1.0) / (s * s + s / (A * q) + 1.0); break;            // bell
        case 1: h = A * (s * s + s * (sa / q) + A) / (A * s * s + s * (sa / q) + 1.0); break;  // low shelf
        case 3: h = A * (A * s * s + s * (sa / q) + 1.0) / (s * s + s * (sa / q) + A); break;  // high shelf
        default: h = 1.0;
        }
        return db(std::abs(h));
    }

    // 2nd-order RBJ high-pass used to isolate clicks above the test tone.
    struct HighPass {
        double b0, b1, b2, a1, a2, z1 = 0, z2 = 0;
        HighPass(const double f, const double sr) {
            const double w = 2.0 * kPi * f / sr, al = std::sin(w) / (2.0 * 0.7071), c = std::cos(w), a0 = 1.0 + al;
            b0 = (1.0 + c) / 2.0 / a0; b1 = -(1.0 + c) / a0; b2 = b0; a1 = -2.0 * c / a0; a2 = (1.0 - al) / a0;
        }
        double operator()(const double x) {
            const double y = b0 * x + z1;
            z1 = b1 * x - a1 * y + z2; z2 = b2 * x - a2 * y;
            return y;
        }
    };

    // Energy above 8 kHz (8th order) relative to the whole signal, ignoring the first `skip` samples.
    inline double clickDb(const std::vector<float>& v, const double sr, const size_t skip) {
        HighPass h1(8000, sr), h2(8000, sr), h3(8000, sr), h4(8000, sr);
        double e_hp = 0.0, e = 0.0;
        for (size_t i = 0; i < v.size(); ++i) {
            const double y = h4(h3(h2(h1(v[i]))));
            if (i >= skip) { e_hp += y * y; e += static_cast<double>(v[i]) * v[i]; }
        }
        return 10.0 * std::log10((e_hp + 1e-30) / (e + 1e-30));
    }

    class DspTest {
    public:
        static int run() {
            int failures = 0;
            const auto check = [&failures](const bool ok, const juce::String& what) {
                std::printf("%s %s\n", ok ? "PASS" : "FAIL", what.toRawUTF8());
                std::fflush(stdout);
                if (!ok) ++failures;
            };
            const auto info = [](const juce::String& what) { std::printf("INFO %s\n", what.toRawUTF8()); };
            const juce::StringArray structures{"Zero Latency", "Zero Latency (SVF)", "Zero Latency (Parallel)",
                                               "Natural Phase", "Natural Phase (Mixed)", "Linear Phase"};
            const auto tone = [](const double f, const float a, const double sr) {
                return [f, a, sr](const int n) { return a * static_cast<float>(std::sin(2.0 * kPi * f * n / sr)); };
            };

            // ---- 1. frequency response against the analog ideal -----------------------------------
            struct Case { int type; float f0, gain, q; const char* name; };
            const Case cases[] = {{0, 1000.f, 6.f, 1.f, "bell +6 dB 1 kHz Q1"}, {0, 200.f, -9.f, 4.f, "bell -9 dB 200 Hz Q4"},
                                  {0, 8000.f, 4.f, 0.7f, "bell +4 dB 8 kHz Q0.7"},
                                  {1, 120.f, 5.f, 0.7071f, "low shelf +5 dB 120 Hz"}, {3, 6000.f, -4.f, 0.7071f, "high shelf -4 dB 6 kHz"}};
            const double probes[] = {50, 100, 200, 400, 700, 1000, 1500, 2500, 4000, 6000, 8000, 10000};
            for (const int structure : {0, 1, 2, 3, 5}) {
                for (const auto& c : cases) {
                    Rig rig(48000.0, 512);
                    rig.set("total_filter_structure", static_cast<float>(structure));
                    rig.set("total_gain_q_interaction", 0.f);
                    rig.bell(0, c.f0, c.gain, c.q, c.type);
                    rig.settle();
                    double worst = 0.0, worst_f = 0.0;
                    for (const double f : probes) {
                        const auto out = rig.render(static_cast<int>(rig.sr * 1.5), tone(f, 0.25f, rig.sr));
                        const double got = db(amplitude(out, static_cast<size_t>(rig.sr * 0.5), static_cast<size_t>(rig.sr), f, rig.sr) / 0.25);
                        const double err = std::abs(got - targetDb(c.type, f / c.f0, c.gain, c.q));
                        if (err > worst) { worst = err; worst_f = f; }
                    }
                    const double tol = c.type == 0 ? 0.1 : 0.25;
                    if (structure == 2) {
                        info(structures[structure] + ": " + c.name + " differs from the textbook curve by " + juce::String(worst, 2) +
                             " dB at " + juce::String(worst_f, 0) + " Hz (analog-style parallel design)");
                        continue;
                    }
                    check(worst < tol, structures[structure] + ": " + c.name + " within " + juce::String(tol) +
                                       " dB of ideal (worst " + juce::String(worst, 3) + " dB at " + juce::String(worst_f, 0) + " Hz)");
                }
            }

            // ---- 2. same accuracy at other sample rates ---------------------------------------------
            for (const double sr : {44100.0, 96000.0, 192000.0}) {
                Rig rig(sr, 512);
                rig.bell(0, 1000.f, 6.f, 1.f);
                rig.settle();
                double worst = 0.0;
                for (const double f : {250.0, 1000.0, 4000.0, 10000.0}) {
                    const auto out = rig.render(static_cast<int>(sr * 1.5), tone(f, 0.25f, sr));
                    const double got = db(amplitude(out, static_cast<size_t>(sr * 0.5), static_cast<size_t>(sr), f, sr) / 0.25);
                    worst = std::max(worst, std::abs(got - targetDb(0, f / 1000.0, 6.0, 1.0)));
                }
                check(worst < 0.1, "bell accurate at " + juce::String(sr / 1000.0, 1) + " kHz (worst " + juce::String(worst, 3) + " dB)");
            }

            // ---- 3. null test and reported latency, for every filter structure ----------------------
            for (int structure = 0; structure < structures.size(); ++structure) {
                {
                    Rig rig(48000.0, 512);
                    rig.set("total_filter_structure", static_cast<float>(structure));
                    rig.bell(0, 1000.f, 0.f, 1.f); // band on, but flat
                    rig.settle();
                    const int latency = rig.proc->getLatencySamples();
                    std::mt19937 rng(1);
                    std::uniform_real_distribution<float> uni(-0.5f, 0.5f);
                    std::vector<float> in(static_cast<size_t>(rig.sr));
                    for (auto& x : in) x = uni(rng);
                    const auto out = rig.render(static_cast<int>(in.size()), [&](const int n) { return in[static_cast<size_t>(n)]; });
                    double err = 0.0;
                    for (size_t i = static_cast<size_t>(latency) + 4096; i < out.size(); ++i) {
                        err = std::max(err, static_cast<double>(std::abs(out[i] - in[i - static_cast<size_t>(latency)])));
                    }
                    check(db(err) < -90.0, structures[structure] + ": flat band nulls against the input (residual " +
                                           juce::String(db(err), 1) + " dB, latency " + juce::String(latency) + ")");
                }
                {
                    Rig rig(48000.0, 512);
                    rig.set("total_filter_structure", static_cast<float>(structure));
                    rig.bell(0, 1000.f, 6.f, 1.f);
                    rig.settle(0.3);
                    const int latency = rig.proc->getLatencySamples();
                    const auto imp = rig.render(16384, [](const int n) { return n == 0 ? 1.f : 0.f; });
                    size_t peak = 0;
                    for (size_t i = 0; i < imp.size(); ++i) if (std::abs(imp[i]) > std::abs(imp[peak])) peak = i;
                    // Minimum-phase filters peak right away; linear/natural phase ones peak at the reported delay.
                    const bool ok = std::abs(static_cast<int>(peak) - latency) <= 1;
                    check(ok, structures[structure] + ": audio delay matches reported latency (peak " +
                              juce::String(static_cast<int>(peak)) + ", reported " + juce::String(latency) + ")");
                }
            }

            // ---- 4. automation: hard parameter jumps must not click -----------------------------------
            for (const int structure : {0, 1, 3, 5}) {
                for (const bool freq_jumps : {false, true}) {
                    Rig rig(48000.0, 256);
                    rig.set("total_filter_structure", static_cast<float>(structure));
                    rig.bell(0, 1000.f, 0.f, 1.f);
                    rig.settle();
                    const auto out = rig.render(static_cast<int>(rig.sr * 2), tone(1000.0, 0.5f, rig.sr), [&](const int b) {
                        if (freq_jumps) rig.set("freq0", b % 2 ? 2000.f : 500.f);
                        else rig.set("gain0", b % 2 ? 12.f : -12.f);
                    });
                    const double c = clickDb(out, rig.sr, static_cast<size_t>(rig.sr * 0.1));
                    check(c < -60.0, structures[structure] + juce::String(freq_jumps ? ": frequency" : ": gain") +
                                     " jumps every block stay click-free (" + juce::String(c, 1) + " dB above 8 kHz)");
                }
            }
            for (const int structure : {0, 3, 5}) {
                Rig rig(48000.0, 256);
                rig.set("total_filter_structure", static_cast<float>(structure));
                rig.bell(0, 1000.f, 9.f, 1.f);
                rig.settle();
                const auto out = rig.render(static_cast<int>(rig.sr * 2), tone(1000.0, 0.5f, rig.sr), [&](const int b) {
                    if (b % 19 == 0) rig.set("total_bypass", (b / 19) % 2 ? 1.f : 0.f);
                });
                const double c = clickDb(out, rig.sr, static_cast<size_t>(rig.sr * 0.1));
                check(c < -60.0, structures[structure] + ": bypass toggling every 100 ms is click-free (" + juce::String(c, 1) + " dB above 8 kHz)");
            }

            // ---- 4b. Honest Compare: dry signal comes back at the processed signal's loudness --------
            {
                Rig rig(48000.0, 512);
                rig.bell(0, 1000.f, 6.f, 0.7f); // a broad +6 dB boost makes the processed side louder
                rig.settle();
                auto* proc = dynamic_cast<PluginProcessor*>(rig.proc.get());
                proc->getController().setEditorON(true);
                // a 1 kHz tone: K-weighting is flat there, so plain RMS must match exactly
                const auto noise = tone(1000.0, 0.2f, rig.sr);
                const auto wet = rig.render(static_cast<int>(rig.sr * 8), noise);
                proc->getController().setCompare(true);
                const auto dry = rig.render(static_cast<int>(rig.sr * 2), noise);
                proc->getController().setCompare(false);
                proc->getController().setEditorON(false);
                const auto rms = [](const std::vector<float>& v, const size_t from) {
                    double e = 0.0;
                    for (size_t i = from; i < v.size(); ++i) e += static_cast<double>(v[i]) * v[i];
                    return 10.0 * std::log10(e / static_cast<double>(v.size() - from));
                };
                const double diff = rms(dry, static_cast<size_t>(rig.sr)) - rms(wet, wet.size() - static_cast<size_t>(rig.sr));
                const double matched = proc->getController().getCompareGainDB();
                check(std::abs(diff) < 0.3 && std::abs(matched - 6.0) < 0.5, "Honest Compare plays the dry signal at the processed loudness (level difference " +
                                                             juce::String(diff, 2) + " dB, dry raised " + juce::String(matched, 2) + " dB)");
            }

            // ---- 4b2. Compare in Linear Phase: the dry signal is only delayed and level-matched --------
            {
                Rig rig(48000.0, 512);
                rig.set("total_filter_structure", 5.f);
                rig.bell(0, 1000.f, 6.f, 0.7f);
                rig.settle();
                auto* proc = dynamic_cast<PluginProcessor*>(rig.proc.get());
                proc->getController().setEditorON(true);
                std::vector<float> in(static_cast<size_t>(rig.sr * 6));
                std::mt19937 rng(9);
                std::uniform_real_distribution<float> uni(-.2f, .2f);
                for (auto& x : in) x = uni(rng);
                const int latency = rig.proc->getLatencySamples();
                int offset = 0;
                rig.render(static_cast<int>(rig.sr * 3), [&](const int n) { return in[static_cast<size_t>(n)]; });
                offset = static_cast<int>(rig.sr * 3);
                proc->getController().setCompare(true);
                const auto out = rig.render(static_cast<int>(rig.sr * 3), [&](const int n) { return in[static_cast<size_t>(n + offset)]; });
                // the gain is frozen at the moment Compare starts: measure it from the output itself
                double num = 0.0, den = 0.0;
                for (size_t i = static_cast<size_t>(rig.sr * 1.5); i < out.size(); ++i) {
                    const double x = in[i + static_cast<size_t>(offset) - static_cast<size_t>(latency)];
                    num += out[i] * x;
                    den += x * x;
                }
                const double g = num / den;
                proc->getController().setCompare(false);
                proc->getController().setEditorON(false);
                double err = 0.0, ref = 0.0;
                for (size_t i = static_cast<size_t>(rig.sr * 1.5); i < out.size(); ++i) {
                    const auto d = static_cast<double>(out[i]) - g * in[i + static_cast<size_t>(offset) - static_cast<size_t>(latency)];
                    err += d * d;
                    ref += static_cast<double>(out[i]) * out[i];
                }
                const double residual = 10.0 * std::log10(err / ref + 1e-30);
                check(residual < -60.0, "Linear Phase: Compare plays the untouched dry signal, delayed and level-matched (residual " +
                                        juce::String(residual, 1) + " dB)");
            }

            // ---- 4b3. master versions do not nest: session size grows linearly ---------------------
            {
                Rig rig(48000.0, 512);
                auto* proc = dynamic_cast<PluginProcessor*>(rig.proc.get());
                std::vector<size_t> sizes;
                for (int i = 0; i < 6; ++i) {
                    juce::MemoryBlock snap, full;
                    proc->getEQState(snap);
                    juce::ValueTree v("V");
                    v.setProperty("state", snap.toBase64Encoding(), nullptr);
                    proc->ont_extra_.getOrCreateChildWithName("Versions", nullptr).appendChild(v, nullptr);
                    proc->getStateInformation(full);
                    sizes.push_back(full.getSize());
                }
                const double growth_late = static_cast<double>(sizes[5] - sizes[4]), growth_early = static_cast<double>(sizes[1] - sizes[0]);
                check(growth_late < growth_early * 1.2, "saving master versions grows the session linearly (" + juce::String(static_cast<int>(sizes[0])) +
                                                        " -> " + juce::String(static_cast<int>(sizes[5])) + " bytes for 6 versions)");
            }

            // ---- 4c. phase per band: a Minimum band in Linear Phase mode has no pre-ringing ----------
            for (const bool min_phase : {false, true}) {
                Rig rig(48000.0, 512);
                rig.set("total_filter_structure", 5.f);
                rig.bell(0, 100.f, 9.f, 4.f); // narrow low boost: the classic pre-ringing case
                rig.set("band_phase0", min_phase ? 1.f : 0.f);
                rig.settle(0.5);
                const int latency = rig.proc->getLatencySamples();
                const auto imp = rig.render(32768, [](const int n) { return n == 0 ? 1.f : 0.f; });
                double pre = 0.0, total = 0.0;
                for (size_t i = 0; i < imp.size(); ++i) {
                    const double e = static_cast<double>(imp[i]) * imp[i];
                    total += e;
                    if (static_cast<int>(i) < latency - 8) pre += e;
                }
                const double pre_db = 10.0 * std::log10(pre / total + 1e-30);
                const auto sine = rig.render(static_cast<int>(rig.sr * 1.5), tone(100.0, 0.25f, rig.sr));
                const double got = db(amplitude(sine, static_cast<size_t>(rig.sr * 0.5), static_cast<size_t>(rig.sr), 100.0, rig.sr) / 0.25);
                if (min_phase) {
                    check(pre_db < -80.0 && std::abs(got - 9.0) < 0.1, "phase per band: Minimum band has no pre-ringing (" +
                          juce::String(pre_db, 1) + " dB before the peak) and keeps its +9 dB (" + juce::String(got, 2) + " dB)");
                } else {
                    check(pre_db > -40.0, "phase per band: Linear band rings before the peak as expected (" + juce::String(pre_db, 1) + " dB)");
                    // known limit of the fixed FIR length: very narrow low-frequency boosts lose a little
                    info("Linear Phase, narrow +9 dB at 100 Hz measures " + juce::String(got, 2) + " dB (FIR resolution limit)");
                }
            }

            // ---- 4c2. phase per band, three ways: Follow, Minimum, Linear ---------------------------------
            {
                std::vector<float> in(48000);
                {
                    std::mt19937 rng(7);
                    std::uniform_real_distribution<float> uni(-0.4f, 0.4f);
                    for (auto& x : in) x = uni(rng);
                }
                const auto noise = [&in](const int n) { return in[static_cast<size_t>(n) % in.size()]; };
                const auto three = [](Rig& rig, const float phase) {
                    rig.bell(0, 200.f, 6.f, 1.5f); rig.bell(1, 1500.f, -5.f, 3.f); rig.bell(2, 6000.f, -4.f, 0.7f, 3);
                    for (const auto* id : {"band_phase0", "band_phase1", "band_phase2"}) rig.set(id, phase);
                };
                // energy before the main peak of an impulse response, above `hp` Hz, in dB re the impulse (0 = all of it)
                const auto preRing = [](const std::vector<float>& imp, const int latency, const double hp, const double sr) {
                    HighPass h1(hp, sr), h2(hp, sr), h3(hp, sr), h4(hp, sr);
                    double pre = 0.0;
                    for (size_t i = 0; i < imp.size(); ++i) {
                        const double y = hp > 0.0 ? h4(h3(h2(h1(imp[i])))) : static_cast<double>(imp[i]);
                        if (static_cast<int>(i) < latency - 8) pre += y * y;
                    }
                    return 10.0 * std::log10(pre + 1e-30);
                };
                const auto impulse = [](Rig& rig) { return rig.render(32768, [](const int n) { return n == 0 ? 1.f : 0.f; }); };
                const auto worst = [](const std::vector<float>& a, const std::vector<float>& b, const size_t shift) { // a against b delayed by shift
                    double err = 0.0;
                    for (size_t i = shift + 16384; i < a.size(); ++i) err = std::max(err, static_cast<double>(std::abs(a[i] - b[i - shift])));
                    return db(err);
                };
                int linear_latency = 0;
                {   // every band Linear in Zero Latency is the Linear Phase mode
                    Rig a(48000.0, 512), b(48000.0, 512);
                    three(a, 2.f);
                    b.set("total_filter_structure", 5.f); three(b, 0.f);
                    a.settle(); b.settle();
                    linear_latency = b.proc->getLatencySamples();
                    const auto oa = a.render(48000, noise), ob = b.render(48000, noise);
                    const double err = worst(oa, ob, 0);
                    check(err < -90.0 && a.proc->getLatencySamples() == linear_latency && linear_latency > 0,
                          "phase per band: every band Linear in Minimum Phase mode nulls against Linear Phase mode (residual " + juce::String(err, 1) +
                          " dB, latency " + juce::String(a.proc->getLatencySamples()) + " and " + juce::String(linear_latency) + " samples)");
                }
                {   // every band Minimum in Linear Phase is the Minimum Phase mode, late by the latency
                    Rig a(48000.0, 512), b(48000.0, 512);
                    a.set("total_filter_structure", 5.f); three(a, 1.f);
                    three(b, 0.f);
                    a.settle(); b.settle();
                    const auto oa = a.render(48000, noise), ob = b.render(48000, noise);
                    const double err = worst(oa, ob, static_cast<size_t>(a.proc->getLatencySamples()));
                    check(err < -90.0 && b.proc->getLatencySamples() == 0 && a.proc->getLatencySamples() == linear_latency,
                          "phase per band: every band Minimum in Linear Phase mode nulls against Minimum Phase mode (residual " + juce::String(err, 1) +
                          " dB, latency " + juce::String(a.proc->getLatencySamples()) + " and " + juce::String(b.proc->getLatencySamples()) + " samples)");
                }
                {   // mixed, in Minimum Phase mode: band 0 (250 Hz) and band 2 (8 kHz shelf) Linear, band 1 (3 kHz) follows = minimum
                    const auto setup = [](Rig& rig, const float p0, const float p1, const float p2, const bool b0 = true, const bool b1 = true, const bool b2 = true) {
                        if (b0) rig.bell(0, 250.f, 6.f, 1.4f);
                        if (b1) rig.bell(1, 3000.f, -5.f, 2.f);
                        if (b2) rig.bell(2, 8000.f, 3.f, 0.7f, 3);
                        rig.set("band_phase0", p0); rig.set("band_phase1", p1); rig.set("band_phase2", p2);
                        rig.settle();
                    };
                    Rig mixed(48000.0, 512), minimum(48000.0, 512), all_linear(48000.0, 512), without(48000.0, 512);
                    setup(mixed, 2.f, 0.f, 2.f);
                    setup(minimum, 0.f, 0.f, 0.f);
                    setup(all_linear, 2.f, 2.f, 2.f);
                    setup(without, 2.f, 0.f, 2.f, true, false, true); // the two Linear bands alone
                    double worst_db = 0.0, worst_hz = 0.0;
                    for (const double f : {60.0, 125.0, 250.0, 500.0, 1000.0, 2000.0, 3000.0, 4500.0, 8000.0, 14000.0}) {
                        const auto measure = [&](Rig& rig) {
                            const auto out = rig.render(static_cast<int>(rig.sr * 1.5), tone(f, 0.2f, rig.sr));
                            return db(amplitude(out, static_cast<size_t>(rig.sr * 0.5), static_cast<size_t>(rig.sr), f, rig.sr) / 0.2);
                        };
                        const double d = measure(mixed) - measure(minimum); // the minimum-phase chain is the sum of the bands
                        if (std::abs(d) > std::abs(worst_db)) { worst_db = d; worst_hz = f; }
                    }
                    check(std::abs(worst_db) < 0.1 && mixed.proc->getLatencySamples() == linear_latency,
                          "phase per band, mixed: the level is the sum of the bands (worst " + juce::String(worst_db, 3) + " dB at " + juce::String(worst_hz, 0) +
                          " Hz over 10 frequencies), latency " + juce::String(mixed.proc->getLatencySamples()) + " samples");
                    mixed.settle(); minimum.settle(); all_linear.settle();
                    const int lat = mixed.proc->getLatencySamples();
                    // around the Minimum band (1.5 kHz and up, the shelf's share removed by comparing with "without")
                    const double pre_mixed = preRing(impulse(mixed), lat, 1500.0, 48000.0), pre_without = preRing(impulse(without), lat, 1500.0, 48000.0);
                    const double pre_linear = preRing(impulse(all_linear), lat, 1500.0, 48000.0);
                    check(pre_mixed < pre_without + 1.0 && pre_linear > pre_mixed + 10.0,
                          "phase per band, mixed: the Minimum band adds no pre-ringing (above 1.5 kHz: " + juce::String(pre_mixed, 1) + " dB with it, " +
                          juce::String(pre_without, 1) + " dB without it; " + juce::String(pre_linear, 1) + " dB when it is Linear too)");
                    // the whole thing is the Linear bands followed by the Minimum band
                    Rig only_min(48000.0, 512);
                    setup(only_min, 0.f, 0.f, 0.f, false, true, false);
                    const auto direct = mixed.render(48000, noise);
                    const auto first = without.render(48000, noise);
                    const auto second = only_min.render(48000, [&first](const int n) { return first[static_cast<size_t>(n)]; });
                    const double residual = worst(direct, second, 0);
                    check(residual < -90.0, "phase per band, mixed: it nulls against the Linear bands in one instance followed by the Minimum band in a second (residual " + juce::String(residual, 1) + " dB)");
                }
                {   // the mode changes while a correction is already in: the Follow band becomes linear, then minimum again
                    Rig rig(48000.0, 512);
                    rig.bell(0, 250.f, 6.f, 1.4f); rig.bell(1, 3000.f, -5.f, 2.f);
                    rig.set("band_phase0", 2.f);
                    rig.settle();
                    const int lat = rig.proc->getLatencySamples();
                    const double before = preRing(impulse(rig), lat, 1500.0, 48000.0);
                    rig.set("total_filter_structure", 5.f);
                    rig.settle();
                    const double in_linear = preRing(impulse(rig), lat, 1500.0, 48000.0);
                    rig.set("total_filter_structure", 0.f);
                    rig.settle();
                    const double after = preRing(impulse(rig), lat, 1500.0, 48000.0);
                    check(in_linear > before + 10.0 && std::abs(after - before) < 1.0 && rig.proc->getLatencySamples() == lat,
                          "phase per band: a band that follows the mode turns linear and back with it while another band holds the correction in (pre-ringing above 1.5 kHz " +
                          juce::String(before, 1) + ", " + juce::String(in_linear, 1) + ", " + juce::String(after, 1) + " dB)");
                }
                {   // latency: what brings the correction in, and what does not
                    Rig rig(48000.0, 512);
                    rig.bell(0, 250.f, 6.f, 1.4f); rig.bell(1, 3000.f, -5.f, 2.f);
                    rig.settle();
                    juce::String got;
                    bool ok = true;
                    const auto expect = [&](const char* what, const int want) {
                        rig.settle(0.2);
                        const int have = rig.proc->getLatencySamples();
                        ok = ok && have == want;
                        got << (got.isEmpty() ? "" : ", ") << what << " " << have;
                    };
                    expect("no Linear band", 0);
                    rig.set("band_phase0", 2.f); expect("one Linear band", linear_latency);
                    rig.set("filter_status0", 1.f); expect("that band bypassed", linear_latency);
                    rig.set("filter_status0", 2.f); rig.set("dynamic_on0", 1.f); expect("that band dynamic", 0);
                    rig.set("dynamic_on0", 0.f); rig.set("total_filter_structure", 1.f); expect("SVF structure", 0);
                    rig.set("total_filter_structure", 0.f); rig.set("filter_status0", 0.f); expect("that band off", 0);
                    rig.set("filter_status0", 2.f); rig.set("total_filter_structure", 5.f); rig.set("band_phase0", 1.f); rig.set("band_phase1", 1.f);
                    expect("Linear Phase mode with every band Minimum", linear_latency);
                    check(ok, "phase per band, latency in samples: " + got);
                }
                {   // the correction comes in, goes out and comes in again: nothing of the first time may be left in it
                    Rig rig(48000.0, 512);
                    rig.bell(0, 250.f, 6.f, 1.4f);
                    rig.set("band_phase0", 2.f);
                    rig.settle();
                    rig.render(48000, noise);
                    rig.set("band_phase0", 0.f);
                    rig.render(24000, [](int) { return 0.f; });
                    rig.set("band_phase0", 2.f);
                    double left = 0.0;
                    for (const auto v : rig.render(24000, [](int) { return 0.f; })) left = std::max(left, static_cast<double>(std::abs(v)));
                    check(left < 1e-6, "phase per band: a correction that comes in a second time plays nothing of the first time (" + juce::String(db(left + 1e-12), 1) + " dB with silence in)");
                }
                // switching while a tone plays. Reported: energy above 8 kHz re the whole (as in test 4), and the largest step from one
                // sample to the next re the largest step of the tone itself (1 = no step that the tone does not have).
                const auto switching = [&](const char* what, const float structure, const float off, const float on, const double limit) {
                    Rig rig(48000.0, 256);
                    rig.set("total_filter_structure", structure);
                    rig.bell(0, 250.f, 6.f, 1.4f); rig.bell(1, 3000.f, -5.f, 2.f);
                    rig.set("band_phase0", off);
                    rig.settle();
                    const double f = 220.0;
                    const auto out = rig.render(static_cast<int>(rig.sr * 4), tone(f, 0.5f, rig.sr), [&](const int b) {
                        if (b % 94 == 0) rig.set("band_phase0", (b / 94) % 2 ? on : off); // every half second
                    });
                    const auto still = rig.render(static_cast<int>(rig.sr), tone(f, 0.5f, rig.sr));
                    double step = 0.0, base = 0.0;
                    for (size_t i = static_cast<size_t>(rig.sr * 0.1) + 1; i < out.size(); ++i) step = std::max(step, static_cast<double>(std::abs(out[i] - out[i - 1])));
                    for (size_t i = still.size() / 2 + 1; i < still.size(); ++i) base = std::max(base, static_cast<double>(std::abs(still[i] - still[i - 1])));
                    const double c = clickDb(out, rig.sr, static_cast<size_t>(rig.sr * 0.1));
                    check(c < limit, juce::String("phase per band, switched every half second while a tone plays, ") + what + ": " + juce::String(c, 1) +
                                     " dB above 8 kHz, largest step " + juce::String(step / base, 2) + " times the tone's own");
                };
                switching("in Linear Phase mode (latency stays)", 5.f, 0.f, 1.f, -60.0);
                switching("in Minimum Phase mode (latency comes and goes)", 0.f, 0.f, 2.f, -60.0);
                {   // save and reload: one Linear band in Minimum Phase mode, and a Minimum band as an old session stored it (the number 1)
                    juce::MemoryBlock state;
                    std::vector<float> a, b;
                    int lat_a = 0, lat_b = 0;
                    float stored = -1.f;
                    {
                        Rig rig(48000.0, 512);
                        rig.bell(0, 250.f, 6.f, 1.4f); rig.bell(1, 3000.f, -5.f, 2.f);
                        rig.set("band_phase0", 2.f); rig.set("band_phase1", 1.f);
                        rig.settle();
                        rig.proc->getStateInformation(state);
                        lat_a = rig.proc->getLatencySamples();
                        a = rig.render(48000, noise);
                    }
                    {
                        Rig rig(48000.0, 512);
                        rig.proc->setStateInformation(state.getData(), static_cast<int>(state.getSize()));
                        rig.settle();
                        lat_b = rig.proc->getLatencySamples();
                        b = rig.render(48000, noise);
                        for (auto* p : rig.proc->getParameters()) {
                            if (auto* r = dynamic_cast<juce::RangedAudioParameter*>(p); r != nullptr && r->getParameterID() == "band_phase1") stored = r->convertFrom0to1(r->getValue());
                        }
                    }
                    check(worst(a, b, 0) < -100.0 && lat_a == linear_latency && lat_b == lat_a && std::abs(stored - 1.f) < 1e-6f,
                          "phase per band: a saved session reloads with the same sound and latency (difference " + juce::String(worst(a, b, 0), 1) + " dB, latency " +
                          juce::String(lat_a) + " and " + juce::String(lat_b) + "; a Minimum band is stored as " + juce::String(stored, 0) + ")");
                }
                {   // A/B/C/D and master versions: each keeps its own choice, and the latency follows the one that is in
                    Rig rig(48000.0, 512);
                    auto* proc = dynamic_cast<PluginProcessor*>(rig.proc.get());
                    const auto phase = [&rig] {
                        for (auto* p : rig.proc->getParameters()) {
                            if (auto* r = dynamic_cast<juce::RangedAudioParameter*>(p); r != nullptr && r->getParameterID() == "band_phase0") return juce::roundToInt(r->convertFrom0to1(r->getValue()));
                        }
                        return -1;
                    };
                    juce::String got;
                    bool ok = proc != nullptr;
                    const auto expect = [&](const char* what, const int want_phase, const int want_latency) {
                        rig.settle(0.2);
                        ok = ok && phase() == want_phase && rig.proc->getLatencySamples() == want_latency;
                        got << (got.isEmpty() ? "" : ", ") << what << " " << phase() << "/" << rig.proc->getLatencySamples();
                    };
                    if (proc != nullptr) {
                        rig.bell(0, 250.f, 6.f, 1.4f);
                        rig.set("band_phase0", 2.f);
                        expect("A Linear", 2, linear_latency);
                        juce::MemoryBlock version;
                        proc->getEQState(version); // what a master version stores
                        proc->selectSnapshot(2);   // C starts as a copy of A
                        rig.set("band_phase0", 1.f);
                        expect("C Minimum", 1, 0);
                        proc->selectSnapshot(0);
                        expect("back in A", 2, linear_latency);
                        proc->selectSnapshot(2);
                        expect("back in C", 1, 0);
                        proc->loadStateKeepingExtra(version);
                        expect("the version loaded", 2, linear_latency);
                    }
                    check(ok, "phase per band: A/B/C/D snapshots and a version keep the choice (choice/latency: " + got + ")");
                }
            }

            // ---- 4d. a dynamic band's range travels with its gain (user gestures only) --------------
            {
                Rig rig(48000.0, 512);
                rig.bell(0, 1000.f, 6.f, 1.f);
                rig.set("dynamic_on0", 1.f);
                rig.set("target_gain0", 2.f); // range -4 dB
                auto* gain = rig.proc->getParameters()[0];
                juce::RangedAudioParameter* g = nullptr;
                juce::RangedAudioParameter* t = nullptr;
                for (auto* p : rig.proc->getParameters()) {
                    if (auto* r = dynamic_cast<juce::RangedAudioParameter*>(p)) {
                        if (r->getParameterID() == "gain0") g = r;
                        if (r->getParameterID() == "target_gain0") t = r;
                    }
                }
                juce::ignoreUnused(gain);
                bool ok = false, untouched = false;
                juce::WaitableEvent finished;
                juce::MessageManager::callAsync([&] {
                    g->beginChangeGesture();
                    g->setValueNotifyingHost(g->convertTo0to1(-3.f)); // user drags gain down through the old target
                    g->endChangeGesture();
                    ok = std::abs(t->convertFrom0to1(t->getValue()) - (-7.f)) < 0.11f;
                    g->setValueNotifyingHost(g->convertTo0to1(0.f)); // automation-style change: no link
                    untouched = std::abs(t->convertFrom0to1(t->getValue()) - (-7.f)) < 0.11f;
                    finished.signal();
                });
                finished.wait(5000);
                check(ok && untouched, "dragging a dynamic band's gain moves its range with it; automation does not");
            }

            // ---- 4e. a plain dynamic band, set up the way the interface does it, really moves the gain ----
            {
                Rig rig(48000.0, 512);
                rig.bell(0, 1000.f, 0.f, 1.f);
                rig.set("dynamic_on0", 1.f); rig.set("dynamic_bypass0", 0.f); rig.set("dynamic_learn0", 0.f);
                rig.set("side_link0", 1.f); rig.set("threshold0", -30.f); rig.set("target_gain0", -9.f);
                rig.settle();
                const auto measure = [&](const float level) {
                    const auto out = rig.render(static_cast<int>(rig.sr * 3), tone(1000.0, level, rig.sr));
                    return db(amplitude(out, static_cast<size_t>(rig.sr * 2), static_cast<size_t>(rig.sr), 1000.0, rig.sr) / level);
                };
                const double loud = measure(0.5f), quiet = measure(0.001f);
                check(loud < -5.0 && loud > -9.5 && std::abs(quiet) < 0.5,
                      "a dynamic band cuts a loud tone toward its range (" + juce::String(loud, 2) + " dB of -9) and leaves a quiet one alone (" +
                      juce::String(quiet, 2) + " dB)");
            }

            // ---- 5. distortion: clean must be clean; character modes are measured ---------------------
            const juce::StringArray characters{"Clean", "Subtle", "Warm"};
            for (int ch = 0; ch < characters.size(); ++ch) {
                Rig rig(48000.0, 512);
                rig.set("total_character", static_cast<float>(ch));
                rig.bell(0, 1000.f, 0.f, 1.f);
                rig.settle();
                const size_t from = static_cast<size_t>(rig.sr * 0.5), n = static_cast<size_t>(rig.sr);
                const auto out = rig.render(static_cast<int>(rig.sr * 1.5), tone(1000.0, 0.5f, rig.sr));
                const double fund = amplitude(out, from, n, 1000.0, rig.sr);
                double harm = 0.0;
                for (int k = 2; k <= 9; ++k) harm += std::pow(amplitude(out, from, n, 1000.0 * k, rig.sr), 2.0);
                const double thd = db(std::sqrt(harm) / fund);
                if (ch == 0) check(thd < -100.0, "Clean adds no harmonics (THD " + juce::String(thd, 1) + " dB)");
                else info(characters[ch] + " THD of a -6 dBFS 1 kHz tone: " + juce::String(thd, 1) + " dB");
                // aliasing: a 15 kHz tone's 2nd/3rd harmonics fold to 18 kHz and 3 kHz at 48 kHz
                const auto hi = rig.render(static_cast<int>(rig.sr * 1.5), tone(15000.0, 0.7f, rig.sr));
                const double f15 = amplitude(hi, from, n, 15000.0, rig.sr);
                const double alias = db(std::max(amplitude(hi, from, n, 18000.0, rig.sr), amplitude(hi, from, n, 3000.0, rig.sr)) / f15);
                if (ch == 0) check(alias < -100.0, "Clean has no aliasing (" + juce::String(alias, 1) + " dB)");
                else info(characters[ch] + " aliasing of a 15 kHz tone: " + juce::String(alias, 1) + " dB");
            }

            // ---- 5b. switching a band off removes it completely ------------------------------------
            for (const int structure : {0, 3, 4, 5}) {
                for (const int variant : {0, 1, 2}) {
                    Rig rig(48000.0, 512);
                    rig.set("total_filter_structure", static_cast<float>(structure));
                    rig.bell(0, 440.f, 6.f, 1.f, variant == 2 ? 1 : 0);
                    if (variant == 1) rig.set("dynamic_on0", 1.f);
                    rig.settle();
                    rig.set("filter_status0", 0.f);
                    rig.settle(1.0);
                    const auto out = rig.render(static_cast<int>(rig.sr * 1.5), tone(440.0, 0.25f, rig.sr));
                    const double level = db(amplitude(out, static_cast<size_t>(rig.sr * 0.5), static_cast<size_t>(rig.sr), 440.0, rig.sr) / 0.25);
                    const char* names[] = {"bell", "dynamic bell", "low shelf"};
                    check(std::abs(level) < 0.02, structures[structure] + ": a " + names[variant] + " switched off leaves no trace (" +
                                                  juce::String(level, 3) + " dB)");
                }
            }

            // ---- 6. stability: random parameter storms with noise --------------------------------------
            for (const int structure : {0, 3, 5}) {
                Rig rig(48000.0, 128);
                rig.set("total_filter_structure", static_cast<float>(structure));
                std::mt19937 rng(42);
                std::uniform_real_distribution<float> u(0.f, 1.f);
                bool finite = true;
                float peak = 0.f;
                const auto out = rig.render(static_cast<int>(rig.sr * 6), [&](int) { return (u(rng) - 0.5f) * 0.5f; }, [&](int) {
                    const auto b = juce::String(static_cast<int>(u(rng) * 24.f) % 24);
                    rig.set("filter_status" + b, u(rng) < 0.8f ? 2.f : 0.f);
                    rig.set("filter_type" + b, std::floor(u(rng) * 10.f));
                    rig.set("freq" + b, 10.f * std::pow(3000.f, u(rng)));
                    rig.set("gain" + b, -30.f + 60.f * u(rng));
                    rig.set("q" + b, 0.025f * std::pow(1600.f, u(rng)));
                    rig.set("order" + b, std::floor(u(rng) * 7.f));
                    rig.set("dynamic_on" + b, u(rng) < 0.2f ? 1.f : 0.f);
                });
                for (const auto v : out) { finite = finite && std::isfinite(v); peak = std::max(peak, std::abs(v)); }
                for (int i = 0; i < 24; ++i) rig.set("filter_status" + juce::String(i), 0.f);
                rig.settle(1.0);
                // measure after the plug-in's own latency has passed
                const auto after = rig.render(static_cast<int>(rig.sr * 1.5), tone(440.0, 0.25f, rig.sr));
                const double level = db(amplitude(after, static_cast<size_t>(rig.sr * 0.5), static_cast<size_t>(rig.sr), 440.0, rig.sr) / 0.25);
                check(finite && std::abs(level) < 0.05, structures[structure] + ": 6 s of random parameter jumps stay finite and "
                                                        "recover to unity after (" + juce::String(level, 3) + " dB, storm peak " +
                                                        juce::String(peak, 1) + ")");
            }

            // ---- 7. save / reload gives an identical-sounding instance --------------------------------
            {
                juce::MemoryBlock state;
                std::vector<float> a, b;
                const auto noise = [](const int n) {
                    std::mt19937 r(static_cast<unsigned>(n));
                    return std::uniform_real_distribution<float>(-.3f, .3f)(r);
                };
                {
                    Rig rig(48000.0, 512);
                    rig.bell(0, 80.f, 3.f, 0.7f); rig.bell(1, 900.f, -5.f, 3.f); rig.bell(2, 7000.f, 2.f, 0.7f, 3);
                    rig.settle();
                    rig.proc->getStateInformation(state);
                    a = rig.render(48000, noise);
                }
                {
                    Rig rig(48000.0, 512);
                    rig.proc->setStateInformation(state.getData(), static_cast<int>(state.getSize()));
                    rig.settle();
                    b = rig.render(48000, noise);
                }
                double err = 0.0;
                for (size_t i = 4096; i < a.size(); ++i) err = std::max(err, static_cast<double>(std::abs(a[i] - b[i])));
                check(db(err) < -100.0, "saved state reloads and sounds identical (difference " + juce::String(db(err), 1) + " dB)");
            }

            // ---- 7b. session extras: saved with the session, kept across A/B and version loads ------
            {
                juce::MemoryBlock state;
                {
                    Rig rig(48000.0, 512);
                    auto* proc = dynamic_cast<PluginProcessor*>(rig.proc.get());
                    proc->ont_extra_.setProperty("note0", "air", nullptr);
                    proc->ont_extra_.getOrCreateChildWithName("Versions", nullptr).appendChild(juce::ValueTree("V"), nullptr);
                    proc->getStateInformation(state);
                }
                Rig rig(48000.0, 512);
                auto* proc = dynamic_cast<PluginProcessor*>(rig.proc.get());
                proc->setStateInformation(state.getData(), static_cast<int>(state.getSize()));
                const bool restored = proc->ont_extra_.getProperty("note0").toString() == "air"
                                      && proc->ont_extra_.getChildWithName("Versions").getNumChildren() == 1;
                // loading an older version must not wipe the notes and versions made since
                proc->ont_extra_.setProperty("note0", "newer note", nullptr);
                proc->loadStateKeepingExtra(state);
                const bool kept = proc->ont_extra_.getProperty("note0").toString() == "newer note";
                check(restored && kept, "notes and master versions are saved with the session and survive version loads");
            }

            // ---- 7b. the automatic threshold through a pause: silence must not be learned ----------
            for (const double pause : {3.0, 20.0}) {
                Rig rig(48000.0, 512);
                auto* proc = dynamic_cast<PluginProcessor*>(rig.proc.get());
                proc->getController().setEditorON(true);
                rig.bell(0, 1000.f, 0.f, 1.f);
                rig.set("dynamic_on0", 1.f); rig.set("dynamic_bypass0", 0.f); rig.set("dynamic_learn0", 1.f);
                rig.set("side_link0", 1.f); rig.set("threshold0", -40.f); rig.set("target_gain0", -9.f);
                rig.settle();
                // music-like: a tone that swells and falls, so its level has a spread
                const auto music = [&rig](const int n) {
                    const double t = n / rig.sr;
                    return static_cast<float>((0.08 + 0.07 * std::sin(2.0 * kPi * 0.7 * t)) * std::sin(2.0 * kPi * 1000.0 * t));
                };
                const auto quiet = [&rig](const int n) { return static_cast<float>(0.004 * std::sin(2.0 * kPi * 1000.0 * n / rig.sr)); };
                rig.render(static_cast<int>(rig.sr * 5), music);
                const double before = proc->getController().getLearnedThreshold(0);
                rig.render(static_cast<int>(rig.sr * pause), [](int) { return 0.f; });
                const double after = proc->getController().getLearnedThreshold(0);
                rig.render(static_cast<int>(rig.sr * 0.6), quiet); // a quiet passage, one release time long: the band must be at rest
                const double gain = proc->getController().getCurrentGain(0);
                check(std::abs(after - before) < 3.0 && std::abs(gain) < 1.0,
                      "automatic threshold through " + juce::String(pause, 0) + " s of silence: it stays (" + juce::String(before, 1) + " to " + juce::String(after, 1) +
                      " dB) and a quiet passage leaves the band at rest (" + juce::String(gain, 2) + " dB of -9)");
            }
            {   // the host stops sending blocks (transport stop), then plays again
                Rig rig(48000.0, 512);
                auto* proc = dynamic_cast<PluginProcessor*>(rig.proc.get());
                proc->getController().setEditorON(true);
                rig.bell(0, 1000.f, 0.f, 1.f);
                rig.set("dynamic_on0", 1.f); rig.set("dynamic_bypass0", 0.f); rig.set("dynamic_learn0", 1.f);
                rig.set("side_link0", 1.f); rig.set("threshold0", -40.f); rig.set("target_gain0", -9.f);
                rig.settle();
                const auto music = [&rig](const int n) {
                    const double t = n / rig.sr;
                    return static_cast<float>((0.08 + 0.07 * std::sin(2.0 * kPi * 0.7 * t)) * std::sin(2.0 * kPi * 1000.0 * t));
                };
                rig.render(static_cast<int>(rig.sr * 5), music);
                const double before = proc->getController().getLearnedThreshold(0);
                juce::Thread::sleep(300); // nothing arrives
                rig.proc->prepareToPlay(rig.sr, rig.block); // as hosts do before playing again
                rig.render(static_cast<int>(rig.sr * 0.6), [&rig](const int n) { return static_cast<float>(0.004 * std::sin(2.0 * kPi * 1000.0 * n / rig.sr)); });
                const double after = proc->getController().getLearnedThreshold(0), gain = proc->getController().getCurrentGain(0);
                check(std::abs(after - before) < 3.0 && std::abs(gain) < 1.0 && std::isfinite(gain),
                      "automatic threshold through a transport stop: it is kept (" + juce::String(before, 1) + " to " + juce::String(after, 1) + " dB, band at " + juce::String(gain, 2) + " dB)");
            }

            // ---- 7c. a spectral band reduces what stands out inside it, with the automatic threshold ----
            {
                Rig rig(48000.0, 512);
                auto* proc = dynamic_cast<PluginProcessor*>(rig.proc.get());
                proc->getController().setEditorON(true);
                rig.bell(0, 416.f, 0.f, 1.f);
                rig.set("dynamic_on0", 1.f); rig.set("dynamic_bypass0", 0.f); rig.set("dynamic_learn0", 1.f);
                rig.set("side_link0", 1.f); rig.set("threshold0", -40.f); rig.set("target_gain0", -9.f);
                rig.settle();
                // noise at about -40 dBFS with a strong tone inside the band and a weak one outside it
                std::uint32_t seed = 22222u;
                const auto signal = [&](const int n) {
                    seed = seed * 1664525u + 1013904223u;
                    const double noise = (static_cast<double>(seed >> 8) / 8388608.0 - 1.0) * 0.017;
                    return static_cast<float>(noise + 0.004 * std::sin(2.0 * kPi * 416.0 * n / rig.sr) + 0.004 * std::sin(2.0 * kPi * 3000.0 * n / rig.sr));
                };
                const auto measure = [&](const double f, const double level) {
                    const auto out = rig.render(static_cast<int>(rig.sr * 6), signal);
                    return db(amplitude(out, static_cast<size_t>(rig.sr * 4), static_cast<size_t>(rig.sr), f, rig.sr) / level);
                };
                const double plain = measure(416.0, 0.004);
                rig.set("spectral_on0", 1.f);
                rig.render(static_cast<int>(rig.sr), signal);
                const auto out = rig.render(static_cast<int>(rig.sr * 6), signal);
                const double tone = db(amplitude(out, static_cast<size_t>(rig.sr * 4), static_cast<size_t>(rig.sr), 416.0, rig.sr) / 0.004);
                const double outside = db(amplitude(out, static_cast<size_t>(rig.sr * 4), static_cast<size_t>(rig.sr), 3000.0, rig.sr) / 0.004);
                const auto& stage = proc->getController().getSpectralStage();
                int deepest = 0;
                for (int g = 0; g < zlp::SpectralStage::kGrid; ++g) if (stage.applied(0, g) < stage.applied(0, deepest)) deepest = g;
                const double deepest_hz = 20.0 * std::pow(1000.0, static_cast<double>(deepest) / (zlp::SpectralStage::kGrid - 1));
                check(stage.depth(0) > 0.5f && std::abs(std::log2(deepest_hz / 416.0)) < 0.1 && stage.threshold(0) > stage.level(0) - 12.f && stage.threshold(0) < stage.level(0) + 12.f,
                      "the spectral stage reports what it does: depth " + juce::String(stage.depth(0), 2) + ", deepest at " + juce::String(deepest_hz, 0) + " Hz, level " +
                      juce::String(stage.level(0), 1) + " dB against a threshold of " + juce::String(stage.threshold(0), 1) + " dB");
                check(tone < -4.0 && std::abs(outside) < 0.5,
                      "a spectral band with the automatic threshold pulls down the tone inside it (" + juce::String(tone, 2) + " dB of -9; the plain dynamic band gave " +
                      juce::String(plain, 2) + " dB) and leaves 3 kHz alone (" + juce::String(outside, 2) + " dB)");
                // pause and play: 20 s of silence must not move the spectral band's own automatic threshold
                const float th_before = stage.threshold(0);
                bool finite = true;
                for (const auto v : rig.render(static_cast<int>(rig.sr * 20), [](int) { return 0.f; })) finite = finite && std::isfinite(v);
                const float th_silent = stage.threshold(0), level_silent = stage.level(0), depth_silent = stage.depth(0);
                const auto again = rig.render(static_cast<int>(rig.sr * 6), signal);
                for (const auto v : again) finite = finite && std::isfinite(v);
                const double tone_again = db(amplitude(again, static_cast<size_t>(rig.sr * 4), static_cast<size_t>(rig.sr), 416.0, rig.sr) / 0.004);
                check(finite && std::abs(th_silent - th_before) < 1.f && std::isfinite(level_silent) && depth_silent < 0.05f
                      && std::abs(stage.threshold(0) - th_before) < 3.f && std::abs(tone_again - tone) < 1.5,
                      "a spectral band with the automatic threshold through 20 s of silence: threshold " + juce::String(th_before, 1) + " dB before, " +
                      juce::String(th_silent, 1) + " in the silence, " + juce::String(stage.threshold(0), 1) + " after; at rest in the silence (depth " +
                      juce::String(depth_silent, 2) + "); the tone is reduced as before (" + juce::String(tone_again, 2) + " dB against " + juce::String(tone, 2) + ")");
            }

            // ---- 7d. six dynamic bands on top of each other; and side-only audio, silence, audio again ----
            {
                Rig rig(48000.0, 512);
                auto* proc = dynamic_cast<PluginProcessor*>(rig.proc.get());
                proc->getController().setEditorON(true);
                for (int b = 0; b < 6; ++b) {
                    const auto n = juce::String(b);
                    rig.bell(b, 600.f * std::pow(2.f, static_cast<float>(b) / 5.f), 0.f, 1.5f);
                    rig.set("dynamic_on" + n, 1.f); rig.set("dynamic_bypass" + n, 0.f); rig.set("dynamic_learn" + n, 1.f);
                    rig.set("side_link" + n, 1.f); rig.set("threshold" + n, -40.f); rig.set("target_gain" + n, -6.f);
                }
                rig.settle();
                std::uint32_t seed = 99u;
                const auto burst = [&](const int n) { // noise that jumps between quiet and loud four times a second, with gaps of silence
                    seed = seed * 1664525u + 1013904223u;
                    const auto phase = (n / 12000) % 4;
                    return phase == 3 ? 0.f : (static_cast<float>(seed >> 8) / 8388608.f - 1.f) * (phase == 1 ? .5f : .02f);
                };
                double deepest = 0.0; // read while the bursts play, after every block
                bool gains_finite = true;
                const auto out = rig.render(static_cast<int>(rig.sr * 12), burst, [&](int) {
                    for (size_t b = 0; b < 6; ++b) {
                        const double g = proc->getController().getCurrentGain(b);
                        gains_finite = gains_finite && std::isfinite(g);
                        deepest = std::min(deepest, g);
                    }
                });
                bool finite = true;
                double peak = 0.0, tail = 0.0;
                for (size_t k = 0; k < out.size(); ++k) { finite = finite && std::isfinite(out[k]); peak = std::max(peak, static_cast<double>(std::abs(out[k]))); }
                const auto quiet = rig.render(static_cast<int>(rig.sr * 2), [](int) { return 0.f; });
                for (size_t k = quiet.size() / 2; k < quiet.size(); ++k) tail = std::max(tail, static_cast<double>(std::abs(quiet[k])));
                check(finite && gains_finite && peak < 1.5 && tail < 1e-6 && deepest < -1.0 && deepest > -6.5,
                      "six overlapping dynamic bands stay finite and bounded (peak " + juce::String(peak, 3) + " for an input of 0.5, tail " + juce::String(db(tail + 1e-12), 0) +
                      " dB, the deepest any band went while the bursts played: " + juce::String(deepest, 2) + " dB of -6)");
            }
            {
                Rig rig(48000.0, 512);
                rig.bell(0, 2500.f, 3.f, 1.f);
                rig.bell(1, 1000.f, 2.f, 1.f);
                rig.set("lr_mode1", 3.f); rig.set("filter_status1", 1.f); // a bypassed Mid band, as in the interface test that found this
                rig.settle();
                juce::AudioBuffer<float> buf(2, 512);
                juce::MidiBuffer midi;
                bool finite = true;
                const auto pass = [&](const int blocks, const float l, const float r) {
                    for (int b = 0; b < blocks; ++b) {
                        for (int k = 0; k < 512; ++k) {
                            const auto v = static_cast<float>(.2 * std::sin(2.0 * kPi * 50.0 * (b * 512 + k) / 48000.0));
                            buf.setSample(0, k, v * l);
                            buf.setSample(1, k, v * r);
                        }
                        rig.proc->processBlock(buf, midi);
                        for (int k = 0; k < 512; ++k) finite = finite && std::isfinite(buf.getSample(0, k)) && std::isfinite(buf.getSample(1, k));
                    }
                };
                pass(80, 1.f, -1.f); // side only: left and right cancel
                pass(140, 0.f, 0.f); // silence
                rig.set("dynamic_on1", 0.f); rig.set("filter_status1", 0.f); // the Mid band is deleted while nothing plays
                pass(20, 1.f, 1.f);  // sound again
                check(finite, "side-only audio, then silence, then audio: the output stays a number");
            }
            {   // a host or a plugin before this one hands over inf and NaN: nothing of it may stay in the filters
                Rig rig(48000.0, 512);
                rig.bell(0, 1000.f, 6.f, 1.f);
                rig.bell(1, 3000.f, -4.f, 2.f);
                rig.set("dynamic_on1", 1.f); rig.set("threshold1", -40.f); rig.set("target_gain1", -9.f);
                rig.settle();
                juce::AudioBuffer<float> buf(2, 512);
                juce::MidiBuffer midi;
                const auto pass = [&](const int blocks, const float poison) {
                    bool finite = true;
                    for (int b = 0; b < blocks; ++b) {
                        for (int k = 0; k < 512; ++k) {
                            const auto v = static_cast<float>(.2 * std::sin(2.0 * kPi * 1000.0 * (b * 512 + k) / 48000.0));
                            buf.setSample(0, k, v);
                            buf.setSample(1, k, v);
                        }
                        if (poison != 0.f) { buf.setSample(0, 100, poison); buf.setSample(1, 300, -poison); }
                        rig.proc->processBlock(buf, midi);
                        for (int k = 0; k < 512; ++k) finite = finite && std::isfinite(buf.getSample(0, k)) && std::isfinite(buf.getSample(1, k));
                    }
                    return finite;
                };
                const auto before = pass(40, 0.f);
                const auto during = pass(1, std::numeric_limits<float>::quiet_NaN()) & pass(1, std::numeric_limits<float>::infinity());
                const auto after = pass(40, 0.f);
                check(before && during && after, std::string("inf and NaN at the input do not stay in the engine (output a number: before ") + (before ? "yes" : "no") +
                                                 ", in the bad blocks " + (during ? "yes" : "no") + ", after " + (after ? "yes" : "no") + ")");
            }

            // ---- 7e. pre-beta review fixes (app/CODE_REVIEW_2026-11-25.md) ----------------------------
            // review 2: Character keeps the top end; the anti-aliasing must not be a treble cut
            for (const double sr : {44100.0, 48000.0, 96000.0}) {
                for (const int ch : {1, 2}) {
                    Rig rig(sr, 512);
                    rig.set("total_character", static_cast<float>(ch));
                    rig.bell(0, 1000.f, 0.f, 1.f);
                    rig.settle();
                    double worst = 0.0;
                    juce::String at;
                    for (const double f : {5000.0, 10000.0, 15000.0, 20000.0}) {
                        const auto out = rig.render(static_cast<int>(sr), tone(f, 0.1f, sr));
                        const double level = db(amplitude(out, static_cast<size_t>(sr * 0.5), static_cast<size_t>(sr * 0.5), f, sr) / 0.1);
                        if (std::abs(level) >= std::abs(worst)) { worst = level; at = juce::String(f / 1000.0, 0) + " kHz"; }
                    }
                    check(std::abs(worst) < 0.1, characters[ch] + " @ " + juce::String(sr / 1000.0, 1) + " kHz keeps the top end flat at -20 dBFS (worst " +
                                                 juce::String(worst, 2) + " dB at " + at + ")");
                }
            }
            // review 8: SPECTRAL works only on shapes it has a weight for; on the others the band stays a plain dynamic band, without latency
            {
                Rig rig(48000.0, 512);
                rig.bell(0, 1000.f, 0.f, 1.f, 8); // Flat Tilt
                rig.set("dynamic_on0", 1.f); rig.set("dynamic_bypass0", 0.f); rig.set("dynamic_learn0", 0.f); rig.set("side_link0", 1.f);
                rig.set("threshold0", -60.f); rig.set("target_gain0", -6.f);
                rig.settle();
                const auto measure = [&] {
                    const auto out = rig.render(static_cast<int>(rig.sr * 2), tone(5000.0, 0.3f, rig.sr));
                    return db(amplitude(out, static_cast<size_t>(rig.sr), static_cast<size_t>(rig.sr), 5000.0, rig.sr) / 0.3);
                };
                const double plain = measure();
                rig.set("spectral_on0", 1.f);
                rig.settle();
                const double spectral = measure();
                const int latency = rig.proc->getLatencySamples();
                rig.set("filter_type0", 5.f); // Notch: no gain, so nothing spectral either
                rig.settle();
                const int notch_latency = rig.proc->getLatencySamples();
                check(std::abs(plain) > 0.5 && std::abs(spectral - plain) < 0.1 && latency == 0 && notch_latency == 0,
                      "SPECTRAL on a Flat Tilt band keeps its dynamics (" + juce::String(plain, 2) + " dB, with SPECTRAL " + juce::String(spectral, 2) +
                      " dB) and adds no latency (" + juce::String(latency) + ", as a Notch " + juce::String(notch_latency) + " samples)");
            }
            // review 7: a spectral band on Side leaves the middle alone, and works on the side
            {
                Rig rig(48000.0, 512);
                rig.bell(0, 8000.f, 0.f, 1.f);
                rig.set("lr_mode0", 4.f);
                rig.set("dynamic_on0", 1.f); rig.set("dynamic_bypass0", 0.f); rig.set("dynamic_learn0", 0.f); rig.set("side_link0", 1.f);
                rig.set("threshold0", -60.f); rig.set("target_gain0", -6.f); rig.set("spectral_on0", 1.f);
                rig.settle();
                const int latency = rig.proc->getLatencySamples();
                const auto render2 = [&](const float side) { // mid 0.2 plus a side part at 8 kHz; returns left and right
                    std::vector<float> l, r;
                    for (int start = 0; start < static_cast<int>(rig.sr * 3); start += rig.block) {
                        for (int i = 0; i < rig.block; ++i) {
                            const auto s = static_cast<float>(std::sin(2.0 * kPi * 8000.0 * (start + i) / rig.sr));
                            rig.buf.setSample(0, i, (0.2f + side) * s);
                            rig.buf.setSample(1, i, (0.2f - side) * s);
                        }
                        rig.proc->processBlock(rig.buf, rig.midi);
                        l.insert(l.end(), rig.buf.getReadPointer(0), rig.buf.getReadPointer(0) + rig.block);
                        r.insert(r.end(), rig.buf.getReadPointer(1), rig.buf.getReadPointer(1) + rig.block);
                    }
                    return std::pair{l, r};
                };
                const auto from = static_cast<size_t>(rig.sr * 2), n = static_cast<size_t>(rig.sr * 0.5);
                const auto mono = render2(0.f);
                const double mid_only = db(amplitude(mono.first, from, n, 8000.0, rig.sr) / 0.2);
                const auto wide = render2(0.1f);
                std::vector<float> mid(wide.first.size()), side(wide.first.size());
                for (size_t i = 0; i < mid.size(); ++i) { mid[i] = .5f * (wide.first[i] + wide.second[i]); side[i] = .5f * (wide.first[i] - wide.second[i]); }
                const double mid_level = db(amplitude(mid, from, n, 8000.0, rig.sr) / 0.2), side_level = db(amplitude(side, from, n, 8000.0, rig.sr) / 0.1);
                check(latency > 0 && std::abs(mid_only) < 0.2 && std::abs(mid_level) < 0.3 && side_level < -2.0,
                      "a spectral band on Side: mono material untouched (" + juce::String(mid_only, 2) + " dB), with a side part the middle stays (" +
                      juce::String(mid_level, 2) + " dB) and the side goes down (" + juce::String(side_level, 2) + " dB)");
            }
            // review 9 and 10: Compare's dry side carries no Character, and the match includes Character and spectral bands
            {
                Rig rig(48000.0, 512);
                rig.bell(0, 1000.f, 0.f, 1.f);
                rig.set("total_character", 2.f); // Warm
                rig.settle();
                auto* proc = dynamic_cast<PluginProcessor*>(rig.proc.get());
                proc->getController().setEditorON(true);
                rig.render(static_cast<int>(rig.sr * 4), tone(1000.0, 0.5f, rig.sr));
                proc->getController().setCompare(true);
                const auto out = rig.render(static_cast<int>(rig.sr * 2), tone(1000.0, 0.5f, rig.sr));
                proc->getController().setCompare(false);
                proc->getController().setEditorON(false);
                const size_t from = static_cast<size_t>(rig.sr), n = static_cast<size_t>(rig.sr * 0.5);
                double harm = 0.0;
                for (int k = 2; k <= 5; ++k) harm += std::pow(amplitude(out, from, n, 1000.0 * k, rig.sr), 2.0);
                const double thd = db(std::sqrt(harm) / amplitude(out, from, n, 1000.0, rig.sr));
                check(thd < -100.0, "during Compare the dry side carries no Character (THD " + juce::String(thd, 1) + " dB)");
            }
            {
                Rig rig(48000.0, 512);
                rig.bell(0, 2000.f, 0.f, 1.f);
                rig.set("dynamic_on0", 1.f); rig.set("dynamic_bypass0", 0.f); rig.set("dynamic_learn0", 0.f); rig.set("side_link0", 1.f);
                rig.set("threshold0", -60.f); rig.set("target_gain0", -9.f); rig.set("spectral_on0", 1.f);
                rig.settle();
                auto* proc = dynamic_cast<PluginProcessor*>(rig.proc.get());
                proc->getController().setEditorON(true);
                const auto wet = rig.render(static_cast<int>(rig.sr * 8), tone(2000.0, 0.2f, rig.sr));
                proc->getController().setCompare(true);
                const auto dry = rig.render(static_cast<int>(rig.sr * 2), tone(2000.0, 0.2f, rig.sr));
                proc->getController().setCompare(false);
                proc->getController().setEditorON(false);
                const auto rms = [](const std::vector<float>& v, const size_t from) {
                    double e = 0.0;
                    for (size_t i = from; i < v.size(); ++i) e += static_cast<double>(v[i]) * v[i];
                    return 10.0 * std::log10(e / static_cast<double>(v.size() - from));
                };
                const double wet_db = rms(wet, wet.size() - static_cast<size_t>(rig.sr)), diff = rms(dry, static_cast<size_t>(rig.sr)) - wet_db;
                check(wet_db < 10.0 * std::log10(0.02) - 3.0 && std::abs(diff) < 0.5, "Compare matches a spectral band's cut too (processed " + juce::String(wet_db, 1) +
                                                                                     " dB, dry plays " + juce::String(diff, 2) + " dB from it)");
            }
            // review 5 and 20: the four snapshots and a state version are saved with the session
            {
                juce::MemoryBlock state;
                {
                    Rig rig(48000.0, 512);
                    auto* proc = dynamic_cast<PluginProcessor*>(rig.proc.get());
                    rig.bell(3, 1000.f, 3.f, 1.f);
                    proc->selectSnapshot(1);
                    rig.set("gain3", -5.f);
                    proc->selectSnapshot(3);
                    rig.set("gain3", 9.f);
                    proc->selectSnapshot(0);
                    proc->getStateInformation(state);
                }
                const std::unique_ptr<juce::XmlElement> xml(juce::AudioProcessor::getXmlFromBinary(state.getData(), static_cast<int>(state.getSize())));
                const int version = xml != nullptr ? xml->getIntAttribute("ont_state_version", 0) : 0;
                Rig rig(48000.0, 512);
                auto* proc = dynamic_cast<PluginProcessor*>(rig.proc.get());
                proc->setStateInformation(state.getData(), static_cast<int>(state.getSize()));
                const auto& gain = *proc->parameters_.getRawParameterValue("gain3");
                const float a = gain.load();
                proc->selectSnapshot(1);
                const float b = gain.load();
                proc->selectSnapshot(3);
                const float d = gain.load();
                proc->selectSnapshot(2);
                const float c = gain.load(); // never used: starts as a copy of the one that was in
                check(proc->getABIndex() == 2 && std::abs(a - 3.f) < .01f && std::abs(b + 5.f) < .01f && std::abs(d - 9.f) < .01f && std::abs(c - 9.f) < .01f,
                      "A, B and D are saved with the session (gain " + juce::String(a, 1) + ", " + juce::String(b, 1) + ", " + juce::String(d, 1) + "; C as a copy " +
                      juce::String(c, 1) + ")");
                check(version >= 1, "the session carries a state version (" + juce::String(version) + ")");
                // an internal load (a preset, a version, an undo step) must not touch the snapshots
                juce::MemoryBlock eq_only;
                proc->getEQState(eq_only);
                proc->loadStateKeepingExtra(eq_only);
                proc->selectSnapshot(1);
                check(std::abs(gain.load() + 5.f) < .01f, "loading a preset or a version keeps the other snapshots (" + juce::String(gain.load(), 1) + ")");
            }
            // review P3: the host learns the latency before the first block, after prepare and after a state load
            {
                juce::MemoryBlock state;
                int expected = 0;
                {
                    Rig rig(48000.0, 512);
                    rig.set("total_filter_structure", 5.f);
                    rig.settle();
                    expected = rig.proc->getLatencySamples();
                    rig.proc->getStateInformation(state);
                }
                auto fresh = juce::createPluginFilterOfType(juce::AudioProcessor::wrapperType_Standalone);
                fresh->setPlayConfigDetails(2, 2, 48000.0, 512);
                fresh->setStateInformation(state.getData(), static_cast<int>(state.getSize()));
                fresh->prepareToPlay(48000.0, 512);
                const int after_prepare = fresh->getLatencySamples();
                fresh->releaseResources();
                auto other = juce::createPluginFilterOfType(juce::AudioProcessor::wrapperType_Standalone);
                other->setPlayConfigDetails(2, 2, 48000.0, 512);
                other->prepareToPlay(48000.0, 512);
                other->setStateInformation(state.getData(), static_cast<int>(state.getSize()));
                const int after_load = other->getLatencySamples();
                other->releaseResources();
                check(expected > 0 && after_prepare == expected && after_load == expected,
                      "Linear Phase: the latency is known before the first block (" + juce::String(after_prepare) + " after prepare, " + juce::String(after_load) +
                      " after a load, " + juce::String(expected) + " once playing)");
            }
            // review 19: switching SPECTRAL in and out while a tone plays fades instead of cutting
            {
                Rig rig(48000.0, 256);
                rig.bell(0, 1000.f, 0.f, 1.f);
                rig.set("dynamic_on0", 1.f); rig.set("dynamic_bypass0", 0.f); rig.set("dynamic_learn0", 0.f); rig.set("side_link0", 1.f);
                rig.set("threshold0", 0.f); rig.set("target_gain0", -3.f); // at rest: only the switching itself can be heard
                rig.settle();
                const auto out = rig.render(static_cast<int>(rig.sr * 4), tone(220.0, 0.5f, rig.sr), [&](const int b) {
                    if (b % 94 == 0) rig.set("spectral_on0", (b / 94) % 2 ? 1.f : 0.f); // every half second
                });
                const double c = clickDb(out, rig.sr, static_cast<size_t>(rig.sr * 0.1));
                check(c < -60.0, "SPECTRAL switched every half second while a tone plays: " + juce::String(c, 1) + " dB above 8 kHz");
            }
            // review 13: a Tame band's threshold is measured by the plugin (its timer), and undo / redo keep the measured value
            {
                Rig rig(48000.0, 512);
                auto* proc = dynamic_cast<PluginProcessor*>(rig.proc.get());
                const auto onMessageThread = [](std::function<void()> f) { // the history and the measurement belong to the message thread
                    juce::MessageManager::getInstance()->callFunctionOnMessageThread([](void* fn) -> void* { (*static_cast<std::function<void()>*>(fn))(); return nullptr; }, &f);
                };
                onMessageThread([&] {
                    juce::MemoryBlock start;
                    proc->getEQState(start);
                    proc->ont_history_ = {{"Start", start}};
                    proc->ont_history_at_ = 0;
                });
                rig.bell(0, 800.f, 0.f, 2.f);
                rig.set("dynamic_on0", 1.f); rig.set("dynamic_bypass0", 0.f); rig.set("dynamic_learn0", 0.f); rig.set("side_link0", 1.f);
                rig.set("threshold0", 0.f); rig.set("target_gain0", -3.f); rig.set("knee_width0", 4.f);
                onMessageThread([&] { proc->recordStep("Clash tamed"); proc->addTameCalibration(0); });
                std::mt19937 rng(5);
                std::uniform_real_distribution<float> uni(-.05f, .05f);
                for (int k = 0; k < 45; ++k) { // 4.5 s of wall time with noise flowing: the timer measures over 3 s of sound
                    rig.render(static_cast<int>(rig.sr * 0.1), [&](int) { return uni(rng); });
                    juce::Thread::sleep(100);
                }
                float measured = 0.f, before = 0.f, again = 0.f;
                bool waiting = true;
                onMessageThread([&] {
                    const auto& threshold = *proc->parameters_.getRawParameterValue("threshold0");
                    measured = threshold.load();
                    waiting = proc->tameWaiting(0);
                    proc->jumpHistory(0);
                    before = proc->parameters_.getRawParameterValue("filter_status0")->load();
                    proc->jumpHistory(1);
                    again = threshold.load();
                });
                check(!waiting && measured < -1.f && measured > -80.f && before < .5f && std::abs(again - measured) < .01f,
                      "a Tame band gets its threshold from the plugin (" + juce::String(measured, 1) + " dB) and redo brings that value back (" + juce::String(again, 1) + " dB)");
            }
            // review 11 and 12: Match puts its fitted filters on bands with their own slope, at the Q they were fitted with
            {
                bool round_trip = true;
                for (const int type : {0, 1, 2, 3, 4})
                    for (const bool gain_q : {false, true})
                        for (const double q : {0.5, 0.7071, 1.3, 4.0})
                            round_trip = round_trip && std::abs(zlp::effectiveQ(type, zlp::parameterQ(type, q, 6.0, gain_q), 6.0, gain_q) - q) < 1e-9;
                check(round_trip && zlp::orderIndex(1) == 0 && zlp::orderIndex(2) == 1 && zlp::orderIndex(4) == 2 && zlp::orderIndex(16) == 6 && zlp::orderIndex(10) == 4,
                      "Match: the Q set on a band runs at the fitted Q for every shape, and the fitted order maps to its slope");
            }
            // review P2: a host block longer than announced in prepare is processed whole and safely
            if (juce::SystemStats::getEnvironmentVariable("ONT_TEST_LONG_BLOCKS", "1") == "1") {
                Rig rig(48000.0, 256);
                rig.bell(0, 1000.f, 6.f, 1.f);
                rig.settle();
                juce::AudioBuffer<float> big(2, 1024);
                std::vector<float> out;
                for (int k = 0; k < 40; ++k) {
                    for (int i = 0; i < 1024; ++i) for (int c = 0; c < 2; ++c) big.setSample(c, i, 0.2f * static_cast<float>(std::sin(2.0 * kPi * 1000.0 * (k * 1024 + i) / rig.sr)));
                    rig.proc->processBlock(big, rig.midi);
                    out.insert(out.end(), big.getReadPointer(0), big.getReadPointer(0) + 1024);
                }
                const double level = db(amplitude(out, out.size() / 2, out.size() / 4, 1000.0, rig.sr) / 0.2);
                check(std::abs(level - 6.0) < 0.1, "blocks of 1024 after a prepare for 256 are processed whole (+6 dB bell: " + juce::String(level, 2) + " dB)");
            }

            // ---- 8. CPU: 24 active bands ------------------------------------------------------------
            for (const auto& [structure, sr] : std::vector<std::pair<int, double>>{{0, 48000.0}, {0, 96000.0}, {3, 48000.0}, {5, 48000.0}}) {
                Rig rig(sr, 128);
                rig.set("total_filter_structure", static_cast<float>(structure));
                for (int i = 0; i < 24; ++i) rig.bell(i, 30.f * std::pow(600.f, static_cast<float>(i) / 23.f), i % 2 ? 3.f : -3.f, 1.f);
                rig.settle(0.3);
                constexpr int seconds = 10;
                const auto t0 = std::chrono::steady_clock::now();
                rig.render(static_cast<int>(sr * seconds), [](const int n) { return 0.1f * static_cast<float>(std::sin(n * 0.01)); });
                const double used = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
                const double pct = 100.0 * used / seconds;
                check(pct < 25.0, structures[structure] + " @ " + juce::String(sr / 1000.0, 0) + " kHz, 24 bands: " +
                                  juce::String(pct, 2) + "% of one core");
            }

            std::printf("dsptest: %d failure(s)\n", failures);
            return failures == 0 ? 0 : 1;
        }
    };
}
