// Ont-EQ: a dynamic band's range travels with its gain. When the user moves the gain of a dynamic
// band (any control: dot, value field, table), the dynamic target moves by the same amount, so the
// band can never cross its own range marker. Only user gestures are linked; host automation and
// state loads set both values themselves. Part of a derivative of ZLEqualizer (AGPLv3).

#pragma once

#include <juce_audio_processors/juce_audio_processors.h>

#include "zlp_definitions.hpp"

namespace zlp {
    class RangeLink final : private juce::AudioProcessorParameter::Listener {
    public:
        explicit RangeLink(juce::AudioProcessorValueTreeState& parameters) {
            for (size_t i = 0; i < kBandNum; ++i) {
                const auto s = std::to_string(i);
                gain_[i] = parameters.getParameter(PGain::kID + s);
                target_[i] = parameters.getParameter(PTargetGain::kID + s);
                dynamic_[i] = parameters.getRawParameterValue(PDynamicON::kID + s);
                gain_[i]->addListener(this);
            }
        }

        ~RangeLink() override {
            for (auto* g : gain_) g->removeListener(this);
        }

        // The interface holds a gesture on a band's target itself (a drag that trades gain against range).
        // While it does, the link moves the target inside that gesture instead of opening one of its own:
        // hosts must not see a gesture begin inside another on the same parameter. (message thread)
        void hold(const size_t band, const bool on) {
            if (band < kBandNum) held_[band] = std::max(0, held_[band] + (on ? 1 : -1));
        }

    private:
        std::array<juce::RangedAudioParameter*, kBandNum> gain_{}, target_{};
        std::array<std::atomic<float>*, kBandNum> dynamic_{};
        // the rest is used on the message thread only
        std::array<float, kBandNum> last_{};
        std::array<bool, kBandNum> gesture_{}, own_{};
        std::array<int, kBandNum> held_{};

        size_t bandOf(const int parameter_index) const {
            for (size_t i = 0; i < kBandNum; ++i) {
                if (gain_[i]->getParameterIndex() == parameter_index) return i;
            }
            return kBandNum;
        }

        void parameterGestureChanged(const int parameter_index, const bool starting) override {
            if (!juce::MessageManager::existsAndIsCurrentThread()) return;
            const auto band = bandOf(parameter_index);
            if (band >= kBandNum) return;
            gesture_[band] = starting;
            if (starting) last_[band] = gain_[band]->convertFrom0to1(gain_[band]->getValue());
            if (!starting && own_[band]) { // one target gesture for the whole gain gesture
                own_[band] = false;
                target_[band]->endChangeGesture();
            }
        }

        void parameterValueChanged(const int parameter_index, const float new_value) override {
            if (!juce::MessageManager::existsAndIsCurrentThread()) return;
            const auto band = bandOf(parameter_index);
            if (band >= kBandNum || !gesture_[band]) return;
            const auto gain = gain_[band]->convertFrom0to1(new_value);
            const auto delta = gain - last_[band];
            last_[band] = gain;
            if (dynamic_[band]->load(std::memory_order::relaxed) < .5f || std::abs(delta) < 1e-6f) return;
            auto* target = target_[band];
            const auto moved = juce::jlimit(-30.f, 30.f, target->convertFrom0to1(target->getValue()) + delta);
            if (held_[band] == 0 && !own_[band]) {
                own_[band] = true;
                target->beginChangeGesture();
            }
            target->setValueNotifyingHost(target->convertTo0to1(moved));
        }
    };
}
