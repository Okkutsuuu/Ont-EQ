// Ont-EQ: audio tap for the interface. The audio thread writes both channels of the input and of the
// output into rings; the editor reads them for its spectrum and meters. Lock-free, one writer.
// Part of a derivative of ZLEqualizer (AGPLv3).
#pragma once

#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <memory>

namespace ont {
    class Tap {
    public:
        static constexpr size_t kSize = 65536; // power of two; readers take at most half, so they never meet the writer

        // what a reader hears: both channels summed, one channel, or the mid / side of the pair
        enum Channel { kStereo = 0, kLeft = 1, kRight = 2, kMid = 3, kSide = 4 };

        // how many channels of the buffer are the track itself (the rest is the side-chain); set while audio is stopped
        void setMainChannels(const int n) { main_channels_ = n; }

        template <typename Buffer>
        void pushPre(const Buffer& b) { push(*pre_, b, nullptr); }

        template <typename Buffer>
        void pushPost(const Buffer& b) {
            push(*post_, b, &peak_);
            write_.store(write_.load(std::memory_order_relaxed) + static_cast<size_t>(b.getNumSamples()), std::memory_order_release);
        }

        // copies the newest audio of the input or the output, oldest first: `n` values, each the mean of
        // `stride` samples (n * stride <= kSize / 2)
        void read(const bool post, const int channel, float* dest, const size_t n, const size_t stride = 1) const {
            const auto end = write_.load(std::memory_order_acquire);
            const auto& ring = post ? *post_ : *pre_;
            const auto wl = channel == kRight ? 0.f : channel == kLeft ? 1.f : .5f;
            const auto wr = channel == kLeft ? 0.f : channel == kRight ? 1.f : channel == kSide ? -.5f : .5f;
            const auto scale = 1.f / static_cast<float>(stride);
            auto at = end - n * stride;
            for (size_t i = 0; i < n; ++i) {
                float sum = 0.f;
                for (size_t k = 0; k < stride; ++k, ++at) {
                    sum += wl * ring[0][at & (kSize - 1)].load(std::memory_order_relaxed) + wr * ring[1][at & (kSize - 1)].load(std::memory_order_relaxed);
                }
                dest[i] = sum * scale;
            }
        }

        // peak of each output channel since the last call (linear)
        std::array<float, 2> takePeaks() {
            return {peak_[0].exchange(0.f, std::memory_order_relaxed), peak_[1].exchange(0.f, std::memory_order_relaxed)};
        }

    private:
        using Ring = std::array<std::array<std::atomic<float>, kSize>, 2>; // left, right
        // on the heap: a megabyte is too much to carry inside the processor object
        std::unique_ptr<Ring> pre_{std::make_unique<Ring>()}, post_{std::make_unique<Ring>()};
        std::array<std::atomic<float>, 2> peak_{};
        std::atomic<size_t> write_{0};
        int main_channels_{2};

        template <typename Buffer>
        void push(Ring& ring, const Buffer& b, std::array<std::atomic<float>, 2>* peaks) {
            const auto n = static_cast<size_t>(b.getNumSamples());
            const auto channels = std::min(b.getNumChannels(), main_channels_);
            if (n == 0 || channels <= 0) return;
            const auto start = write_.load(std::memory_order_relaxed);
            const auto* l = b.getReadPointer(0);
            const auto* r = b.getReadPointer(channels > 1 ? 1 : 0);
            float pl = 0.f, pr = 0.f;
            for (size_t i = 0; i < n; ++i) {
                const auto a = static_cast<float>(l[i]), c = static_cast<float>(r[i]);
                ring[0][(start + i) & (kSize - 1)].store(a, std::memory_order_relaxed);
                ring[1][(start + i) & (kSize - 1)].store(c, std::memory_order_relaxed);
                pl = std::max(pl, std::abs(a));
                pr = std::max(pr, std::abs(c));
            }
            if (peaks != nullptr) {
                if (pl > (*peaks)[0].load(std::memory_order_relaxed)) (*peaks)[0].store(pl, std::memory_order_relaxed);
                if (pr > (*peaks)[1].load(std::memory_order_relaxed)) (*peaks)[1].store(pr, std::memory_order_relaxed);
            }
        }
    };
}
