// Copyright (C) 2026 - zsliu98
// This file is part of ZLEqualizer
//
// ZLEqualizer is free software: you can redistribute it and/or modify it under the terms of the GNU Affero General Public License Version 3 as published by the Free Software Foundation.
//
// ZLEqualizer is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU Affero General Public License for more details.
//
// You should have received a copy of the GNU Affero General Public License along with ZLEqualizer. If not, see <https://www.gnu.org/licenses/>.

#include <thread>

#include "PluginProcessor.hpp"
#include "ont/editor.hpp"

namespace {
    juce::ValueTree copyWithType(const juce::ValueTree& source, const juce::Identifier& type) {
        if (!source.isValid()) {
            return {};
        }

        juce::ValueTree result(type);
        result.copyPropertiesAndChildrenFrom(source, nullptr);
        return result;
    }

    juce::ValueTree getChildWithLegacyFallback(const juce::ValueTree& parent,
                                               const juce::Identifier& type,
                                               const juce::Identifier& legacy_type) {
        const auto child = parent.getChildWithName(type);
        return child.isValid() ? child : parent.getChildWithName(legacy_type);
    }

    // Ont-EQ: every saved state says which layout and which build wrote it
    void stampVersion(juce::ValueTree& tree) {
        tree.setProperty("ont_state_version", PluginProcessor::kStateVersion, nullptr);
        tree.setProperty("ont_build", JucePlugin_VersionString, nullptr);
    }

    juce::String snapshotName(const int index) { return "Snapshot " + juce::String::charToString(static_cast<juce::juce_wchar>('A' + index)); }

    // Ont-EQ: in a saved EQ state, gives band `band` the threshold `value` where it is a dynamic band still at the
    // 0 dB a Tame band starts with. False when the state has nothing to change.
    bool patchTameThreshold(juce::MemoryBlock& state, const juce::String& band, const float value) {
        const std::unique_ptr<juce::XmlElement> xml(juce::AudioProcessor::getXmlFromBinary(state.getData(), static_cast<int>(state.getSize())));
        auto* params = xml != nullptr ? xml->getChildByName(zlstate::schema::kParameterState) : nullptr;
        if (params == nullptr) return false;
        juce::XmlElement *threshold = nullptr, *dynamic = nullptr;
        for (auto* p : params->getChildIterator()) {
            const auto id = p->getStringAttribute("id");
            if (id == "threshold" + band) threshold = p;
            else if (id == "dynamic_on" + band) dynamic = p;
        }
        if (threshold == nullptr || dynamic == nullptr || dynamic->getDoubleAttribute("value") < .5 || threshold->getDoubleAttribute("value") != 0.0) return false;
        threshold->setAttribute("value", static_cast<double>(value));
        juce::AudioProcessor::copyXmlToBinary(*xml, state);
        return true;
    }
}

//==============================================================================
PluginProcessor::PluginProcessor() :
    AudioProcessor(BusesProperties()
        .withInput("Input", juce::AudioChannelSet::stereo(), true)
        .withInput("Aux", juce::AudioChannelSet::stereo(), true)
        .withOutput("Output", juce::AudioChannelSet::stereo(), true)
        ),
    dummy_processor_(),
    parameters_(*this, nullptr, // undo is the plugin's own history (ont_history_), not a JUCE UndoManager
                juce::Identifier(zlstate::schema::kParameterState),
                zlp::getParameterLayout()),
    parameters_NA_(dummy_processor_, nullptr,
                   juce::Identifier(zlstate::schema::kNonAutomatableState),
                   zlstate::getNAParameterLayout()),
    controller_(*this),
    chore_attachment_(*this, parameters_, controller_),
    ext_side_(*parameters_.getRawParameterValue(zlp::PExtSide::kID)),
    bypass_(*parameters_.getRawParameterValue(zlp::PBypass::kID)) {
    controller_.getSpectralStage().bind(parameters_);
    for (size_t i = 0; i < zlp::kBandNum; ++i) {
        filter_attachments_[i] = std::make_unique<zlp::FilterAttach>(*this, parameters_, controller_, i);
        filter_dynamic_attachments_[i] = std::make_unique<zlp::FilterDynamicAttach>(*this, parameters_, controller_, i);
        filter_side_attachments_[i] = std::make_unique<zlp::FilterSideAttach>(*this, parameters_, controller_, i);
    }
    shared_id_ = ont::shared::add(&tap_, [this] { return getAtomicSampleRate(); });
    startTimerHz(30); // the latency the audio thread reports, and the Tame measurement
}

