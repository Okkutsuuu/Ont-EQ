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
#include <juce_dsp/juce_dsp.h>

#include "zlp_definitions.hpp"

#include "../dsp/filter/empty_filter/empty.hpp"
#include "../dsp/filter/dynamic_filter/dynamic_tdf.hpp"
#include "../dsp/filter/dynamic_filter/dynamic_svf.hpp"
#include "../dsp/filter/dynamic_filter/dynamic_parallel.hpp"
#include "../dsp/filter/gain_compensation/gain_compensation.hpp"

#include "../dsp/filter/fir_filter/match_correction/match_calculator.hpp"
#include "../dsp/filter/fir_filter/mixed_correction/mixed_calculator.hpp"
#include "../dsp/filter/fir_filter/zero_correction/zero_calculator.hpp"

#include "stereo_fir_processor.hpp"

#include "../dsp/analyzer/analyzer_base/analyzer_sender_base.hpp"
// #include "../dsp/eq_match/eq_match_analyzer.hpp"
#include "../dsp/splitter/inplace_ms_splitter.hpp"
#include "../dsp/histogram/histogram.hpp"

#include "../dsp/loudness/lufs_matcher.hpp"
#include "../dsp/gain/gain.hpp"

#include "../dsp/delay/integer_delay.hpp"
#include "output_stage.hpp"
#include "compare_matcher.hpp"
#include "spectral_stage.hpp"

#include "../chore/thread/notifier.hpp"

namespace zlp {
    template <typename T, std::size_t N, typename... Args, std::size_t... I>
    constexpr std::array<T, N> make_array_of_impl(std::index_sequence<I...>, Args&&... args) {
        return {{(static_cast<void>(I), T(std::forward<Args>(args)...))...}};
    }

    template <typename T, std::size_t N, typename... Args>
    constexpr std::array<T, N> make_array_of(Args&&... args) {
        return make_array_of_impl<T, N>(std::make_index_sequence<N>{}, std::forward<Args>(args)...);
    }

    class Controller final {
        static_assert(ZL_ENABLE_FILTER_SCALED_PASS != 0, "zlp::Controller requires ZL_ENABLE_FILTER_SCALED_PASS to be enabled.");

    public:
        static constexpr size_t kFilterSize = 16;

        explicit Controller(juce::AudioProcessor& processor);

        void prepare(double sample_rate, size_t max_num_samples);

        template <bool bypass = false>
        void process(std::array<double*, 2> main_pointers,
                     std::array<double*, 2> side_pointers,
                     size_t num_samples);

        void setFilterStructure(const FilterStructure filter_structure) {
            filter_structure_.store(filter_structure, std::memory_order::relaxed);
            to_update_.signal();
        }

        void setFilterStatus(const size_t idx, const FilterStatus filter_status) {
            filter_status_[idx].store(filter_status, std::memory_order::relaxed);
            to_update_status_.signal();
            to_update_.signal();
        }

        void setPassScaleON(const size_t idx, const bool pass_scale_on) {
            pass_scale_on_[idx].store(pass_scale_on, std::memory_order::relaxed);
            empty_update_flags_[idx].signal();
            to_update_.signal();
        }

        /**
         * set the magnitude scale of a band's scaled low/high-pass filter
         * @param idx the band index
         * @param scale a finite magnitude scale in [0, 1]
         */
        void setScale(const size_t idx, const double scale) {
            scales_[idx].store(scale, std::memory_order::relaxed);
            empty_update_flags_[idx].signal();
            to_update_.signal();
        }

        void setLRMS(const size_t idx, const FilterStereo filter_stereo) {
            lrms_[idx].store(filter_stereo, std::memory_order::relaxed);
            to_update_lrms_.signal();
            to_update_.signal();
        }

        // Ont-EQ, for tests: how the band runs. 0 minimum phase, 1 linear phase, 2 natural phase.
        // Reads what the audio thread prepared: call it between blocks, not while audio runs.
        int phaseInUse(const size_t idx) const {
            if (!c_correction_enabled_ || std::ranges::find(correction_on_total_, idx) == correction_on_total_.end()) return 0;
            return c_filter_structure_ == kZero ? 1 : 2;
        }

