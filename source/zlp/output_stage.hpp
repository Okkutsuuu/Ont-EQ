// Ont-EQ output stage: Character saturation (Clean / Subtle / Warm) and Output Pan
// (Left/Right balance or Mid/Side balance). Own implementation.
// Part of a derivative of ZLEqualizer (AGPLv3).

#pragma once

#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>

namespace zlp {
    class OutputStage {
    public:
        enum Character { kClean = 0, kSubtle = 1, kWarm = 2 };

        void prepare(const double sample_rate) {
            // 5 Hz DC blocker after the asymmetric shaper, 6 kHz one-pole for Warm's softer harmonics
            dc_coeff_ = std::exp(-2.0 * kPi * 5.0 / sample_rate);
            warm_lp_coeff_ = std::exp(-2.0 * kPi * 6000.0 / sample_rate);
            reset();
        }

        void reset() {
            dc_x_ = {0.0, 0.0};
            dc_y_ = {0.0, 0.0};
            warm_lp_ = {0.0, 0.0};
            adaa_u_ = {0.0, 0.0};
            adaa_x_ = {0.0, 0.0};
            c_pan_ = pan_.load(std::memory_order::relaxed);
        }

        void setCharacter(const int c) { character_.store(c, std::memory_order::relaxed); }
        void setPan(const double p) { pan_.store(p, std::memory_order::relaxed); } // -1 .. 1
        void setPanMidSide(const bool ms) { pan_ms_.store(ms, std::memory_order::relaxed); }

        void process(std::array<double*, 2> buffers, const size_t num_samples) {
            const auto character = character_.load(std::memory_order::relaxed);
            if (character != kClean) {
                const auto& shape = character == kSubtle ? kSubtleShape : kWarmShape;
                for (size_t chan = 0; chan < 2; ++chan) {
                    processCharacter(buffers[chan], num_samples, chan, shape, character == kWarm);
                }
            }
            processPan(buffers, num_samples);
        }

        struct Shape {
            double drive, bias;
        };

        // Asymmetric tanh curve normalised to unity gain at x = 0 (adds mostly 2nd/3rd harmonics).
        static double shapeSample(const double x, const Shape& s) {
            const double t0 = std::tanh(s.drive * s.bias);
            const double slope0 = s.drive * (1.0 - t0 * t0);
            return (std::tanh(s.drive * (x + s.bias)) - t0) / slope0;
        }

        // Ont-EQ: gentler drive than before (Subtle ~ -40 dB THD, Warm ~ -28 dB THD at -6 dBFS)
        static constexpr Shape kSubtleShape{0.5, 0.06};
        static constexpr Shape kWarmShape{1.0, 0.14};

    private:
        static constexpr double kPi = 3.14159265358979323846;
        double dc_coeff_{0.9993}, warm_lp_coeff_{0.45};
        std::array<double, 2> dc_x_{}, dc_y_{}, warm_lp_{}, adaa_u_{}, adaa_x_{};

        // log(cosh(u)), the antiderivative of tanh, written to stay finite for large |u|
        static double logCosh(const double u) {
            const double a = std::abs(u);
            return a + std::log1p(std::exp(-2.0 * a)) - 0.6931471805599453;
        }

        // First-order antiderivative anti-aliasing of tanh: averages tanh over the segment between
        // two samples, which removes most of the harmonics that would fold back below Nyquist.
        static double tanhADAA(const double u, const double u_prev) {
            const double d = u - u_prev;
            if (std::abs(d) < 1e-6) return std::tanh(0.5 * (u + u_prev));
            return (logCosh(u) - logCosh(u_prev)) / d;
        }

        std::atomic<int> character_{kClean};
        std::atomic<double> pan_{0.0};
        std::atomic<bool> pan_ms_{false};
        double c_pan_{0.0};

        void processCharacter(double* data, const size_t n, const size_t chan, const Shape& shape, const bool warm) {
            for (size_t i = 0; i < n; ++i) {
                const double x = data[i];
                const double u = shape.drive * (x + shape.bias);
                const double t0 = std::tanh(shape.drive * shape.bias);
                // The averaged shaper's linear part is the mean of this sample and the one before: a treble cut
                // (2 dB at 10 kHz, 12 dB at 20 kHz at 48 kHz). Adding back half the difference makes that part the
                // sample itself, so only the added harmonics are averaged (and anti-aliased).
                double y = (tanhADAA(u, adaa_u_[chan]) - t0) / (shape.drive * (1.0 - t0 * t0)) + 0.5 * (x - adaa_x_[chan]);
                adaa_u_[chan] = u;
                adaa_x_[chan] = x;
                if (warm) {
                    // keep the dry signal, low-pass only the added harmonics: darker, tube-like colour
                    warm_lp_[chan] = (1.0 - warm_lp_coeff_) * (y - x) + warm_lp_coeff_ * warm_lp_[chan];
                    y = x + warm_lp_[chan];
                }
                // DC blocker removes the offset produced by the asymmetric bias
                const double out = y - dc_x_[chan] + dc_coeff_ * dc_y_[chan];
                dc_x_[chan] = y;
                dc_y_[chan] = out;
                data[i] = out;
            }
        }

        static void panGains(const double p, double& g0, double& g1) {
            g0 = p > 0.0 ? 1.0 - p : 1.0;
            g1 = p < 0.0 ? 1.0 + p : 1.0;
        }

        void processPan(std::array<double*, 2> b, const size_t n) {
            const double target = pan_.load(std::memory_order::relaxed);
            if (std::abs(target) < 1e-6 && std::abs(c_pan_) < 1e-6) {
                c_pan_ = 0.0;
                return;
            }
            const bool ms = pan_ms_.load(std::memory_order::relaxed);
            const double step = n > 0 ? (target - c_pan_) / static_cast<double>(n) : 0.0;
            for (size_t i = 0; i < n; ++i) {
                c_pan_ += step;
                double g0, g1;
                panGains(c_pan_, g0, g1);
                if (ms) {
                    // mid on the left half of the knob, side on the right half
                    const double m = 0.5 * (b[0][i] + b[1][i]) * g0;
                    const double s = 0.5 * (b[0][i] - b[1][i]) * g1;
                    b[0][i] = m + s;
                    b[1][i] = m - s;
                } else {
                    b[0][i] *= g0;
                    b[1][i] *= g1;
                }
            }
            c_pan_ = target;
        }
    };
}