PluginProcessor::~PluginProcessor() {
    // a timer must not be stopped from another thread while its callback may run (juce_Timer.h)
    if (auto* mm = juce::MessageManager::getInstanceWithoutCreating(); mm == nullptr || mm->isThisTheMessageThread()) {
        stopTimer();
    } else {
        const juce::MessageManagerLock lock;
        stopTimer();
    }
    ont::shared::remove(shared_id_);
}

void PluginProcessor::timerCallback() {
    if (controller_.takeLatencyChange()) setLatencySamples(controller_.currentLatency());
    const auto now = juce::Time::getMillisecondCounterHiRes();
    const auto dt = timer_ms_ > 0.0 ? juce::jlimit(0.0, .2, (now - timer_ms_) * .001) : 0.0;
    timer_ms_ = now;
    if (!tame_calib_.empty()) tameTick(dt);
}

void PluginProcessor::flushLatency() { controller_.flushLatency(); }

//==============================================================================
const juce::String PluginProcessor::getName() const {
    return JucePlugin_Name;
}

bool PluginProcessor::acceptsMidi() const {
#if JucePlugin_WantsMidiInput
    return true;
#else
    return false;
#endif
}

bool PluginProcessor::producesMidi() const {
#if JucePlugin_ProducesMidiOutput
    return true;
#else
    return false;
#endif
}

bool PluginProcessor::isMidiEffect() const {
#if JucePlugin_IsMidiEffect
    return true;
#else
    return false;
#endif
}

double PluginProcessor::getTailLengthSeconds() const {
    return 0.0;
}

int PluginProcessor::getNumPrograms() {
    return 1;
}

int PluginProcessor::getCurrentProgram() {
    return 0;
}

void PluginProcessor::setCurrentProgram(int index) {
    juce::ignoreUnused(index);
}

const juce::String PluginProcessor::getProgramName(int index) {
    juce::ignoreUnused(index);
    return "Default";
}

void PluginProcessor::changeProgramName(int, const juce::String&) {
}

//==============================================================================
void PluginProcessor::prepareToPlay(const double sample_rate, const int samples_per_block) {
    for (size_t i = 0; i < 2; ++i) {
        main_buffer_[i].resize(static_cast<size_t>(samples_per_block));
        main_pointers_[i] = main_buffer_[i].data();
        side_buffer_[i].resize(static_cast<size_t>(samples_per_block));
        side_pointers_[i] = side_buffer_[i].data();
    }
    updateChannelLayout();
    tap_.setMainChannels(getMainBusNumInputChannels());
    const juce::PluginHostType hostType;
    update_channel_layout_per_call_ = hostType.isMaschine();
    controller_.prepare(sample_rate, static_cast<size_t>(samples_per_block));
    sample_rate_.store(sample_rate, std::memory_order::relaxed);
    max_block_ = std::max(1, samples_per_block);
    // Ont-EQ: the host learns the latency now, not after the first block has run
    setLatencySamples(controller_.expectedLatency());
}

void PluginProcessor::releaseResources() {
}

bool PluginProcessor::isBusesLayoutSupported(const BusesLayout& layouts) const {
    if (layouts.getMainInputChannelSet() == juce::AudioChannelSet::stereo() &&
        layouts.getMainOutputChannelSet() == juce::AudioChannelSet::stereo() &&
        (layouts.getChannelSet(true, 1).isDisabled() ||
            layouts.getChannelSet(true, 1) == juce::AudioChannelSet::mono() ||
            layouts.getChannelSet(true, 1) == juce::AudioChannelSet::stereo())) {
        return true;
    }
    if (layouts.getMainInputChannelSet() == juce::AudioChannelSet::mono() &&
        layouts.getMainOutputChannelSet() == juce::AudioChannelSet::mono() &&
        (layouts.getChannelSet(true, 1).isDisabled() ||
            layouts.getChannelSet(true, 1) == juce::AudioChannelSet::mono() ||
            layouts.getChannelSet(true, 1) == juce::AudioChannelSet::stereo())) {
        return true;
    }
    return false;
}

namespace {
    // Ont-EQ: a host or a plugin before this one can hand over inf or NaN. One such sample would stay in every
    // filter's memory and the plugin would put out nothing but NaN until it is reloaded. A channel that carries
    // one is cleared for that block. (x * 0 is 0 for a number and NaN for inf and NaN.)
    template <typename FloatType>
    void clearBadInput(juce::AudioBuffer<FloatType>& buffer) {
        const auto n = buffer.getNumSamples();
        for (int c = 0; c < buffer.getNumChannels(); ++c) {
            const auto* in = buffer.getReadPointer(c);
            FloatType sum{0};
            for (int i = 0; i < n; ++i) sum += in[i] * FloatType{0};
            if (!(sum == FloatType{0})) buffer.clear(c, 0, n);
        }
    }
}