        // Ont-EQ, for tests: tell the host the latency now, not on the plugin's next timer tick
        void flushLatency() {
            latency_changed_.store(false, std::memory_order::relaxed);
            p_ref_.setLatencySamples(currentLatency());
        }

        // Ont-EQ: the audio thread only raises a flag when the latency changes (posting a message from it can
        // lock and allocate); the plugin's timer on the message thread takes the flag and tells the host.
        bool takeLatencyChange() { return latency_changed_.exchange(false, std::memory_order::acq_rel); }

        // Ont-EQ: the detectors' levels (getSideLoudness) are worked out while the window is open, and while this is on
        // (a Tame band is being measured with the window closed)
        void setSideLevelsWanted(const bool on) { side_levels_wanted_.store(on, std::memory_order::relaxed); }

        // the latency the audio thread has set up
        int currentLatency() const {
            return correction_latency_.load(std::memory_order::relaxed) + delay_latency_.load(std::memory_order::relaxed)
                   + spectral_stage_.getLatency();
        }

        // Ont-EQ: the latency the current settings will need, worked out from the parameters alone, so the host can
        // be told before the first block (after prepare and after a state load). Same rules as the audio thread.
        int expectedLatency() const;

        void setBandPhase(const size_t idx, const BandPhase phase) {
            band_phase_[idx].store(phase, std::memory_order::relaxed);
            to_update_phase_.signal();
            to_update_.signal();
        }

        void setDynamicON(const size_t idx, const bool dynamic_on) {
            dynamic_on_[idx].store(dynamic_on, std::memory_order::relaxed);
            to_update_dynamic_.signal();
            to_update_.signal();
        }

        void setDynamicBypass(const size_t idx, const bool dynamic_bypass) {
            dynamic_bypass_[idx].store(dynamic_bypass, std::memory_order::relaxed);
            to_update_.signal();
        }

        void setDynamicRelative(const size_t idx, const bool is_relative) {
            dynamic_th_relative_[idx].store(is_relative, std::memory_order::relaxed);
            dynamic_th_update_[idx].signal();
            to_update_.signal();
        }

        void setDynamicSwap(const size_t idx, const bool is_swap) {
            dynamic_swap_[idx].store(is_swap, std::memory_order::relaxed);
            to_update_.signal();
        }

        void setDynamicLearn(const size_t idx, const bool is_learn) {
            dynamic_th_learn_[idx].store(is_learn, std::memory_order::relaxed);
            dynamic_th_update_[idx].signal();
            to_update_.signal();
        }

        void setDynamicThreshold(const size_t idx, const double threshold) {
            dynamic_threshold_[idx].store(threshold, std::memory_order::relaxed);
            dynamic_th_update_[idx].signal();
            to_update_.signal();
        }

        void setDynamicKnee(const size_t idx, const double knee) {
            dynamic_knee_[idx].store(knee, std::memory_order::relaxed);
            dynamic_th_update_[idx].signal();
            to_update_.signal();
        }

        void setDynamicAttack(const size_t idx, const double attack) {
            dynamic_attack_[idx].store(attack, std::memory_order::relaxed);
            dynamic_ar_update_[idx].signal();
            to_update_.signal();
        }

        void setDynamicRelease(const size_t idx, const double release) {
            dynamic_release_[idx].store(release, std::memory_order::relaxed);
            dynamic_ar_update_[idx].signal();
            to_update_.signal();
        }

        void setDynamicSmooth(const size_t idx, const double smooth) {
            dynamic_smooth_[idx].store(smooth, std::memory_order::relaxed);
            dynamic_smooth_update_[idx].signal();
            dynamic_extra_update_[idx].signal();
            to_update_.signal();
        }

        void setDynamicRMSLength(const size_t idx, const double rms_length) {
            dynamic_rms_length_[idx].store(rms_length, std::memory_order::relaxed);
            dynamic_rms_length_update_[idx].signal();
            dynamic_extra_update_[idx].signal();
            to_update_.signal();
        }

        void setDynamicRMSMix(const size_t idx, const double rms_mix) {
            dynamic_rms_mix_[idx].store(rms_mix, std::memory_order::relaxed);
            dynamic_rms_mix_update_[idx].signal();
            dynamic_extra_update_[idx].signal();
            to_update_.signal();
        }

