// Copyright (C) 2026 - zsliu98
// This file is part of ZLEqualizer
//
// ZLEqualizer is free software: you can redistribute it and/or modify it under the terms of the GNU Affero General Public License Version 3 as published by the Free Software Foundation.
//
// ZLEqualizer is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU Affero General Public License for more details.
//
// You should have received a copy of the GNU Affero General Public License along with ZLEqualizer. If not, see <https://www.gnu.org/licenses/>.

#pragma once

#include <juce_audio_processors/juce_audio_processors.h>

#include "zlp/zlp.hpp"
#include "state/state.hpp"
#include "zlp/range_link.hpp"
#include "ont/tap.hpp"
#include "ont/shared.hpp"

namespace ont {
    // Ont-EQ per-session extras that are not EQ settings: UI mode, band notes, stepped mode, master versions,
    // target, window size. The interface uses them on the message thread; a host may save or load the session
    // on any thread. So every access goes through one lock (held only while the tree is read or copied).
    class SessionExtra {
    public:
        juce::var getProperty(const juce::Identifier& name, const juce::var& fallback = {}) const {
            const juce::ScopedLock sl(lock_);
            return tree_.getProperty(name, fallback);
        }

        void setProperty(const juce::Identifier& name, const juce::var& value, juce::UndoManager* = nullptr) {
            const juce::ScopedLock sl(lock_);
            tree_.setProperty(name, value, nullptr);
        }

        void removeProperty(const juce::Identifier& name, juce::UndoManager* = nullptr) {
            const juce::ScopedLock sl(lock_);
            tree_.removeProperty(name, nullptr);
        }

        juce::ValueTree createCopy() const {
            const juce::ScopedLock sl(lock_);
            return tree_.createCopy();
        }

        void copyPropertiesAndChildrenFrom(const juce::ValueTree& source, juce::UndoManager* = nullptr) {
            const juce::ScopedLock sl(lock_);
            tree_.copyPropertiesAndChildrenFrom(source, nullptr);
        }

        // a child list (the master versions): what it returns shares the tree, so hold lock() while using it
        juce::ValueTree getOrCreateChildWithName(const juce::Identifier& name, juce::UndoManager* = nullptr) {
            const juce::ScopedLock sl(lock_);
            return tree_.getOrCreateChildWithName(name, nullptr);
        }

        juce::ValueTree getChildWithName(const juce::Identifier& name) const {
            const juce::ScopedLock sl(lock_);
            return tree_.getChildWithName(name);
        }

        juce::CriticalSection& lock() const { return lock_; }

    private:
        mutable juce::CriticalSection lock_;
        juce::ValueTree tree_{"OntExtra"};
    };
}

class PluginProcessor final : public juce::AudioProcessor, private juce::Timer {
public:
    // Ont-EQ: the version of the saved state's layout. Written into every state (session, snapshot, preset,
    // version, history step); a state without it comes from a build before 2026-11-25 (version 0).
    static constexpr int kStateVersion = 1;

    zlstate::DummyProcessor dummy_processor_;
    juce::AudioProcessorValueTreeState parameters_;
    juce::AudioProcessorValueTreeState parameters_NA_;

    PluginProcessor();

    ~PluginProcessor() override;

    void prepareToPlay(double sample_rate, int samples_per_block) override;

    void releaseResources() override;

    bool isBusesLayoutSupported(const BusesLayout& layouts) const override;

    void processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override;

    void processBlock(juce::AudioBuffer<double>& buffer, juce::MidiBuffer&) override;