// Ont-EQ: a host may send more samples than it announced in prepareToPlay (JUCE allows it). The work buffers
// hold that many, so a longer block is processed in pieces of that size.
template <typename FloatType>
void PluginProcessor::processInPieces(juce::AudioBuffer<FloatType>& buffer, const bool bypass) {
    const auto total = buffer.getNumSamples();
    for (int start = 0; start < total; start += max_block_) {
        juce::AudioBuffer<FloatType> piece(buffer.getArrayOfWritePointers(), buffer.getNumChannels(), start, std::min(max_block_, total - start));
        if (bypass) processBlockInternal<true>(piece);
        else processBlockInternal<false>(piece);
    }
}

void PluginProcessor::processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) {
    clearBadInput(buffer);
    tap_.pushPre(buffer);
    processInPieces(buffer, bypass_.load(std::memory_order::relaxed) > .5f);
    tap_.pushPost(buffer);
}

void PluginProcessor::processBlock(juce::AudioBuffer<double>& buffer, juce::MidiBuffer&) {
    clearBadInput(buffer);
    tap_.pushPre(buffer);
    processInPieces(buffer, bypass_.load(std::memory_order::relaxed) > .5f);
    tap_.pushPost(buffer);
}

void PluginProcessor::processBlockBypassed(juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) {
    clearBadInput(buffer);
    processInPieces(buffer, true);
}

void PluginProcessor::processBlockBypassed(juce::AudioBuffer<double>& buffer, juce::MidiBuffer&) {
    clearBadInput(buffer);
    processInPieces(buffer, true);
}

template <bool bypass>
void PluginProcessor::processBlockInternal(juce::AudioBuffer<float>& buffer) {
    juce::ScopedNoDenormals no_denormals;
    if (buffer.getNumSamples() == 0) {
        return; // ignore empty blocks
    }
    if (update_channel_layout_per_call_) {
        updateChannelLayout();
    }
    const auto c_ext_side = ext_side_.load(std::memory_order::relaxed) > .5f;
    const auto num_samples = static_cast<size_t>(buffer.getNumSamples());
    switch (channel_layout_) {
    case kMain1Aux0: {
        zldsp::vector::copy(main_pointers_[0], buffer.getReadPointer(0), num_samples);
        zldsp::vector::copy(main_pointers_[1], main_pointers_[0], num_samples);
        zldsp::vector::copy(side_pointers_[0], main_pointers_[0], num_samples);
        zldsp::vector::copy(side_pointers_[1], side_pointers_[0], num_samples);
        controller_.template process<bypass>(main_pointers_, side_pointers_, num_samples);
        zldsp::vector::copy(buffer.getWritePointer(0), main_pointers_[0], num_samples);
        break;
    }
    case kMain1Aux1: {
        zldsp::vector::copy(main_pointers_[0], buffer.getReadPointer(0), num_samples);
        zldsp::vector::copy(main_pointers_[1], main_pointers_[0], num_samples);
        if (c_ext_side) {
            zldsp::vector::copy(side_pointers_[0], buffer.getReadPointer(1), num_samples);
        } else {
            zldsp::vector::copy(side_pointers_[0], main_pointers_[0], num_samples);
        }
        zldsp::vector::copy(side_pointers_[1], side_pointers_[0], num_samples);
        controller_.template process<bypass>(main_pointers_, side_pointers_, num_samples);
        zldsp::vector::copy(buffer.getWritePointer(0), main_pointers_[0], num_samples);
        break;
    }
    case kMain1Aux2: {
        zldsp::vector::copy(main_pointers_[0], buffer.getReadPointer(0), num_samples);
        zldsp::vector::copy(main_pointers_[1], main_pointers_[0], num_samples);
        if (c_ext_side) {
            zldsp::vector::copy(side_pointers_[0], buffer.getReadPointer(1), num_samples);
            zldsp::vector::copy(side_pointers_[1], buffer.getReadPointer(2), num_samples);
        } else {
            zldsp::vector::copy(side_pointers_[0], main_pointers_[0], num_samples);
            zldsp::vector::copy(side_pointers_[1], main_pointers_[0], num_samples);
        }

        controller_.template process<bypass>(main_pointers_, side_pointers_, num_samples);
        zldsp::vector::copy(buffer.getWritePointer(0), main_pointers_[0], num_samples);
        break;
    }
    case kMain2Aux0: {
        zldsp::vector::copy(main_pointers_[0], buffer.getReadPointer(0), num_samples);
        zldsp::vector::copy(main_pointers_[1], buffer.getReadPointer(1), num_samples);
        zldsp::vector::copy(side_pointers_[0], main_pointers_[0], num_samples);
        zldsp::vector::copy(side_pointers_[1], main_pointers_[1], num_samples);
        controller_.template process<bypass>(main_pointers_, side_pointers_, num_samples);
        zldsp::vector::copy(buffer.getWritePointer(0), main_pointers_[0], num_samples);
        zldsp::vector::copy(buffer.getWritePointer(1), main_pointers_[1], num_samples);
        break;
    }
    case kMain2Aux1: {
        zldsp::vector::copy(main_pointers_[0], buffer.getReadPointer(0), num_samples);
        zldsp::vector::copy(main_pointers_[1], buffer.getReadPointer(1), num_samples);
        if (c_ext_side) {
            zldsp::vector::copy(side_pointers_[0], buffer.getReadPointer(2), num_samples);
            zldsp::vector::copy(side_pointers_[1], buffer.getReadPointer(2), num_samples);
        } else {
            zldsp::vector::copy(side_pointers_[0], main_pointers_[0], num_samples);
            zldsp::vector::copy(side_pointers_[1], main_pointers_[1], num_samples);
        }
        controller_.template process<bypass>(main_pointers_, side_pointers_, num_samples);
        zldsp::vector::copy(buffer.getWritePointer(0), main_pointers_[0], num_samples);
        zldsp::vector::copy(buffer.getWritePointer(1), main_pointers_[1], num_samples);
        break;
    }
    case kMain2Aux2: {
        zldsp::vector::copy(main_pointers_[0], buffer.getReadPointer(0), num_samples);
        zldsp::vector::copy(main_pointers_[1], buffer.getReadPointer(1), num_samples);
        if (c_ext_side) {
            zldsp::vector::copy(side_pointers_[0], buffer.getReadPointer(2), num_samples);
            zldsp::vector::copy(side_pointers_[1], buffer.getReadPointer(3), num_samples);
        } else {
            zldsp::vector::copy(side_pointers_[0], main_pointers_[0], num_samples);
            zldsp::vector::copy(side_pointers_[1], main_pointers_[1], num_samples);
        }
        controller_.template process<bypass>(main_pointers_, side_pointers_, num_samples);
        zldsp::vector::copy(buffer.getWritePointer(0), main_pointers_[0], num_samples);
        zldsp::vector::copy(buffer.getWritePointer(1), main_pointers_[1], num_samples);
        break;
    }
    case kInvalid: {
        return;
    }
    }
}