        std::array<zldsp::filter::Empty, kBandNum>& getEmptyFilters() {
            return emptys_;
        }

        std::array<zldsp::filter::Empty, kBandNum>& getSideEmptyFilters() {
            return side_emptys_;
        }

        void setEditorON(const bool editor_on) {
            editor_on_.store(editor_on, std::memory_order::relaxed);
            to_update_ui_.signal();
            to_update_.signal();
        }

        void setMatchBypassON(const bool is_on) {
            match_bypass_on_.store(is_on, std::memory_order::relaxed);
            to_update_ui_.signal();
            to_update_.signal();
        }

        OutputStage& getOutputStage() { return output_stage_; }

        SpectralStage& getSpectralStage() { return spectral_stage_; }

        auto& getAnalyzerSender() {
            return analyzer_sender_;
        }

        double getLearnedThreshold(const size_t idx) const {
            return learned_thresholds_[idx].load(std::memory_order::relaxed);
        }

        double getLearnedKnee(const size_t idx) const {
            return learned_knees_[idx].load(std::memory_order::relaxed);
        }

        std::array<zlchore::thread::Notifier, kBandNum>& getEmptyUpdateFlags() {
            return empty_update_flags_;
        }

        std::array<zlchore::thread::Notifier, kBandNum>& getSideEmptyUpdateFlags() {
            return side_empty_update_flags_;
        }

        auto& getUpdateFlag() {
            return to_update_;
        }

        double getCurrentGain(const size_t idx) const {
            return current_gains_[idx].load(std::memory_order::relaxed);
        }

        double getSideLoudness(const size_t idx) const {
            return dynamic_side_loudness_display_[idx].load(std::memory_order::relaxed);
        }

        void setSoloWholeIdx(const size_t idx) {
            solo_whole_idx_.store(idx, std::memory_order::relaxed);
            to_update_solo_.signal();
            to_update_.signal();
        }

        void setSoloGain(const double gain) {
            solo_gain_db_.store(gain, std::memory_order::relaxed);
            to_update_solo_gain_.signal();
            to_update_.signal();
        }

        double getSoloGain() const {
            return solo_gain_db_.load(std::memory_order::relaxed);
        }

        void resetSoloGain() {
            solo_gain_db_.store(0., std::memory_order::relaxed);
            to_reset_solo_gain_.signal();
            to_update_solo_gain_.signal();
            to_update_.signal();
        }

        void setMakeupGain(const double gain) {
            makeup_gain_linear_.store(zldsp::chore::decibelsToGain(gain), std::memory_order::relaxed);
            to_update_makeup_.signal();
            to_update_output_.signal();
            to_update_.signal();
        }

        void setSGCON(const bool f) {
            sgc_on_.store(f, std::memory_order::relaxed);
            to_update_output_.signal();
            to_update_.signal();
        }

        void setLoudnessMatchON(const bool f) {
            loudness_matcher_on_.store(f, std::memory_order::relaxed);
            to_update_output_.signal();
            to_update_.signal();
        }

        // Ont-EQ Honest Compare: play the dry signal at the processed signal's loudness
        void setCompare(const bool f) {
            compare_on_.store(f, std::memory_order::relaxed);
            to_update_ui_.signal();
            to_update_.signal();
        }

        bool getCompare() const { return compare_on_.load(std::memory_order::relaxed); }

        // the dry side's gain: while Compare is on, the one frozen when it started (that is the gain in use)
        float getCompareGainDB() const {
            return compare_on_.load(std::memory_order::relaxed) && latched_db_set_.load(std::memory_order::relaxed)
                       ? latched_db_.load(std::memory_order::relaxed) : compare_.getGainDB();
        }

        double getLUFSMatcherDiff() const {
            return loudness_matcher_.getDiff();
        }

        void setAGCON(const bool f) {
            agc_on_.store(f, std::memory_order::relaxed);
            to_update_output_.signal();
            to_update_.signal();
        }

        void setPhaseFlipON(const bool f) {
            phase_flip_on_.store(f, std::memory_order::relaxed);
            to_update_output_.signal();
            to_update_.signal();
        }

        void setOutputStereo(const FilterStereo stereo) {
            output_stereo_.store(stereo, std::memory_order::relaxed);
            to_update_output_.signal();
            to_update_.signal();
        }