    void processBlockBypassed(juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override;

    void processBlockBypassed(juce::AudioBuffer<double>& buffer, juce::MidiBuffer&) override;

    juce::AudioProcessorEditor* createEditor() override;

    bool hasEditor() const override;

    const juce::String getName() const override;

    bool acceptsMidi() const override;

    bool producesMidi() const override;

    bool isMidiEffect() const override;

    double getTailLengthSeconds() const override;

    int getNumPrograms() override;

    int getCurrentProgram() override;

    void setCurrentProgram(int index) override;

    const juce::String getProgramName(int index) override;

    void changeProgramName(int, const juce::String&) override;

    void getStateInformation(juce::MemoryBlock& dest_data) override;

    void setStateInformation(const void* data, int size_in_bytes) override;

    bool supportsDoublePrecisionProcessing() const override { return true; }

    zlp::Controller& getController() {
        return controller_;
    }

    // Ont-EQ: A/B comparison. The inactive slot keeps a full snapshot of the settings.
    int getABIndex() const { return ab_index_; }

    void switchAB();

    void copyAB();

    // Ont-EQ: puts a saved state in the inactive A/B slot (to compare a master version)
    void setABOther(const juce::MemoryBlock& state);

    // Ont-EQ: four snapshots (A B C D). Leaves the current one, enters `index`; an empty one starts as a copy.
    // Each snapshot has its own history, so undo never brings another snapshot's settings in. (message thread)
    void selectSnapshot(int index);

    // Ont-EQ: this instance's id among all Ont-EQ instances in the host process (see ont/shared.hpp)
    juce::uint32 shared_id_{0};

    // Ont-EQ: loads an EQ state (a history step, a preset, a version, a snapshot) but keeps `ont_extra_`
    // (versions, notes, mode) and the snapshots as they are
    void loadStateKeepingExtra(const juce::MemoryBlock& state);

    // Ont-EQ: the EQ settings only (no session extras), for version and A/B snapshots
    void getEQState(juce::MemoryBlock& dest_data);

    // Ont-EQ per-session extras that are not EQ settings. Saved with the session; not swapped by A/B or version loads.
    ont::SessionExtra ont_extra_;

    // Ont-EQ: input and output audio for the interface's spectrum and meters
    ont::Tap tap_;

    // Ont-EQ: the named history of the user's changes, of the snapshot that is in. It belongs to the plugin,
    // not to its window, so closing the window keeps it. It is not saved with the session. (message thread)
    struct OntStep {
        juce::String label;
        juce::MemoryBlock state;
    };
    std::vector<OntStep> ont_history_;
    int ont_history_at_{-1};

    // Ont-EQ: makes what is in now a named step, when it differs from the step the history is at. Loads that
    // the user starts (a preset, a version, a snapshot that was changed from outside) are steps too, so undo
    // after one goes back to the settings as loaded, then to those before it. Does nothing while the history
    // is empty: the interface starts it with the state it finds.
    void recordStep(const juce::String& label);

    // Ont-EQ: loads history step `index` (undo, redo, the history list). False when there is no such step.
    bool jumpHistory(int index);

    // Ont-EQ: set when the host loads a session (any thread); the interface turns it into a history step
    std::atomic<bool> host_loaded_{false};

    // Ont-EQ: a new Tame band waits for its threshold: the level its detector reports 70% of the time, plus a
    // margin, measured over the first 3 s of sound. The plugin does this, not its window, so closing the window
    // does not leave the band at rest; the measured value is written into the history steps made since.
    void addTameCalibration(size_t band);

    // one step of that measurement; the plugin's timer calls it (and the interface test, which has no timer)
    void tameTick(double dt);

    bool tameWaiting(const size_t band) const {
        return std::ranges::any_of(tame_calib_, [band](const TameCalib& c) { return c.band == band; });
    }

    // Ont-EQ: the link between a band's gain and its dynamic range (the interface tells it about its own gestures)
    zlp::RangeLink& rangeLink() { return range_link_; }

    // Ont-EQ, for tests: the latency the host is told now (as the plugin's timer would tell it)
    void flushLatency();

    // Ont-EQ: name of the host track this instance sits on (empty when the host gives none)
    juce::String getTrackName() const { return track_name_; }

    void updateTrackProperties(const TrackProperties& properties) override;

    double getAtomicSampleRate() const {
        return sample_rate_.load(std::memory_order::relaxed);
    }

private:
    std::array<std::vector<double>, 2> main_buffer_, side_buffer_;
    std::array<double*, 2> main_pointers_{}, side_pointers_{};
    zlp::Controller controller_;
    zlp::RangeLink range_link_{parameters_};
    std::array<std::unique_ptr<zlp::FilterAttach>, zlp::kBandNum> filter_attachments_;
    std::array<std::unique_ptr<zlp::FilterDynamicAttach>, zlp::kBandNum> filter_dynamic_attachments_;
    std::array<std::unique_ptr<zlp::FilterSideAttach>, zlp::kBandNum> filter_side_attachments_;
    zlp::ChoreAttach chore_attachment_;

    enum ChannelLayout {
        kMain1Aux0, kMain1Aux1, kMain1Aux2,
        kMain2Aux0, kMain2Aux1, kMain2Aux2,
        kInvalid
    };

    std::atomic<float> &ext_side_, &bypass_;
    ChannelLayout channel_layout_{kInvalid};

    std::atomic<double> sample_rate_{48000.0};

    // the snapshots that are not in (the one that is in lives in the parameters); guarded by ont_extra_.lock()
    std::array<juce::MemoryBlock, 4> ab_states_;
    std::atomic<int> ab_index_{0};
    // the history of each snapshot that is not in, and a name for the step its next entry makes when it was
    // changed from outside (Copy, a version put there) (message thread)
    struct History { std::vector<OntStep> steps; int at{-1}; juce::String pending; };
    std::array<History, 4> ab_history_;
    juce::String track_name_;

    struct TameCalib { size_t band; std::vector<float> levels; double heard; int snapshot; int from_step; };
    std::vector<TameCalib> tame_calib_;
    double timer_ms_{0.0};

    bool update_channel_layout_per_call_{false};
    int max_block_{512};

    void updateChannelLayout();

    // a host load (session, track duplicate) or an internal one (keeps the extras and the snapshots)
    void loadState(const void* data, int size_in_bytes, bool from_host);

    void timerCallback() override;

    template <typename FloatType>
    void processInPieces(juce::AudioBuffer<FloatType>& buffer, bool bypass);

    template <bool bypass = false>
    void processBlockInternal(juce::AudioBuffer<float>& buffer);

    template <bool bypass = false>
    void processBlockInternal(juce::AudioBuffer<double>& buffer);

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(PluginProcessor)
};