template <bool bypass>
void PluginProcessor::processBlockInternal(juce::AudioBuffer<double>& buffer) {
    juce::ScopedNoDenormals no_denormals;
    if (buffer.getNumSamples() == 0) {
        return; // ignore empty blocks
    }
    if (update_channel_layout_per_call_) {
        updateChannelLayout();
    }
    const auto c_ext_side = ext_side_.load(std::memory_order::relaxed) > .5f;
    const auto num_samples = static_cast<size_t>(buffer.getNumSamples());
    switch (channel_layout_) {
    case kMain1Aux0: {
        main_pointers_[0] = buffer.getWritePointer(0);
        zldsp::vector::copy(main_pointers_[1], main_pointers_[0], num_samples);
        zldsp::vector::copy(side_pointers_[0], main_pointers_[0], num_samples);
        zldsp::vector::copy(side_pointers_[1], side_pointers_[0], num_samples);
        controller_.template process<bypass>(main_pointers_, side_pointers_, num_samples);
        break;
    }
    case kMain1Aux1: {
        main_pointers_[0] = buffer.getWritePointer(0);
        zldsp::vector::copy(main_pointers_[1], main_pointers_[0], num_samples);
        if (c_ext_side) {
            zldsp::vector::copy(side_pointers_[0], buffer.getReadPointer(1), num_samples);
        } else {
            zldsp::vector::copy(side_pointers_[0], main_pointers_[0], num_samples);
        }
        zldsp::vector::copy(side_pointers_[1], side_pointers_[0], num_samples);
        controller_.template process<bypass>(main_pointers_, side_pointers_, num_samples);
        break;
    }
    case kMain1Aux2: {
        main_pointers_[0] = buffer.getWritePointer(0);
        zldsp::vector::copy(main_pointers_[1], main_pointers_[0], num_samples);
        if (c_ext_side) {
            zldsp::vector::copy(side_pointers_[0], buffer.getReadPointer(1), num_samples);
            zldsp::vector::copy(side_pointers_[1], buffer.getReadPointer(2), num_samples);
        } else {
            zldsp::vector::copy(side_pointers_[0], main_pointers_[0], num_samples);
            zldsp::vector::copy(side_pointers_[1], side_pointers_[0], num_samples);
        }
        controller_.template process<bypass>(main_pointers_, side_pointers_, num_samples);
        break;
    }
    case kMain2Aux0: {
        main_pointers_[0] = buffer.getWritePointer(0);
        main_pointers_[1] = buffer.getWritePointer(1);
        zldsp::vector::copy(side_pointers_[0], main_pointers_[0], num_samples);
        zldsp::vector::copy(side_pointers_[1], main_pointers_[1], num_samples);
        controller_.template process<bypass>(main_pointers_, side_pointers_, num_samples);
        break;
    }
    case kMain2Aux1: {
        main_pointers_[0] = buffer.getWritePointer(0);
        main_pointers_[1] = buffer.getWritePointer(1);
        if (c_ext_side) {
            zldsp::vector::copy(side_pointers_[0], buffer.getReadPointer(2), num_samples);
            zldsp::vector::copy(side_pointers_[1], side_pointers_[0], num_samples);
        } else {
            zldsp::vector::copy(side_pointers_[0], main_pointers_[0], num_samples);
            zldsp::vector::copy(side_pointers_[1], main_pointers_[1], num_samples);
        }
        controller_.template process<bypass>(main_pointers_, side_pointers_, num_samples);
        break;
    }
    case kMain2Aux2: {
        main_pointers_[0] = buffer.getWritePointer(0);
        main_pointers_[1] = buffer.getWritePointer(1);
        if (c_ext_side) {
            zldsp::vector::copy(side_pointers_[0], buffer.getReadPointer(2), num_samples);
            zldsp::vector::copy(side_pointers_[1], buffer.getReadPointer(3), num_samples);
        } else {
            zldsp::vector::copy(side_pointers_[0], main_pointers_[0], num_samples);
            zldsp::vector::copy(side_pointers_[1], main_pointers_[1], num_samples);
        }
        controller_.template process<bypass>(main_pointers_, side_pointers_, num_samples);
        break;
    }
    case kInvalid: {
        return;
    }
    }
}