        void setDelay(const double delay_second) {
            delay_second_.store(delay_second, std::memory_order::relaxed);
            to_update_delay_.signal();
            to_update_output_.signal();
            to_update_.signal();
        }

        double getDisplayedGain() const {
            return displayed_gain_.load(std::memory_order::relaxed);
        }

    private:
        OutputStage output_stage_;
        SpectralStage spectral_stage_;
        juce::AudioProcessor& p_ref_;
        zlchore::thread::Notifier to_update_{false};
        // filter structure
        std::atomic<FilterStructure> filter_structure_{};
        FilterStructure c_filter_structure_{zlp::FilterStructure::kMinimum};
        // filter status
        std::array<std::atomic<FilterStatus>, kBandNum> filter_status_{};
        std::array<FilterStatus, kBandNum> c_filter_status_{};
        std::vector<size_t> not_off_total_{};
        zlchore::thread::Notifier to_update_status_{false};
        // filter l/r/m/s
        std::array<std::atomic<FilterStereo>, kBandNum> lrms_{};
        std::array<FilterStereo, kBandNum> c_lrms_{};
        zlchore::thread::Notifier to_update_lrms_{false};
        zlchore::thread::Notifier to_update_phase_{false};
        std::array<std::atomic<BandPhase>, kBandNum> band_phase_{};
        std::array<BandPhase, kBandNum> c_band_phase_{};
        // Ont-EQ: the structure the user chose. c_filter_structure_ is the one that runs: Linear Phase instead of
        // Zero Latency while a band is set to Linear.
        FilterStructure c_user_structure_{zlp::FilterStructure::kMinimum};
        // Ont-EQ: the linear-phase correction coming in or going out is cross-faded with the signal before it
        // (0 = not in, 1 = fully in), so that neither a band's phase switch nor the mode switch clicks
        double zero_mix_{0.0}, zero_step_{1.0 / 240.0};
        bool zero_cold_{false}; // fading in from an empty correction: its input is faded instead of its output
        bool zero_snap_{true};  // right after prepare there is nothing to fade from
        std::array<std::vector<double>, 2> zero_dry_{};
        bool is_lr_on_{false}, is_ms_on_{false};
        // not off indices for stereo/l/r/m/s
        std::array<std::vector<size_t>, 5> not_off_indices_{};
        // empty filters for holding atomic parameters
        std::array<zldsp::filter::Empty, kBandNum> emptys_{};
        std::array<zlchore::thread::Notifier, kBandNum> empty_update_flags_{};
        std::array<zldsp::filter::Empty, kBandNum> side_emptys_{};
        std::array<zlchore::thread::Notifier, kBandNum> side_empty_update_flags_{};
        std::array<zldsp::filter::FilterParameters, kBandNum> filter_paras_{};
        std::array<zldsp::filter::FilterParameters, kBandNum> side_filter_paras_{};
        std::array<std::atomic<bool>, kBandNum> pass_scale_on_{};
        std::array<std::atomic<double>, kBandNum> scales_ = make_array_of<std::atomic<double>, kBandNum>(1.0);
        std::array<double, kBandNum> c_scales_{};
        // dynamic handlers
        std::array<zldsp::filter::DynamicSideHandler<double>, kBandNum> dynamic_side_handlers_
            = make_array_of<zldsp::filter::DynamicSideHandler<double>, kBandNum>();
        // dynamic TDF filters
        std::array<zldsp::filter::DynamicTDF<double, kFilterSize>, kBandNum> tdf_filters_
            = [&]<size_t... Is>(std::index_sequence<Is...>) {
                return std::array{
                    zldsp::filter::DynamicTDF<double, kFilterSize>{std::get<Is>(dynamic_side_handlers_)}...
                };
            }(std::make_index_sequence<std::tuple_size_v<decltype(dynamic_side_handlers_)>>());
        // dynamic SVF filters
        std::array<zldsp::filter::DynamicSVF<double, kFilterSize>, kBandNum> svf_filters_
            = [&]<size_t... Is>(std::index_sequence<Is...>) {
                return std::array{
                    zldsp::filter::DynamicSVF<double, kFilterSize>{std::get<Is>(dynamic_side_handlers_)}...
                };
            }(std::make_index_sequence<std::tuple_size_v<decltype(dynamic_side_handlers_)>>());
        // dynamic parallel filters
        std::array<zldsp::filter::DynamicParallel<double, kFilterSize>, kBandNum> parallel_filters_
            = [&]<size_t... Is>(std::index_sequence<Is...>) {
                return std::array{
                    zldsp::filter::DynamicParallel<double, kFilterSize>{std::get<Is>(dynamic_side_handlers_)}...
                };
            }(std::make_index_sequence<std::tuple_size_v<decltype(dynamic_side_handlers_)>>());
        // side-buffer
        std::array<std::vector<double>, 2> side_buffers{};
        std::vector<double*> side_copy_pointers_{};
        // side-chain filters
        std::array<zldsp::filter::TDF<double, kFilterSize / 2>, kBandNum> side_filters_{};
        // corrections
        bool c_correction_enabled_{false};
        bool force_update_correction_{false};
        // update indices
        std::array<bool, kBandNum> res_update_flags_{};
        // correction on indices for stereo/l/r/m/s (might duplicate)
        std::atomic<int> correction_latency_{0};
        bool to_update_correction_indices_{false};
        std::vector<size_t> correction_on_total_{};
        std::array<std::vector<size_t>, 5> correction_on_indices_{};
        size_t correction_mask_{0};
        // filters for calculating prototype response and biquad response
        std::array<zldsp::filter::Ideal<float, kFilterSize>, kBandNum> res_ideals_{};
        std::array<zldsp::filter::TDF<float, kFilterSize>, kBandNum> res_tdfs_{};
        // match correction
        std::unique_ptr<zldsp::fft::RFFT<float>> match_fft_;
        zldsp::filter::MatchCalculator<kBandNum, kFilterSize> match_calculator_;
        StereoFIRProcessor<double> match_stereo_fir_{match_fft_, 9, 2};
        // mixed correction
        std::unique_ptr<zldsp::fft::RFFT<float>> mixed_fft_;
        zldsp::filter::MixedCalculator<kBandNum, kFilterSize> mixed_calculator_;
        StereoFIRProcessor<double> mixed_stereo_fir_{mixed_fft_, 10, 16};
        // linear phase (zero phase) correction
        std::unique_ptr<zldsp::fft::RFFT<float>> zero_fft_;
        zldsp::filter::ZeroCalculator<kBandNum, kFilterSize> zero_calculator_;
        StereoFIRProcessor<double> zero_stereo_fir_{zero_fft_, 13, 0};

