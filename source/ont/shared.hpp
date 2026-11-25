// Ont-EQ: what every instance in the same host process shares. Each plugin instance registers its
// output here, so one instance can show where it collides with another track.
// Part of a derivative of ZLEqualizer (AGPLv3).
#pragma once

#include <juce_core/juce_core.h>

#include <array>
#include <functional>
#include <memory>
#include <vector>

#include "tap.hpp"

namespace ont::shared {
    constexpr int kPoints = 240; // the analyser's frequency grid
    using Grid = std::array<float, kPoints>;

    struct Info {
        juce::uint32 id;
        juce::String name;
    };

    // called by a processor when it is created / destroyed; `sample_rate` must be safe from any thread
    juce::uint32 add(const Tap* tap, std::function<double()> sample_rate);

    void remove(juce::uint32 id);

    void setName(juce::uint32 id, const juce::String& name);

    // every other live instance
    std::vector<Info> others(juce::uint32 self);

    struct Entry;

    // While a Watch is alive, its instance's output is analysed about 40 times a second. Nothing is
    // analysed that nobody watches. Reading never waits for the analysis thread.
    class Watch {
    public:
        explicit Watch(std::shared_ptr<Entry> entry);

        ~Watch();

        // The newest spectra in dB on the analyser grid: `fast` follows the music, `slow` is the power
        // average of the last 2.5 s of sound. False while the instance is gone or has been silent.
        bool read(Grid& fast, Grid& slow) const;

        juce::uint32 id() const;

    private:
        std::shared_ptr<Entry> entry_;

        JUCE_DECLARE_NON_COPYABLE(Watch)
    };

    // null when there is no such instance
    std::unique_ptr<Watch> watch(juce::uint32 id);
}