bool PluginProcessor::hasEditor() const {
    return true;
}

juce::AudioProcessorEditor* PluginProcessor::createEditor() {
    return new ont::Editor(*this);
    // return new juce::GenericAudioProcessorEditor(*this);
}

void PluginProcessor::switchAB() { selectSnapshot(ab_index_ == 0 ? 1 : 0); }

void PluginProcessor::selectSnapshot(const int index) {
    const auto old = ab_index_.load();
    if (index < 0 || index >= static_cast<int>(ab_states_.size()) || index == old) return;
    juce::MemoryBlock current, other;
    getEQState(current);
    {
        const juce::ScopedLock sl(ont_extra_.lock());
        ab_states_[static_cast<size_t>(old)] = current;
        ab_index_ = index;
        other = ab_states_[static_cast<size_t>(index)];
    }
    // each snapshot keeps its own history: undo in B never loads one of A's steps into B
    auto& left = ab_history_[static_cast<size_t>(old)];
    auto& entered = ab_history_[static_cast<size_t>(index)];
    left.steps = std::move(ont_history_);
    left.at = ont_history_at_;
    ont_history_ = std::move(entered.steps);
    ont_history_at_ = entered.at;
    entered.steps.clear();
    const auto pending = entered.pending;
    entered.pending.clear();
    if (other.getSize() > 0) loadStateKeepingExtra(other);
    recordStep(pending.isNotEmpty() ? pending : snapshotName(index)); // only when it was changed from outside since
}

void PluginProcessor::setABOther(const juce::MemoryBlock& state) {
    const auto other = ab_index_ == 0 ? 1 : 0;
    {
        const juce::ScopedLock sl(ont_extra_.lock());
        ab_states_[static_cast<size_t>(other)] = state;
    }
    ab_history_[static_cast<size_t>(other)].pending = "Version put in " + snapshotName(other);
}

void PluginProcessor::loadStateKeepingExtra(const juce::MemoryBlock& state) {
    loadState(state.getData(), static_cast<int>(state.getSize()), false);
}

void PluginProcessor::copyAB() {
    const auto from = ab_index_.load(), other = from == 0 ? 1 : 0;
    juce::MemoryBlock current;
    getEQState(current);
    {
        const juce::ScopedLock sl(ont_extra_.lock());
        ab_states_[static_cast<size_t>(other)] = current;
    }
    ab_history_[static_cast<size_t>(other)].pending = "Copied from " + snapshotName(from);
}