        // filter dynamic flags
        std::array<std::atomic<bool>, kBandNum> dynamic_on_{};
        std::array<std::atomic<bool>, kBandNum> dynamic_bypass_{};
        std::array<bool, kBandNum> c_dynamic_on_{};
        zlchore::thread::Notifier to_update_dynamic_{false};
        // filter dynamic swap flags
        std::array<std::atomic<bool>, kBandNum> dynamic_swap_{};
        // dynamic related parameters
        std::array<zlchore::thread::Notifier, kBandNum> dynamic_th_update_{};
        std::array<std::atomic<bool>, kBandNum> dynamic_th_relative_{};
        std::array<bool, kBandNum> c_dynamic_th_relative_{};
        std::array<std::atomic<bool>, kBandNum> dynamic_th_learn_{};
        std::array<bool, kBandNum> c_dynamic_th_learn_{};
        std::array<std::atomic<double>, kBandNum> dynamic_threshold_{};
        std::array<double, kBandNum> c_dynamic_threshold_{};
        std::array<std::atomic<double>, kBandNum> dynamic_knee_{};
        std::array<zlchore::thread::Notifier, kBandNum> dynamic_ar_update_{};
        std::array<std::atomic<double>, kBandNum> dynamic_attack_{};
        std::array<std::atomic<double>, kBandNum> dynamic_release_{};
        std::array<zlchore::thread::Notifier, kBandNum> dynamic_extra_update_{};
        std::array<zlchore::thread::Notifier, kBandNum> dynamic_smooth_update_{};
        std::array<std::atomic<double>, kBandNum> dynamic_smooth_{};
        std::array<zlchore::thread::Notifier, kBandNum> dynamic_rms_length_update_{};
        std::array<std::atomic<double>, kBandNum> dynamic_rms_length_{};
        std::array<zlchore::thread::Notifier, kBandNum> dynamic_rms_mix_update_{};
        std::array<std::atomic<double>, kBandNum> dynamic_rms_mix_{};
        // histogram for dynamic auto-threshold
        double hist_unit_decay_{1.0}, slow_hist_unit_decay_{1.0};
        std::array<double, 3> hist_percentiles_{0.1, 0.5, 0.9};
        std::array<double, 3> hist_target_temp_{};
        std::array<double, 3> hist_results_{};
        std::array<zldsp::histogram::Histogram<double>, kBandNum> histograms_
            = make_array_of<zldsp::histogram::Histogram<double>, kBandNum>(-80.0, 0.0, static_cast<size_t>(80));
        std::array<zldsp::histogram::Histogram<double>, kBandNum> slow_histograms_
            = make_array_of<zldsp::histogram::Histogram<double>, kBandNum>(-80.0, 0.0, static_cast<size_t>(80));
        // Ont-EQ: the automatic threshold learns from sound only (a pause must not pull it down), for the
        // first seconds of sound, and then holds until the level has clearly moved
        static constexpr double kLearnGateDb = -70.0, kLearnSeconds = 8.0, kLearnMoveDb = 6.0;
        std::array<double, kBandNum> c_learn_heard_{}, c_learn_knee_{};
        std::array<double, kBandNum> c_learn_held_ = [] { std::array<double, kBandNum> a{}; a.fill(-40.0); return a; }();
        double c_learn_sr_{48000.0};
        std::array<std::atomic<double>, kBandNum> learned_thresholds_{};
        std::array<std::atomic<double>, kBandNum> learned_knees_{};
        // array to hold dynamic gains
        std::array<std::atomic<double>, kBandNum> current_gains_{};
        std::array<std::atomic<double>, kBandNum> dynamic_side_loudness_display_{};

