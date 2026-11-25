// Copyright (C) 2026 - zsliu98
// This file is part of ZLEqualizer
//
// ZLEqualizer is free software: you can redistribute it and/or modify it under the terms of the GNU Affero General Public License Version 3 as published by the Free Software Foundation.
//
// ZLEqualizer is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU Affero General Public License for more details.
//
// You should have received a copy of the GNU Affero General Public License along with ZLEqualizer. If not, see <https://www.gnu.org/licenses/>.

#pragma once

#include "controller.hpp"

namespace zlp {
    class FilterDynamicAttach final : private juce::AudioProcessorValueTreeState::Listener {
    public:
        explicit FilterDynamicAttach(juce::AudioProcessor& processor,
                                     juce::AudioProcessorValueTreeState& parameters,
                                     Controller& controller,
                                     size_t idx);

        ~FilterDynamicAttach() override;

    private:
        juce::AudioProcessorValueTreeState& parameters_;
        Controller& controller_;
        size_t idx_;

        static constexpr std::array kIDs{
            PDynamicON::kID, PDynamicBypass::kID,
            PDynamicLearn::kID, PDynamicRelative::kID,
            PSideSwap::kID,
            PThreshold::kID, PKneeW::kID, PAttack::kID, PRelease::kID,
            PDynamicRMSLength::kID, PDynamicRMSMix::kID, PDynamicSmooth::kID,
            PSpectralON::kID, PBandPhase::kID, PFilterType::kID
        };
        // Ont-EQ: a spectral band's whole-band dynamics are bypassed; SpectralStage does the work. Only on the shapes
        // the stage can do (zlp::spectralShape): on the others SPECTRAL leaves the band's own dynamics on.
        // Atomics: the host may automate Dynamic Bypass or the shape on the audio thread while SPECTRAL is clicked.
        std::atomic<bool> dynamic_bypass_{false}, spectral_on_{false};
        std::atomic<int> filter_type_{0};

        void updateBypass();

        void parameterChanged(const juce::String& parameter_ID, float value) override;
    };
}