void PluginProcessor::recordStep(const juce::String& label) {
    if (ont_history_.empty() || ont_history_at_ < 0 || ont_history_at_ >= static_cast<int>(ont_history_.size())) return;
    juce::MemoryBlock state;
    getEQState(state);
    if (state == ont_history_[static_cast<size_t>(ont_history_at_)].state) return;
    ont_history_.resize(static_cast<size_t>(ont_history_at_ + 1)); // a new step drops what was undone
    ont_history_.push_back({label, state});
    if (ont_history_.size() > 60) ont_history_.erase(ont_history_.begin() + 1);
    ont_history_at_ = static_cast<int>(ont_history_.size()) - 1;
}

bool PluginProcessor::jumpHistory(const int index) {
    if (index < 0 || index >= static_cast<int>(ont_history_.size()) || index == ont_history_at_) return false;
    loadStateKeepingExtra(ont_history_[static_cast<size_t>(index)].state);
    ont_history_at_ = index;
    return true;
}

void PluginProcessor::addTameCalibration(const size_t band) {
    std::erase_if(tame_calib_, [band](const TameCalib& c) { return c.band == band; });
    // from the step the history is at: the band may already be in it (it holds the band at 0 dB) or come in the next one
    tame_calib_.push_back({band, {}, 0.0, ab_index_.load(), std::max(0, ont_history_at_)});
    controller_.setSideLevelsWanted(true); // the detector's level is needed even with the window closed
}

void PluginProcessor::tameTick(const double dt) {
    // a Tame band's threshold sits this far above the level its detector usually reports (see ont/features.cpp)
    constexpr float kTameMargin = 14.f;
    for (auto& c : tame_calib_) {
        const auto id = juce::String(static_cast<int>(c.band));
        const auto value = [this, &id](const char* name) { return parameters_.getRawParameterValue(name + id)->load(std::memory_order::relaxed); };
        if (value(zlp::PFilterStatus::kID) < .5f || value(zlp::PDynamicON::kID) < .5f || value(zlp::PThreshold::kID) != 0.f) {
            c.heard = -1.0; // removed, made static or given a threshold by hand: nothing left to measure
            continue;
        }
        if (c.snapshot != ab_index_.load()) continue; // waits while another snapshot is in
        const auto level = static_cast<float>(controller_.getSideLoudness(c.band));
        if (!std::isfinite(level) || level < -70.f) continue; // only sound counts, so a stopped transport just waits
        c.levels.push_back(level);
        c.heard += dt;
        if (c.heard < 3.0 || c.levels.size() < 8) continue;
        std::ranges::sort(c.levels);
        const auto threshold = juce::jlimit(-90.f, 0.f, c.levels[c.levels.size() * 7 / 10] + kTameMargin);
        if (auto* q = parameters_.getParameter(zlp::PThreshold::kID + id)) {
            q->beginChangeGesture();
            q->setValueNotifyingHost(q->convertTo0to1(q->getNormalisableRange().snapToLegalValue(threshold)));
            q->endChangeGesture();
        }
        // the steps since the band was made hold it at 0 dB: undo and redo must bring the measured value back
        const auto stored = parameters_.getRawParameterValue(zlp::PThreshold::kID + id)->load();
        for (auto i = std::max(0, c.from_step); i < static_cast<int>(ont_history_.size()); ++i) {
            patchTameThreshold(ont_history_[static_cast<size_t>(i)].state, id, stored);
        }
        c.heard = -1.0;
    }
    std::erase_if(tame_calib_, [](const TameCalib& c) { return c.heard < 0.0; });
    controller_.setSideLevelsWanted(!tame_calib_.empty());
}

void PluginProcessor::updateTrackProperties(const TrackProperties& properties) {
    track_name_ = properties.name.value_or(juce::String());
    ont::shared::setName(shared_id_, track_name_);
}

void PluginProcessor::getEQState(juce::MemoryBlock& dest_data) {
    auto temp_tree = juce::ValueTree(zlstate::schema::kProcessorState);
    stampVersion(temp_tree);
    temp_tree.appendChild(parameters_.copyState(), nullptr);
    temp_tree.appendChild(parameters_NA_.copyState(), nullptr);
    const std::unique_ptr<juce::XmlElement> xml(temp_tree.createXml());
    copyXmlToBinary(*xml, dest_data);
}