        std::array<std::vector<double>, 2> pre_main_buffers_{};
        std::array<double*, 2> pre_main_pointers_{};

        std::atomic<bool> editor_on_{false};
        bool c_editor_on_{false};
        std::atomic<bool> match_bypass_on_{false};
        bool c_match_bypass_on_{false};
        // Ont-EQ: 0 = processed, 1 = dry; ramps over ~20 ms so bypass never clicks
        double bypass_mix_{0.0};
        CompareMatcher compare_;
        std::atomic<bool> compare_on_{false};
        bool c_compare_on_{false};
        double c_compare_gain_{1.0};
        double compare_latched_gain_{1.0}; // match gain frozen when Compare starts: no level drift while listening
        bool compare_was_on_{false};
        std::atomic<float> latched_db_{0.f};
        std::atomic<bool> latched_db_set_{false};
        // Ont-EQ: how much of the output tail (phase flip, output stereo, Character, pan) is applied: 1 when the
        // processed signal plays, 0 when the dry one does (Compare, match bypass). It follows the dry mix after
        // the latency the dry signal goes through, so it changes when the dry signal reaches the tail.
        double tail_mix_{1.0}, tail_target_{1.0};
        int tail_wait_{0};
        std::array<std::vector<double>, 2> tail_dry_{};
        std::atomic<bool> latency_changed_{false}, side_levels_wanted_{false};
        double sample_rate_{48000.0};
        double bypass_step_{1.0 / 960.0};
        zlchore::thread::Notifier to_update_ui_{false};