// The host may call this on any thread (an autosave). The parameters guard themselves; the extras and the
// snapshots are copied under their lock.
void PluginProcessor::getStateInformation(juce::MemoryBlock& dest_data) {
    auto temp_tree = juce::ValueTree(zlstate::schema::kProcessorState);
    stampVersion(temp_tree);
    temp_tree.appendChild(parameters_.copyState(), nullptr);
    temp_tree.appendChild(parameters_NA_.copyState(), nullptr);
    {
        const juce::ScopedLock sl(ont_extra_.lock());
        temp_tree.appendChild(ont_extra_.createCopy(), nullptr);
        // Ont-EQ: the snapshots that are not in (the one that is in is the parameters above)
        juce::ValueTree snapshots("OntSnapshots");
        snapshots.setProperty("active", ab_index_.load(), nullptr);
        for (int i = 0; i < static_cast<int>(ab_states_.size()); ++i) {
            const auto& state = ab_states_[static_cast<size_t>(i)];
            if (i == ab_index_ || state.getSize() == 0) continue;
            if (const auto xml = getXmlFromBinary(state.getData(), static_cast<int>(state.getSize()))) {
                juce::ValueTree snapshot("Snapshot");
                snapshot.setProperty("index", i, nullptr);
                snapshot.appendChild(juce::ValueTree::fromXml(*xml), nullptr);
                snapshots.appendChild(snapshot, nullptr);
            }
        }
        temp_tree.appendChild(snapshots, nullptr);
    }
    const std::unique_ptr<juce::XmlElement> xml(temp_tree.createXml());
    copyXmlToBinary(*xml, dest_data);
}

void PluginProcessor::setStateInformation(const void* data, const int size_in_bytes) {
    loadState(data, size_in_bytes, true);
}

void PluginProcessor::loadState(const void* data, const int size_in_bytes, const bool from_host) {
    std::unique_ptr<juce::XmlElement> xml_state(getXmlFromBinary(data, size_in_bytes));
    if (xml_state == nullptr ||
        (!xml_state->hasTagName(zlstate::schema::kProcessorState) &&
            !xml_state->hasTagName("ZLCompressorParaState"))) {
        return;
    }

    const auto temp_tree = juce::ValueTree::fromXml(*xml_state);
    const auto parameter_state = getChildWithLegacyFallback(
        temp_tree,
        juce::Identifier(zlstate::schema::kParameterState),
        juce::Identifier(zlstate::schema::legacy::kParameterState));
    const auto non_automatable_state = getChildWithLegacyFallback(
        temp_tree,
        juce::Identifier(zlstate::schema::kNonAutomatableState),
        juce::Identifier(zlstate::schema::legacy::kNonAutomatableState));
    if (!parameter_state.isValid() || !non_automatable_state.isValid()) {
        return;
    }

    // Ont-EQ: the layout version this state was written with (0: before 2026-11-25). Nothing needs converting yet:
    // version 1 changed no value's meaning. A later layout change converts older states here.
    const auto version = static_cast<int>(temp_tree.getProperty("ont_state_version", 0));
    juce::ignoreUnused(version);

    parameters_.replaceState(copyWithType(parameter_state,
                                          juce::Identifier(zlstate::schema::kParameterState)));
    parameters_NA_.replaceState(copyWithType(non_automatable_state,
                                             juce::Identifier(zlstate::schema::kNonAutomatableState)));
    if (from_host) { // a session: its extras and its snapshots; an internal load (undo, preset, version) keeps both
        const juce::ScopedLock sl(ont_extra_.lock());
        if (const auto extra = temp_tree.getChildWithName("OntExtra"); extra.isValid()) {
            ont_extra_.copyPropertiesAndChildrenFrom(extra, nullptr);
        }
        for (auto& s : ab_states_) s.reset();
        const auto snapshots = temp_tree.getChildWithName("OntSnapshots");
        ab_index_ = snapshots.isValid() ? juce::jlimit(0, static_cast<int>(ab_states_.size()) - 1, static_cast<int>(snapshots.getProperty("active", 0))) : 0;
        for (const auto& snapshot : snapshots) {
            const auto i = static_cast<int>(snapshot.getProperty("index", -1));
            if (i < 0 || i >= static_cast<int>(ab_states_.size()) || i == ab_index_ || snapshot.getNumChildren() == 0) continue;
            if (const auto xml = snapshot.getChild(0).createXml()) copyXmlToBinary(*xml, ab_states_[static_cast<size_t>(i)]);
        }
        host_loaded_.store(true);
    }
    setLatencySamples(controller_.expectedLatency()); // the host knows the latency before the first block
}

void PluginProcessor::updateChannelLayout() {
    // determine current channel layout
    const auto* main_bus = getBus(true, 0);
    const auto* aux_bus = getBus(true, 1);
    channel_layout_ = ChannelLayout::kInvalid;
    if (main_bus == nullptr) {
        return;
    }
    if (main_bus->getCurrentLayout() == juce::AudioChannelSet::mono()) {
        if (aux_bus == nullptr || !aux_bus->isEnabled()) {
            channel_layout_ = ChannelLayout::kMain1Aux0;
        } else if (aux_bus->getCurrentLayout() == juce::AudioChannelSet::mono()) {
            channel_layout_ = ChannelLayout::kMain1Aux1;
        } else if (aux_bus->getCurrentLayout() == juce::AudioChannelSet::stereo()) {
            channel_layout_ = ChannelLayout::kMain1Aux2;
        }
    } else if (main_bus->getCurrentLayout() == juce::AudioChannelSet::stereo()) {
        if (aux_bus == nullptr || !aux_bus->isEnabled()) {
            channel_layout_ = ChannelLayout::kMain2Aux0;
        } else if (aux_bus->getCurrentLayout() == juce::AudioChannelSet::mono()) {
            channel_layout_ = ChannelLayout::kMain2Aux1;
        } else if (aux_bus->getCurrentLayout() == juce::AudioChannelSet::stereo()) {
            channel_layout_ = ChannelLayout::kMain2Aux2;
        }
    }
}

juce::AudioProcessor* JUCE_CALLTYPE

createPluginFilter() {
    return new PluginProcessor();
}

// Ont-EQ self-test of the top bar's state features (run by `--selftest` on the message thread).
int lumenStateSelfTest(juce::AudioProcessor& processor);
int lumenStateSelfTest(juce::AudioProcessor& processor) {
    auto* p = dynamic_cast<PluginProcessor*>(&processor);
    if (p == nullptr) return 1;
    int failures = 0;
    const auto check = [&failures](const bool ok, const char* what, const float got) {
        std::printf("%s %s (%.2f)\n", ok ? "PASS" : "FAIL", what, static_cast<double>(got));
        if (!ok) ++failures;
    };
    auto* gain = p->parameters_.getParameter("gain3");
    const auto& raw = *p->parameters_.getRawParameterValue("gain3");
    const auto set = [gain](const float db) { gain->setValueNotifyingHost(gain->convertTo0to1(db)); };

    // undo / redo: the plugin's own history (the interface starts it and records each finished change)
    set(0.f);
    {
        juce::MemoryBlock start;
        p->getEQState(start);
        p->ont_history_ = {{"Start", start}};
        p->ont_history_at_ = 0;
    }
    set(6.f);
    p->recordStep("Band 4 gain");
    p->jumpHistory(0);
    check(std::abs(raw.load()) < .01f, "undo restores the previous gain", raw.load());
    p->jumpHistory(1);
    check(std::abs(raw.load() - 6.f) < .01f, "redo brings the change back", raw.load());

    // A/B: each slot keeps its own settings; Copy makes the other slot equal to the current one
    set(3.f);
    p->switchAB();
    set(-5.f);
    p->switchAB();
    check(std::abs(raw.load() - 3.f) < .01f, "A/B: back on A", raw.load());
    p->switchAB();
    check(std::abs(raw.load() + 5.f) < .01f, "A/B: back on B", raw.load());
    p->copyAB();
    p->switchAB();
    check(std::abs(raw.load() + 5.f) < .01f, "A/B: Copy made A equal to B", raw.load());

    // review 6: the host saves and loads the session on another thread while the interface writes notes and versions
    {
        std::atomic<bool> stop{false};
        std::atomic<int> rounds{0};
        std::thread host([&] {
            juce::MemoryBlock s;
            while (!stop.load()) {
                p->getStateInformation(s);
                p->setStateInformation(s.getData(), static_cast<int>(s.getSize()));
                ++rounds;
            }
        });
        const auto until = juce::Time::getMillisecondCounter() + 3000;
        int i = 0;
        for (; rounds.load() < 40 && juce::Time::getMillisecondCounter() < until; ++i) {
            p->ont_extra_.setProperty("note3", juce::String(i), nullptr);
            juce::ignoreUnused(p->ont_extra_.getProperty("ont_w", 1180));
            if (i % 10 == 0) {
                const juce::ScopedLock sl(p->ont_extra_.lock());
                auto versions = p->ont_extra_.getOrCreateChildWithName("Versions", nullptr);
                versions.appendChild(juce::ValueTree("V"), nullptr);
                if (versions.getNumChildren() > 20) versions.removeChild(0, nullptr);
            }
            if (i % 100 == 0) p->copyAB();
        }
        stop.store(true);
        host.join();
        // the host's loads put back what its saves held, so the note is any value written so far, whole
        const auto note = p->ont_extra_.getProperty("note3").toString();
        check(rounds.load() >= 40 && note.isNotEmpty() && note.containsOnly("0123456789") && note.getIntValue() < i,
              "session saved and loaded on another thread while notes and versions change (rounds)",
              static_cast<float>(rounds.load()));
    }
    return failures;
}