        zldsp::analyzer::AnalyzerSenderBase<double, 3> analyzer_sender_{};
        // solo related
        zldsp::filter::TDF<double, kFilterSize / 2> solo_filter_;
        std::array<std::vector<double>, 2> solo_buffers_{};
        std::array<double*, 2> solo_pointers_{};
        zlchore::thread::Notifier to_update_solo_{false};
        std::atomic<size_t> solo_whole_idx_{2 * kBandNum};
        bool c_solo_on_{false};
        bool c_solo_side_{false};
        size_t c_solo_idx_{0};
        zlchore::thread::Notifier to_reset_solo_gain_{false};
        zlchore::thread::Notifier to_update_solo_gain_{false};
        std::atomic<double> solo_gain_db_{0.};
        zldsp::gain::Gain<double> solo_gain_{};
        // static gain compensation
        zlchore::thread::Notifier to_update_output_{false};
        std::atomic<bool> sgc_on_{false};
        bool c_sgc_on_{false};
        std::array<double, kBandNum> sgc_values_{};
        double c_sgc_gain_linear_{1.};
        zldsp::gain::Gain<double> sgc_gain_{};
        // auto gain compensation
        std::atomic<bool> agc_on_{false};
        bool c_agc_on_{false};
        double pre_square_sum_{1.};
        double c_agc_gain_linear_{1.};
        // loudness matcher
        std::atomic<bool> loudness_matcher_on_{false};
        bool c_loudness_matcher_on_{false};
        zldsp::loudness::LUFSMatcher<double> loudness_matcher_{true};
        // makeup gain
        zlchore::thread::Notifier to_update_makeup_{false};
        std::atomic<double> makeup_gain_linear_{};
        double c_makeup_gain_linear_{};
        zldsp::gain::Gain<double> output_gain_{};
        std::atomic<double> displayed_gain_{1.};
        // phase flip
        std::atomic<bool> phase_flip_on_{false};
        bool c_phase_flip_on_{false};
        // final output stereo selection
        std::atomic<FilterStereo> output_stereo_{FilterStereo::kStereo};
        FilterStereo c_output_stereo_{FilterStereo::kStereo};
        // lookahead
        std::atomic<double> delay_second_{0.};
        zlchore::thread::Notifier to_update_delay_{false};
        std::atomic<int> delay_latency_{0};
        bool c_delay_on_{false};
        zldsp::delay::IntegerDelay<double> delay_{};

        void prepareBuffer();

        void prepareUIStatus();

        void prepareStatus();

        void prepareDynamics();

        void prepareOneBandDynamics(size_t i);

        void prepareLRMS();

        void updateFilterParameters(size_t i);

        void prepareFilters();

        void prepareCorrectionIndices();

        void prepareCorrection();

        void prepareOutput();

        void prepareDynamicParameters();

        void requestLatencyUpdate() { latency_changed_.store(true, std::memory_order::release); }

        template <typename DynamicFilterArrayType, bool should_check_parallel = false, bool should_be_parallel = false>
        void processDynamic(DynamicFilterArrayType& dynamic_filters,
                            std::array<double*, 2> main_pointers,
                            std::array<double*, 2> side_pointers,
                            size_t num_samples);

        template <typename DynamicFilterArrayType, bool should_check_parallel, bool should_be_parallel>
        void processOneChannelDynamic(DynamicFilterArrayType& dynamic_filters,
                                      size_t lrms_idx,
                                      std::span<double*> main_pointers,
                                      std::span<double*> side_pointers1,
                                      std::span<double*> side_pointers2,
                                      size_t num_samples);

        template <bool bypass = false, bool dynamic_on = false, bool dynamic_bypass = false,
                  typename DynamicFilterArrayType>
        void processOneBandDynamic(DynamicFilterArrayType& dynamic_filters,
                                   size_t i,
                                   std::span<double*> main_pointers,
                                   std::span<double*> side_pointers,
                                   size_t num_samples);

        template <bool is_pre>
        void processParallelPrePost(std::span<double*> main_pointers, size_t num_samples);

        template <bool is_pre>
        void processParallelOneBandPrePost(size_t i, std::span<double*> main_pointers, size_t num_samples);

        // Ont-EQ: a band is dynamic when its switch is on and its type can be (the rule of prepareOneBandDynamics)
        bool wantsDynamic(size_t i, bool from_parameters = false) const;

        // Ont-EQ: the structure that has to run for what the user chose
        FilterStructure wantedStructure(bool from_parameters = false) const;

        void processZeroFaded(std::span<double*> main_pointers, size_t num_samples, bool rising, bool bypass);

        void processCorrections(StereoFIRProcessor<double>& processor, std::span<double*> main_pointers,
                                size_t num_samples, bool bypass);

        template <bool force>
        void updateSoloFilter(zldsp::filter::FilterParameters paras);

        void updateSGC();

        void updateOutputGain();
    };

    extern template void Controller::process<true>(std::array<double*, 2>, std::array<double*, 2>, size_t);

    extern template void Controller::process<false>(std::array<double*, 2>, std::array<double*, 2>, size_t);
}
