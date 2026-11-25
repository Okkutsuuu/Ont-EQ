// Ont-EQ editor. Part of a derivative of ZLEqualizer (AGPLv3).

#include "editor.hpp"

namespace ont {
    namespace {
        constexpr int kPoints = 400;
        const juce::StringArray kModes{"Minimum Phase", "Linear Phase", "Dynamic"};
        const SegStyle kQuiet{};
    }

    Editor::Editor(PluginProcessor& p) : juce::AudioProcessorEditor(&p), p_(p), model_(p), vblank_(this, [this](const double t) { onVBlank(t); }) {
        setOpaque(true); // every pixel is painted: nothing behind the window needs redrawing
        setWantsKeyboardFocus(true);
        setLookAndFeel(&look_);
        ws_.resize(kPoints);
        db_.resize(kPoints);
        for (auto& v : sums_) v.assign(kPoints, 0.f);
        skin_ = skinFromProperty(p_.ont_extra_.getProperty("ont_mode", 0));
        inst_visual_ = static_cast<bool>(p_.ont_extra_.getProperty("inst_visual", true));
        setResizable(true, false);
        getConstrainer()->setFixedAspectRatio(kW / kH);
        setResizeLimits(826, 504, 2360, 1440);
        setSize(static_cast<int>(p_.ont_extra_.getProperty("ont_w", 1180)), static_cast<int>(p_.ont_extra_.getProperty("ont_h", 720)));
        p_.getController().setEditorON(true);
        layout();
        restoreTarget();
        startTimerHz(30);
    }

    Editor::~Editor() {
        jobs_stop_->store(true);
        jobs_.removeAllJobs(true, 10000);
        endWheel();
        dialog_.reset();
        edit_.reset();
        setLookAndFeel(nullptr);
        p_.getController().setCompare(false);
        p_.getController().setSoloWholeIdx(2 * zlp::kBandNum);
        p_.getController().setEditorON(false);
        p_.ont_extra_.setProperty("ont_w", getWidth(), nullptr);
        p_.ont_extra_.setProperty("ont_h", getHeight(), nullptr);
        if (frame_log_.on) frame_log_.report();
    }

    void Editor::setSkin(const int skin) {
        skin_ = skin;
        p_.ont_extra_.setProperty("ont_mode", skin, nullptr);
        layout();
        invalidateAll();
    }

    void Editor::layout() {
        for (auto& h : hits_) h.clear();
        leds_ = {};
        hover_ = {{}, kNone, 0};
        region_rect_ = {};
        region_rect_[kRegTop] = {0.f, 0.f, kW, 45.f};
        region_rect_[kRegOver] = {0.f, 0.f, kW, kH};
        if (skin_ == 0) {
            screen_ = {10.f, 82.f, kW - 52.f, kH - 92.f};
            region_rect_[kRegStrip] = {0.f, 45.f, kW, 37.f};
            region_rect_[kRegScreen] = {0.f, 82.f, kW - 42.f, kH - 82.f}; // with the margin the dock's shadow falls into
            region_rect_[kRegSide] = {kW - 42.f, 82.f, 42.f, kH - 82.f};
        } else {
            screen_ = {66.f, 104.f, kW - 66.f - 214.f, 392.f};
            region_rect_[kRegStrip] = {0.f, 45.f, kW, 47.f};
            region_rect_[kRegSide] = {0.f, 92.f, 62.f, 416.f};
            region_rect_[kRegScreen] = {62.f, 92.f, kW - 62.f - 210.f, 416.f};
            region_rect_[kRegRead] = {kW - 210.f, 92.f, 210.f, 416.f};
            region_rect_[kRegMods] = {0.f, 508.f, kW, kH - 508.f};
        }
    }

    bool Editor::enter(const Region r) {
        region_ = r;
        if (painting_ != nullptr && !painting_->clipRegionIntersects(region_rect_[r].getSmallestIntegerContainer())) return false;
        hits_[r].clear();
        leds_[r] = false;
        return true;
    }

    void Editor::invalidate(const juce::Rectangle<float> r) {
        const auto px = (r * (static_cast<float>(getWidth()) / kW)).getSmallestIntegerContainer().getIntersection(getLocalBounds());
        if (px.isEmpty()) return;
        if (bench_driven_) bench_dirty_.add(px);
        repaint(px);
    }

    void Editor::invalidateAll() { invalidate({0.f, 0.f, kW, kH}); }

    std::vector<Editor::Hit> Editor::allHits() const {
        std::vector<Hit> all;
        for (const auto& h : hits_) all.insert(all.end(), h.begin(), h.end());
        return all;
    }

    void Editor::FrameLog::report() const {
        const auto line = [](const char* name, std::vector<float> v, const char* unit) {
            if (v.empty()) return;
            std::ranges::sort(v);
            double sum = 0.0;
            for (const auto x : v) sum += x;
            std::printf("framelog %-8s n %5zu  mean %6.2f  p50 %6.2f  p95 %6.2f  p99 %6.2f  max %6.2f %s\n", name, v.size(), sum / static_cast<double>(v.size()),
                        static_cast<double>(v[v.size() / 2]), static_cast<double>(v[v.size() * 95 / 100]), static_cast<double>(v[v.size() * 99 / 100]), static_cast<double>(v.back()), unit);
        };
        line("tick", tick_ms, "ms between ticks");
        line("paint", paint_ms, "ms per paint");
        line("clip", clip, "of the window per paint");
        line("analyse", analyse_ms, "ms per new spectrum");
        line("work", work_ms, "ms of tick per frame (band maths, analysis, animation)");
        std::fflush(stdout);
    }

    // The screen's vertical blank drives the animation, so a frame is drawn for every refresh and
    // none in between. Everything that moves is told how much time has passed, never "one more tick".
    void Editor::onVBlank(const double timestamp_s) {
        if (bench_driven_) return;
        const auto dt = last_vblank_s_ > 0.0 ? juce::jlimit(1.0 / 240.0, .1, timestamp_s - last_vblank_s_) : 1.0 / 60.0;
        last_vblank_s_ = timestamp_s;
        last_vblank_ms_ = juce::Time::getMillisecondCounterHiRes();
        tick(dt);
    }

    // only when no vertical blank arrives (the window is hidden, or there is no screen): history and
    // held gestures still need time to pass
    void Editor::timerCallback() {
        const auto now = juce::Time::getMillisecondCounterHiRes();
        const auto dt = last_timer_ms_ > 0.0 ? juce::jlimit(.001, .25, (now - last_timer_ms_) * .001) : 1.0 / 30.0;
        last_timer_ms_ = now;
        if (now - last_vblank_ms_ > 100.0 && !bench_driven_) tick(dt);
    }

    void Editor::tick(const double dt) {
        struct Timed { // how long this tick took, whichever way it leaves
            FrameLog& log;
            const double start = log.on ? juce::Time::getMillisecondCounterHiRes() : 0.0;
            ~Timed() { if (log.on) log.work_ms.push_back(static_cast<float>(juce::Time::getMillisecondCounterHiRes() - start)); }
        } timed{frame_log_};
        clock_ += dt;
        if (frame_log_.on) {
            const auto now = juce::Time::getMillisecondCounterHiRes();
            if (frame_log_.last_tick > 0.0) frame_log_.tick_ms.push_back(static_cast<float>(now - frame_log_.last_tick));
            frame_log_.last_tick = now;
        }
        const auto changed = model_.refresh();
        pruneSelection();
        if (wheel_.kind != kNone && clock_ > wheel_.until) endWheel();
        // a new spectrum at most 60 times a second; its smoothing runs every frame, so the picture
        // glides between analyses at whatever rate the screen refreshes
        analysis_wait_ += dt;
        const auto fresh_dt = analysis_wait_ >= 1.0 / (kAnalysisRate + 1.0) ? analysis_wait_ : 0.0;
        if (fresh_dt > 0.0) analysis_wait_ = 0.0;
        const auto listening = has_target_ || suggest_ || clash_id_ != 0, show_pre = analyzer_mode_ == 0, show_post = analyzer_mode_ == 1 || skin_ == 1;
        if (fresh_dt > 0.0) {
            const auto t0 = frame_log_.on ? juce::Time::getMillisecondCounterHiRes() : 0.0;
            const auto channel = analyzerChannel();
            if (listening) analyzer_.analyse(p_.tap_, false, model_.sample_rate, raw_pre_);
            if (show_pre) {
                if (listening && channel == Tap::kStereo) raw_show_ = raw_pre_;
                else analyzer_.analyse(p_.tap_, false, model_.sample_rate, raw_show_, channel);
            }
            if (show_post) analyzer_.analyse(p_.tap_, true, model_.sample_rate, raw_post_, channel);
            if (frame_log_.on) frame_log_.analyse_ms.push_back(static_cast<float>(juce::Time::getMillisecondCounterHiRes() - t0));
        }
        if (show_pre) pre_.follow(raw_show_, dt);
        if (show_post) post_.follow(raw_post_, dt);
        extrasTick(fresh_dt);
        liveTick(dt);
        featuresTick(dt);
        const auto peaks = p_.tap_.takePeaks();
        const auto fall = static_cast<float>(std::exp(-dt / .22));
        for (size_t c = 0; c < 2; ++c) meter_[c] = std::max(peaks[c], meter_[c] * fall);
        peak_hold_ = std::max(peak_hold_, std::max(meter_[0], meter_[1]));
        updateCurves();
        grabTick(dt);
        // eased transitions, each on its own short clock
        if (morph_.t < 1.0) morph_.t = std::min(1.0, morph_.t + dt / .16);
        if (model_.selected != ring_band_) {
            ring_band_ = model_.selected;
            ring_t_ = 0.0;
            dock_from_x_ = dock_x_; // where the dock is now (below zero: there is none)
        }
        if (ring_t_ < 1.0) ring_t_ = std::min(1.0, ring_t_ + dt / .14);
        if (const auto* sb = model_.find(model_.selected); sb != nullptr && skin_ == 0) {
            const auto to = dockTarget(*sb);
            dock_y_ = dock_y_ < 0.f || std::abs(to - dock_y_) < .4f ? to : dock_y_ + (to - dock_y_) * static_cast<float>(1.0 - std::exp(-dt / .045));
        } else {
            dock_y_ = -1.f; // no dock: the next one appears in place
        }
        if (fps_on_) {
            fps_tick_ms_ += (dt * 1000.0 - fps_tick_ms_) * .05;
            if (clock_ - fps_shown_at_ > .5) {
                fps_shown_at_ = clock_;
                fps_text_ = juce::String(fps_tick_ms_, 1) + " ms a frame, " + juce::String(fps_paint_ms_, 1) + " ms to paint";
                invalidate({200.f, 0.f, 250.f, 45.f});
            }
        }
        const auto stamp = chromeStamp();
        if (changed || blind_ || stamp != chrome_stamp_) { // the host switched something, or a band changed
            chrome_stamp_ = stamp;
            invalidateAll();
            return;
        }
        // lit option lights keep breathing: only the regions that hold one are painted for it
        if (visual()) for (size_t r = 0; r < kRegCount; ++r) if (leds_[r] && r != kRegScreen) invalidate(region_rect_[r]);
        // graph, meter and read-outs move with the audio; the rest is still. Nothing playing and
        // nothing gliding: the picture is already right, so paint nothing.
        double live = meter_[0] * 1e4 + meter_[1] * 1e4;
        for (size_t i = 0; i < post_.db.size(); i += 4) live += post_.db[i] + pre_.db[i] * 1.3;
        for (const auto& b : model_.bands) {
            live += live_gain_[b.idx] * 7.0 + live_side_[b.idx];
            if (spectral(b)) live += p_.getController().getSpectralStage().depth(b.idx) * 13.0;
        }
        for (const auto& z : clashes_) live += z.lo + z.hi + z.centre + z.alpha;
        for (const auto& gh : ghosts_) live += gh.freq + gh.alpha;
        if (clash_id_ != 0) for (size_t i = 0; i < clash_line_.size(); i += 4) live += clash_line_[i];
        if (suggest_mode_ == kSuggestListening) live += std::floor(suggest_heard_);
        if (leds_[kRegScreen] && visual()) live += pulse();
        live += morph_.t * 3.0 + ring_t_ * 5.0 + dock_y_ + grab_ * 11.0;
        if (has_gap_) for (size_t i = 0; i < gap_.size(); i += 8) live += gap_[i];
        if (live == live_sum_) return;
        live_sum_ = live;
        invalidate(region_rect_[kRegScreen]); // with its margin: the dock's shadow falls into it
        invalidate(region_rect_[kRegSide]);
        if (skin_ == 1) invalidate({kW - 206.f, 330.f, 192.f, 110.f});
    }

    juce::int64 Editor::chromeStamp() const {
        juce::int64 h = 17;
        const auto add = [&h](const double v) { h = h * 1000003 + static_cast<juce::int64>(std::llround(v * 100.0)); };
        add(p_.getABIndex()); add(p_.getController().getCompare() ? 1 : 0); add(p_.getLatencySamples()); add(p_.getTrackName().hashCode());
        add(p_.getController().getCompare() ? p_.getController().getCompareGainDB() * 10.0 : 0.0);
        for (const auto* id : {zlp::PAutoGain::kID, zlp::PGainQInteraction::kID, zlp::PPhaseFlip::kID, zlp::PCharacter::kID, zlp::POutputGain::kID, zlp::PExtSide::kID,
                               zlp::PGainScale::kID}) add(model_.global(id));
        for (const auto& b : model_.bands) {
            add(model_.raw(zlp::PDynamicLearn::kID, b.idx) + 2.f * model_.raw(zlp::PSpectralON::kID, b.idx));
            if (model_.raw(zlp::PDynamicLearn::kID, b.idx) > .5f) add(std::round(p_.getController().getLearnedThreshold(b.idx) * 2.0));
        }
        add(history_at_); add(static_cast<double>(history_.size())); add(static_cast<double>(solo_band_));
        add(stepped() ? 1 : 0); add(has_target_ ? 1 : 0); add(loading_target_ ? 1 : 0); add(matching_ ? 1 : 0);
        for (const auto* id : {zlp::POutputStereo::kID, zlp::POutputPan::kID, zlp::POutputPanMode::kID, zlp::PLookahead::kID}) add(model_.global(id));
        add(solo_side_ ? 1 : 0); add(fine_open_ ? 1 : 0); add(piano() ? 1 : 0);
        if (fine_open_) if (const auto* sb = model_.find(model_.selected)) {
            for (const auto* id : {zlp::PKneeW::kID, zlp::PDynamicRMSLength::kID, zlp::PDynamicRMSMix::kID, zlp::PDynamicSmooth::kID, zlp::PSideFreq::kID, zlp::PSideQ::kID,
                                   zlp::PSpectralDensity::kID, zlp::PSideLink::kID, zlp::PSideSwap::kID, zlp::PSideFilterType::kID}) add(model_.raw(id, sb->idx));
        }
        if (skin_ == 1) add(std::round(juce::Decibels::gainToDecibels(peak_hold_, -99.f) * 10.0)); // the peak read-out
        return h;
    }

    std::array<double, 3> Editor::benchFrame(const double dt, juce::Image& image) {
        bench_driven_ = true;
        const auto t0 = juce::Time::getMillisecondCounterHiRes();
        tick(dt);
        const auto t1 = juce::Time::getMillisecondCounterHiRes();
        double covered = 0.0;
        if (!bench_dirty_.isEmpty()) {
            bench_dirty_.consolidate();
            juce::Graphics g(image);
            g.addTransform(juce::AffineTransform::scale(2.f));
            g.reduceClipRegion(bench_dirty_);
            for (const auto& r : bench_dirty_) covered += static_cast<double>(r.getWidth()) * r.getHeight();
            paint(g);
        }
        const auto t2 = juce::Time::getMillisecondCounterHiRes();
        bench_dirty_.clear();
        return {t1 - t0, t2 - t1, covered / std::max(1.0, static_cast<double>(getWidth()) * getHeight())};
    }

    const Editor::Hit* Editor::hitAt(const juce::Point<float> pos) const {
        // the region painted last is on top; inside a region, so is the zone registered last
        for (auto r = static_cast<int>(kRegCount) - 1; r >= 0; --r) {
            const auto& list = hits_[static_cast<size_t>(r)];
            for (auto it = list.rbegin(); it != list.rend(); ++it) if (it->r.contains(pos)) return &*it;
        }
        return nullptr;
    }

    void Editor::setHover(const Hit* hit) {
        const Hit next = hit != nullptr ? *hit : Hit{{}, kNone, 0};
        if (next.zone == hover_.zone && next.index == hover_.index) return;
        // only the two controls involved are painted again, not the window
        const auto wide = [this](const Hit& h) {
            if (h.zone == kNone) return juce::Rectangle<float>();
            if (help_ || h.zone == kGhost) return juce::Rectangle<float>(0.f, 0.f, kW, kH); // a tip or a preview curve can be anywhere
            return h.r.expanded(h.zone == kNode || h.zone == kRangeHandle ? 14.f : 6.f);
        };
        invalidate(wide(hover_));
        hover_ = next;
        invalidate(wide(hover_));
    }

    bool Editor::hovering(const Zone z, const int index) const { return hover_.zone == z && hover_.index == index; }

    int Editor::currentMode() const {
        if (model_.structure == 5) return 1;
        if (model_.structure >= 3) return -1; // Natural Phase, chosen in the gear menu: none of the three
        return static_cast<bool>(p_.ont_extra_.getProperty("ont_new_dynamic", false)) ? 2 : 0;
    }

    void Editor::applyMode(const int mode) {
        // Minimum Phase = zero latency; Linear Phase = the FIR structure; Dynamic = zero latency with
        // new bands born dynamic (dynamic bands are always minimum phase)
        model_.setGlobal(zlp::PFilterStructure::kID, mode == 1 ? 5.f : 0.f);
        p_.ont_extra_.setProperty("ont_new_dynamic", mode == 2, nullptr);
    }

    juce::Path Editor::curvePath(const std::vector<float>& db) const {
        juce::Path path;
        for (int i = 0; i < kPoints; ++i) {
            const auto x = screen_.getX() + screen_.getWidth() * static_cast<float>(i) / (kPoints - 1);
            const auto y = gy(juce::jlimit(-rangeDb() * 1.6f, rangeDb() * 1.6f, db[static_cast<size_t>(i)]));
            i == 0 ? path.startNewSubPath(x, y) : path.lineTo(x, y);
        }
        return path;
    }

    juce::Path Editor::spectrumLine(const Grid& db, const float top) const {
        std::array<float, Analyzer::kPoints> xs{}, ys{};
        for (size_t i = 0; i < xs.size(); ++i) { // the analyser's grid is the graph's own axis: evenly spaced in x
            xs[i] = screen_.getX() + screen_.getWidth() * static_cast<float>(i) / (Analyzer::kPoints - 1);
            ys[i] = screen_.getY() + top + (screen_.getHeight() - top) * juce::jlimit(0.f, 1.2f, -db[i] / 84.f);
        }
        juce::Path line;
        smoothLine(line, xs.data(), ys.data(), Analyzer::kPoints);
        return line;
    }

    // ================================================================================== paint
    void Editor::paint(juce::Graphics& g) {
        const auto paint_start = frame_log_.on || fps_on_ ? juce::Time::getMillisecondCounterHiRes() : 0.0;
        if (frame_log_.on) {
            const auto c = g.getClipBounds();
            frame_log_.clip.push_back(static_cast<float>(c.getWidth()) * static_cast<float>(c.getHeight()) / static_cast<float>(std::max(1, getWidth() * getHeight())));
        }
        g.addTransform(juce::AffineTransform::scale(static_cast<float>(getWidth()) / kW));
        painting_ = &g;
        pruneSelection();
        updateCurves(); // a change made since the last tick (a drag event) is drawn with its own curve
        paintTopBar(g);
        if (skin_ == 0) paintAurora(g);
        else paintInstrument(g);
        if (blind_ || help_) {
            enter(kRegOver);
            if (blind_) paintBlind(g);
            if (help_) paintHelp(g);
        } else {
            hits_[kRegOver].clear();
        }
        if (mouse_down_ && pressed_.zone != kNone) { // a held button sits a little darker: it reads as pushed in
            g.setColour(juce::Colours::black.withAlpha(.22f));
            g.fillRoundedRectangle(pressed_.r.reduced(1.f), 5.f);
        }
        painting_ = nullptr;
        if (frame_log_.on || fps_on_) {
            const auto ms = juce::Time::getMillisecondCounterHiRes() - paint_start;
            if (frame_log_.on) frame_log_.paint_ms.push_back(static_cast<float>(ms));
            fps_paint_ms_ += (ms - fps_paint_ms_) * .05;
        }
    }

    void Editor::paintTopBar(juce::Graphics& g) {
        if (!enter(kRegTop)) return;
        g.setColour(skin_ == 0 ? rgb(0x0f1013) : rgb(0x1b1c1f));
        g.fillRect(0.f, 0.f, kW, 44.f);
        g.setColour(skin_ == 0 ? rgb(0x15161a) : rgb(0x18191c));
        g.fillRect(0.f, 44.f, kW, 1.f);
        g.setColour(white(.06f));
        g.fillRect(0.f, 44.f, kW, 1.f);
        text(g, "Ont-EQ", 18.f, 27.f, uiFont(14.f, "Semibold"), rgb(0xf2f2f4));
        if (fps_on_) text(g, fps_text_, 440.f, 26.f, numFont(9.5f, "Medium"), rgb(0x8b8d94), juce::Justification::right);
        SegStyle st;
        st.h = 24.f; st.pad = 12.f; st.font = 11.5f; st.track = white(.055f); st.selected = white(.14f); st.on = rgb(0xf2f2f4); st.off = rgb(0x8b8d94);
        auto r = segmented(&g, 84.f, 10.f, kSkinNames, skin_, st, hovering(kSkin, 0) ? 0 : hovering(kSkin, 1) ? 1 : -1);
        for (size_t i = 0; i < r.size(); ++i) zone(r[i], kSkin, static_cast<int>(i));
        if (skin_ == 1) { // Instrument comes in two versions: Ear is still, Visual shows the dynamics moving
            const auto vr = segmented(&g, r.back().getRight() + 14.f, 10.f, {"Ear", "Visual"}, inst_visual_ ? 1 : 0, st, hovering(kView, 0) ? 0 : hovering(kView, 1) ? 1 : -1);
            for (size_t i = 0; i < vr.size(); ++i) zone(vr[i], kView, static_cast<int>(i));
        }
        const auto name = preset_name_.isNotEmpty() ? preset_name_ : p_.getTrackName().isNotEmpty() ? p_.getTrackName() : juce::String("Default setting");
        text(g, name, kW * .5f, 26.f, uiFont(12.5f), rgb(hovering(kPresetName) ? 0xffffff : 0xd7d8dc), juce::Justification::horizontallyCentred);
        icon(g, Icon::chevLeft, 470.f, 22.f, 4.f, rgb(hovering(kPresetPrev) ? 0xd0d1d5 : 0x6f7178));
        icon(g, Icon::chevRight, kW - 470.f, 22.f, 4.f, rgb(hovering(kPresetNext) ? 0xd0d1d5 : 0x6f7178));
        zone({458.f, 10.f, 24.f, 24.f}, kPresetPrev);
        zone({kW - 482.f, 10.f, 24.f, 24.f}, kPresetNext);
        zone({490.f, 10.f, kW - 980.f, 24.f}, kPresetName);
        const auto solo_on = solo_band_ < zlp::kBandNum;
        icon(g, Icon::phones, kW - 96.f, 23.f, 5.5f, solo_on ? bandColour(solo_band_) : rgb(hovering(kTopSolo) ? 0xffffff : 0xa3a5ac));
        icon(g, Icon::gear, kW - 62.f, 22.f, 6.f, rgb(hovering(kTopGear) ? 0xffffff : 0xa3a5ac));
        text(g, "?", kW - 30.f, 27.f, uiFont(13.f, "Semibold"), rgb(help_ || hovering(kHelp) ? 0xffffff : 0xa3a5ac), juce::Justification::horizontallyCentred);
        g.setColour(rgb(help_ ? 0xd0d1d5 : 0x55575e));
        g.drawEllipse(kW - 38.5f, 13.5f, 17.f, 17.f, 1.2f);
        zone({kW - 108.f, 10.f, 24.f, 24.f}, kTopSolo);
        zone({kW - 74.f, 10.f, 24.f, 24.f}, kTopGear);
        zone({kW - 42.f, 10.f, 24.f, 24.f}, kHelp);
        icon(g, Icon::undo, kW - 420.f, 22.f, 5.f, history_at_ > 0 ? rgb(hovering(kUndo) ? 0xffffff : 0xa3a5ac) : rgb(0x55575e));
        icon(g, Icon::redo, kW - 396.f, 22.f, 5.f, history_at_ + 1 < static_cast<int>(history_.size()) ? rgb(hovering(kRedo) ? 0xffffff : 0xa3a5ac) : rgb(0x55575e));
        zone({kW - 432.f, 10.f, 24.f, 24.f}, kUndo);
        zone({kW - 408.f, 10.f, 24.f, 24.f}, kRedo);
        { // history: a small clock; the list of every step is behind it
            const auto hc = rgb(hovering(kHistory) ? 0xffffff : history_.size() > 1 ? 0xa3a5ac : 0x55575e);
            g.setColour(hc);
            g.drawEllipse(kW - 378.5f, 15.5f, 13.f, 13.f, 1.3f);
            g.fillRect(kW - 372.6f, 18.5f, 1.3f, 4.f);
            g.fillRect(kW - 372.6f, 21.4f, 3.6f, 1.3f);
            zone({kW - 384.f, 10.f, 24.f, 24.f}, kHistory);
        }
        st.pad = 10.f;
        st.pad = 9.f;
        r = segmented(&g, kW - 346.f, 10.f, {"A", "B", "C", "D"}, p_.getABIndex(), st, hovering(kAB, 0) ? 0 : hovering(kAB, 1) ? 1 : hovering(kAB, 2) ? 2 : hovering(kAB, 3) ? 3 : -1);
        for (size_t i = 0; i < r.size(); ++i) zone(r[i], kAB, static_cast<int>(i));
        const auto comparing = p_.getController().getCompare() && !blind_; // the blind test must not show which one is playing
        const juce::Rectangle<float> cmp{kW - 204.f, 10.f, comparing ? 92.f : 78.f, 24.f};
        g.setColour(comparing ? rgb(0xffc400, .2f) : white(hovering(kCompare) ? .09f : .055f));
        g.fillRoundedRectangle(cmp, 7.f);
        text(g, comparing ? "Bypass " + signedDb(p_.getController().getCompareGainDB(), 1) + " dB" : juce::String("Compare"), cmp.getCentreX(), 26.f,
             uiFont(11.5f), comparing ? rgb(0xffd666) : rgb(0xc9cacf), juce::Justification::horizontallyCentred);
        zone(cmp, kCompare);
    }

    // the graph's still parts: its ground, the shade under its top edge and the grid. Drawn once into
    // an image per skin, range and pixel scale; every frame after that is one copy.
    void Editor::paintScreenGround(juce::Graphics& g) {
        const auto px = std::round(g.getInternalContext().getPhysicalPixelScaleFactor() * 100.f) / 100.f;
        if (screen_cache_.isNull() || screen_cache_skin_ != skin_ || screen_cache_range_ != range_idx_ || std::abs(screen_cache_scale_ - px) > .001f) {
            screen_cache_skin_ = skin_;
            screen_cache_range_ = range_idx_;
            screen_cache_scale_ = px;
            screen_cache_ = juce::Image(juce::Image::RGB, juce::roundToInt(screen_.getWidth() * px), juce::roundToInt(screen_.getHeight() * px), false);
            juce::Graphics ig(screen_cache_);
            ig.addTransform(juce::AffineTransform::translation(-screen_.getX(), -screen_.getY()).scaled(px));
            const auto rd = rangeDb();
            const auto aurora = skin_ == 0;
            ig.setColour(rgb(aurora ? 0x090a0c : 0x111214));
            ig.fillRect(screen_);
            if (aurora) {
                ig.setGradientFill(juce::ColourGradient(juce::Colours::black.withAlpha(.55f), 0.f, screen_.getY(), juce::Colours::transparentBlack, 0.f, screen_.getY() + 60.f, false));
                ig.fillRect(screen_.withHeight(60.f));
            }
            for (int decade = 10; decade <= 10000; decade *= 10) {
                for (int m = 1; m <= 9; ++m) {
                    const auto f = static_cast<float>(decade * m);
                    if (f < 20.f || f > 20000.f) continue;
                    ig.setColour(white(aurora ? (m == 1 ? .034f : .011f) : (m == 1 ? .055f : .02f)));
                    ig.fillRect(std::round(fx(f)), screen_.getY(), 1.f, screen_.getHeight());
                }
            }
            if (aurora) {
                for (const auto d : {-rd, -rd * .5f, rd * .5f, rd}) {
                    ig.setColour(white(.018f));
                    ig.fillRect(screen_.getX(), std::round(gy(d)), screen_.getWidth(), 1.f);
                }
                ig.setColour(white(.075f));
                ig.fillRect(screen_.getX(), std::round(gy(0.f)), screen_.getWidth(), 1.f);
            } else { // a precise scale: twelve fine lines per side, every third one stronger
                for (int k = -12; k <= 12; ++k) {
                    ig.setColour(white(k == 0 ? .16f : k % 6 == 0 ? .045f : k % 2 == 0 ? .018f : .008f));
                    ig.fillRect(screen_.getX(), std::round(gy(rd * static_cast<float>(k) / 12.f)), screen_.getWidth(), 1.f);
                }
            }
        }
        g.setOpacity(1.f);
        g.drawImage(screen_cache_, screen_);
    }

    void Editor::paintAurora(juce::Graphics& g) {
        const auto ground = rgb(0x15161a);
        if (enter(kRegStrip)) {
        g.setColour(ground);
        g.fillRect(region_rect_[kRegStrip]);
        // ---- strip: mode, analyzer, range ----------------------------------------------------
        const float ty = 45.f;
        label(g, "MODE", 18.f, ty + 23.f, rgb(0x5d6068));
        float tx = 54.f;
        auto r = segmented(&g, tx, ty + 7.f, kModes, currentMode(), kQuiet, hovering(kMode, 0) ? 0 : hovering(kMode, 1) ? 1 : hovering(kMode, 2) ? 2 : -1);
        for (size_t i = 0; i < r.size(); ++i) zone(r[i], kMode, static_cast<int>(i));
        tx = r.back().getRight() + 22.f;
        label(g, "ANALYZER", tx, ty + 23.f, rgb(0x5d6068));
        tx += 62.f;
        SegStyle st9 = kQuiet;
        st9.pad = 9.f;
        const auto over = [this](const Zone z, const int n) { // which segment the pointer is on
            for (int i = 0; i < n; ++i) if (hovering(z, i)) return i;
            return -1;
        };
        r = segmented(&g, tx, ty + 7.f, {"Pre", "Post", "Off"}, analyzer_mode_, st9, over(kAnalyzer, 3));
        for (size_t i = 0; i < r.size(); ++i) zone(r[i], kAnalyzer, static_cast<int>(i));
        const auto latency_ms = 1000.0 * p_.getLatencySamples() / model_.sample_rate;
        text(g, (model_.structure == 3 || model_.structure == 4 ? juce::String("Natural Phase, ") : juce::String())
                + (latency_ms < .05 ? juce::String("Zero latency") : juce::String(latency_ms, 1) + " ms latency"), r.back().getRight() + 24.f, ty + 23.f, uiFont(10.f), rgb(0x4f5158));
        paintOptions(g, r.back().getRight() + 138.f, ty + 8.f, 0.f, 4);
        label(g, "RANGE", kW - 214.f, ty + 23.f, rgb(0x5d6068), juce::Justification::right);
        r = segmented(&g, kW - 206.f, ty + 7.f, {juce::String::fromUTF8("\xc2\xb1") + "3", juce::String::fromUTF8("\xc2\xb1") + "6",
                                                 juce::String::fromUTF8("\xc2\xb1") + "12", juce::String::fromUTF8("\xc2\xb1") + "24"}, range_idx_, st9, over(kRange, 4));
        for (size_t i = 0; i < r.size(); ++i) zone(r[i], kRange, static_cast<int>(i));

        }

        // ---- recessed screen -------------------------------------------------------------------
        if (enter(kRegScreen)) {
        tray_rect_ = {};
        { // the margin around the screen (the screen itself is covered by its own ground)
            juce::RectangleList<float> margin(region_rect_[kRegScreen]);
            margin.subtract(screen_.reduced(12.f));
            g.setColour(ground);
            g.fillRectList(margin);
        }
        zone(screen_, kGraph);
        {
            juce::Graphics::ScopedSaveState state(g);
            g.reduceClipRegion(screen_.toNearestInt()); // a plain rectangle: clipping to the rounded shape made every stroke dearer
            paintScreenGround(g);
            const auto rd = rangeDb();

            // analyzer: cool blue, behind everything
            if (analyzer_mode_ != 2) {
                const auto line = spectrumLine(analyzer_mode_ == 0 ? pre_.db : post_.db, 40.f);
                auto fill = line;
                fill.lineTo(screen_.getRight(), screen_.getBottom());
                fill.lineTo(screen_.getX(), screen_.getBottom());
                fill.closeSubPath();
                g.setColour(rgb(0x4080f0, .075f)); // flat: a gradient over this much area cost 3 ms a frame
                g.fillPath(fill);
                g.setColour(rgb(0x78aafa, .30f));
                g.strokePath(line, juce::PathStrokeType(1.f));
            }

            paintClash(g);
            paintTarget(g);
            paintResponses(g, true);
            paintPreview(g);
            paintTools(g, screen_.getX() + 14.f, screen_.getY() + 12.f);
            paintGhosts(g);
            const auto* sb = model_.find(model_.selected);
            if (sb != nullptr) {
                g.setColour(bandColour(sb->idx, .2f));
                g.fillRect(std::round(fx(sb->freq)), gy(sb->nodeDb()), 1.f, screen_.getBottom() - gy(sb->nodeDb()));
            }
            paintChannelCurves(g, 2.2f);

            // nodes
            const auto ring = 1.f - static_cast<float>((1.0 - ring_t_) * (1.0 - ring_t_)); // the ring closes in on a newly selected dot
            for (const auto& real : model_.bands) {
                const auto b = shownBand(real);
                const auto x = fx(b.freq), y = gy(juce::jlimit(-rd, rd, b.nodeDb()));
                const auto sel = b.idx == model_.selected, hot = hovering(kNode, static_cast<int>(b.idx));
                const auto col = bandColour(b.idx, b.on() ? 1.f : .4f);
                if (sel) {
                    g.setColour(bandColour(b.idx, .22f * ring));
                    g.fillEllipse(juce::Rectangle<float>(22.f, 22.f).withCentre({x, y}));
                }
                g.setColour(rgb(0x090a0c));
                g.fillEllipse(juce::Rectangle<float>(13.f, 13.f).withCentre({x, y}));
                g.setColour(hot ? tint(col, .3f) : col);
                g.fillEllipse(juce::Rectangle<float>(sel ? 10.f : 9.f, sel ? 10.f : 9.f).withCentre({x, y}));
                if (sel || isSelected(b.idx)) { // the ring: bright on the band the dock shows, quieter on the rest of the selection
                    const auto size = sel ? 17.f + (1.f - ring) * 9.f : 17.f;
                    g.setColour(white(sel ? .8f * ring : .45f));
                    g.drawEllipse(juce::Rectangle<float>(size, size).withCentre({x, y}), .75f);
                }
                if (b.channel != 0) text(g, kChannelShort[b.channel], x + 12.f, y - 8.f, uiFont(9.5f, "Bold"), tint(col, .25f));
                zone(juce::Rectangle<float>(22.f, 22.f).withCentre({x, y}), kNode, static_cast<int>(b.idx));
                paintNodeDynamics(g, b, x, y, sel);
            }
            // value pill on the selected band
            if (sb != nullptr) {
                const auto f = numFont(11.f, "Semibold");
                const auto t1 = freqNumber(sb->freq) + " " + freqUnit(sb->freq) + (piano() ? "  " + noteName(sb->freq) : juce::String());
                const auto t2 = (sb->hasGain() ? signedDb(sb->gain) + " dB" : kTypeNames[sb->type]) + (has_gap_ ? "   target " + signedDb(gapAt(sb->freq), 1) : juce::String());
                const auto w = textWidth(f, t1) + textWidth(f, t2) + 34.f;
                const auto x = juce::jlimit(screen_.getX() + 6.f, screen_.getRight() - w - 6.f, fx(sb->freq) - w * .5f);
                auto y = gy(juce::jlimit(-rd, rd, sb->nodeDb())) - 40.f;
                if (y < screen_.getY() + 8.f) y += 62.f;
                g.setColour(juce::Colours::black.withAlpha(.35f));
                g.fillRoundedRectangle(x, y + 3.f, w, 22.f, 11.f);
                g.setColour(rgb(0x1d1f25));
                g.fillRoundedRectangle(x, y, w, 22.f, 11.f);
                text(g, t1, x + 11.f, y + 15.f, f, rgb(0xe4e5e9));
                text(g, t2, x + w - 11.f, y + 15.f, f, tint(bandColour(sb->idx), .35f), juce::Justification::right);
            }
            for (const auto f : {50.f, 100.f, 200.f, 500.f, 1000.f, 2000.f, 5000.f, 10000.f}) {
                if (piano()) break; // the keyboard is the scale
                text(g, f >= 1000.f ? juce::String(static_cast<int>(f / 1000.f)) + "k" : juce::String(static_cast<int>(f)), fx(f) + 5.f, screen_.getBottom() - 9.f, uiFont(9.5f), rgb(0x4c4f57));
            }
            for (const auto d : {-rd, -rd * .5f, 0.f, rd * .5f, rd}) {
                text(g, signedDb(d, std::abs(d - std::round(d)) > .01f ? 1 : 0), screen_.getRight() - 8.f, gy(d) - 5.f, uiFont(9.5f), rgb(0x4c4f57), juce::Justification::right);
            }
            paintLasso(g);
            paintGrab(g);
            paintPiano(g);
            if (analyzer_mode_ != 2 && analyzerChannel() != 0) { // say so when the analyser is not hearing both channels
                label(g, "ANALYZER: " + kChannelNames[analyzerChannel()].toUpperCase(), screen_.getRight() - 46.f, screen_.getY() + 25.f, rgb(0x6b6e76), juce::Justification::right);
            }
            if (model_.bands.empty()) {
                text(g, "Double-click anywhere to add a band", screen_.getCentreX(), screen_.getCentreY() - 40.f, uiFont(13.f), rgb(0x5d6068), juce::Justification::horizontallyCentred);
            }
        }
        { // the rounded corners: the ground colour over what the plain clip let through
            juce::Path corners;
            corners.addRectangle(screen_);
            corners.addRoundedRectangle(screen_, 12.f);
            corners.setUsingNonZeroWinding(false);
            g.setColour(ground);
            g.fillPath(corners);
        }
        g.setColour(white(.05f));
        g.drawRoundedRectangle(screen_.reduced(.5f), 12.f, 1.f);
        if (const auto* sb = model_.find(model_.selected)) {
            if (ring_t_ < 1.0 && dock_from_x_ < 0.f) { // there was no dock: it fades in rather than popping up
                g.beginTransparencyLayer(1.f - static_cast<float>((1.0 - ring_t_) * (1.0 - ring_t_)));
                paintDock(g, *sb);
                g.endTransparencyLayer();
            } else {
                paintDock(g, *sb);
            }
        } else {
            dock_x_ = -1.f;
        }
        }

        // output meter
        if (!enter(kRegSide)) return;
        g.setColour(ground);
        g.fillRect(region_rect_[kRegSide]);
        for (size_t c = 0; c < 2; ++c) {
            const juce::Rectangle<float> track{kW - 29.f + static_cast<float>(c) * 7.f, screen_.getY() + 8.f, 4.5f, screen_.getHeight() - 98.f};
            g.setColour(white(.05f));
            g.fillRoundedRectangle(track, 2.f);
            const auto level = juce::jlimit(0.f, 1.f, 1.f + juce::Decibels::gainToDecibels(meter_[c], -60.f) / 60.f);
            g.setGradientFill(juce::ColourGradient(rgb(0x9fd8ff), 0.f, track.getY(), rgb(0x3d6fd6), 0.f, track.getBottom(), false));
            g.fillRoundedRectangle(track.withTop(track.getBottom() - track.getHeight() * level), 2.f);
        }
        paintOutput(g, kW - 22.f, kH - 94.f);
        text(g, signedDb(model_.global(zlp::POutputGain::kID), 1), kW - 22.f, kH - 26.f, numFont(9.5f, "Bold"), rgb(hovering(kOutGain) ? 0xffffff : 0xa3a5ac), juce::Justification::horizontallyCentred);
        label(g, "OUT", kW - 22.f, kH - 15.f, rgb(0x5d6068), juce::Justification::horizontallyCentred, 7.5f);
        zone({kW - 40.f, kH - 40.f, 38.f, 32.f}, kOutGain);
    }

    // the dock sits at the bottom, and goes to the top while the selected dot is where it would be
    float Editor::dockTarget(const Band& b) {
        const float h = 56.f, lift = 10.f, low = screen_.getBottom() - h - 18.f;
        const auto node_y = gy(juce::jlimit(-rangeDb(), rangeDb(), b.nodeDb()));
        if (node_y > low - lift - 16.f) dock_top_ = true;
        else if (node_y < low - lift - 44.f) dock_top_ = false;
        return dock_top_ ? screen_.getY() + 18.f + lift : low;
    }

    void Editor::beginMorph() {
        morph_.bands = model_.bands;
        for (const auto& b : model_.bands) morph_.db[b.idx] = curves_[b.idx].db;
        morph_.sums = sums_;
        morph_.t = 0.0;
    }

    const std::vector<float>& Editor::shown(const std::vector<float>& now, const std::vector<float>& was) const {
        if (morph_.t >= 1.0 || was.size() != now.size()) return now;
        const auto e = morphEase();
        morph_tmp_.resize(now.size());
        for (size_t i = 0; i < now.size(); ++i) morph_tmp_[i] = was[i] + (now[i] - was[i]) * e;
        return morph_tmp_;
    }

    Band Editor::shownBand(const Band& b) const {
        if (morph_.t >= 1.0) return b;
        for (const auto& was : morph_.bands) {
            if (was.idx != b.idx) continue;
            auto out = b;
            const auto e = morphEase();
            out.freq = was.freq * std::exp2(std::log2(b.freq / was.freq) * e);
            out.gain = was.gain + (b.gain - was.gain) * e;
            out.target = was.target + (b.target - was.target) * e;
            return out;
        }
        return b;
    }

    void Editor::paintDock(juce::Graphics& g, const Band& b) {
        const float w = 780.f, h = 56.f, lift = 10.f, rad = 26.f;
        const auto ease = 1.f - static_cast<float>((1.0 - ring_t_) * (1.0 - ring_t_));
        const float home = juce::jlimit(screen_.getX() + 14.f, screen_.getRight() - w - 14.f, fx(b.freq) - w * .5f), low = screen_.getBottom() - h - 18.f;
        const float x = ring_t_ < 1.0 && dock_from_x_ >= 0.f ? dock_from_x_ + (home - dock_from_x_) * ease : home;
        dock_x_ = x;
        juce::ignoreUnused(low);
        const float y = dock_y_ >= 0.f ? dock_y_ : dockTarget(b);
        const float cx = x + w * .5f, my = y + h * .5f;
        const auto col = bandColour(b.idx);
        // the body is static for a band colour: blurring its shadow every frame was the top paint cost
        const float margin = 60.f;
        const auto px = std::round(g.getInternalContext().getPhysicalPixelScaleFactor() * 100.f) / 100.f;
        if (dock_cache_.isNull() || dock_cache_colour_ != col.getARGB() || std::abs(dock_cache_scale_ - px) > .001f) {
            dock_cache_colour_ = col.getARGB();
            dock_cache_scale_ = px;
            dock_cache_ = juce::Image(juce::Image::ARGB, juce::roundToInt((w + margin * 2.f) * px), juce::roundToInt((h + lift + margin * 2.f) * px), true);
            juce::Graphics ig(dock_cache_);
            ig.addTransform(juce::AffineTransform::scale(px));
            const float ox = margin, oy = margin + lift, ocx = ox + w * .5f;
            juce::Path dock; // a low arch that rises under the gain
            dock.startNewSubPath(ox + rad, oy);
            dock.cubicTo(ox + w * .26f, oy, ox + w * .30f, oy - lift, ox + w * .42f, oy - lift);
            dock.lineTo(ox + w * .58f, oy - lift);
            dock.cubicTo(ox + w * .70f, oy - lift, ox + w * .74f, oy, ox + w - rad, oy);
            dock.quadraticTo(ox + w, oy, ox + w, oy + rad);
            dock.lineTo(ox + w, oy + h - rad);
            dock.quadraticTo(ox + w, oy + h, ox + w - rad, oy + h);
            dock.lineTo(ox + rad, oy + h);
            dock.quadraticTo(ox, oy + h, ox, oy + h - rad);
            dock.lineTo(ox, oy + rad);
            dock.quadraticTo(ox, oy, ox + rad, oy);
            dock.closeSubPath();
            juce::DropShadow(juce::Colours::black.withAlpha(.6f), 34, {0, 16}).drawForPath(ig, dock);
            ig.setGradientFill(juce::ColourGradient(rgb(0x2b2e35), 0.f, oy - lift, rgb(0x17181c), 0.f, oy + h, false));
            ig.fillPath(dock);
            {
                juce::Graphics::ScopedSaveState state(ig);
                ig.reduceClipRegion(dock);
                // light in the band's colour falling on the top edge; a soft raised bridge under the gain
                ig.setGradientFill(juce::ColourGradient(col.withAlpha(.12f), ocx, oy - lift - 30.f, col.withAlpha(0.f), ocx, oy - lift - 30.f + w * .5f, true));
                ig.fillRect(ox, oy - lift, w, h + lift);
                ig.setGradientFill(juce::ColourGradient(white(.075f), ocx, oy + 6.f, white(0.f), ocx + 190.f, oy + 10.f, true));
                ig.fillRect(ocx - 200.f, oy - lift, 400.f, h + lift);
            }
            ig.setGradientFill(juce::ColourGradient(col.withAlpha(.5f), 0.f, oy - lift, juce::Colours::black.withAlpha(.5f), 0.f, oy + h, false));
            ig.strokePath(dock, juce::PathStrokeType(1.f));
        }
        g.setOpacity(1.f);
        g.drawImage(dock_cache_, {x - margin, y - lift - margin, w + margin * 2.f, h + lift + margin * 2.f});
        if (b.dynamic) paintTray(g, b, cx, y, h, lift);
        zone({x, y - lift, w, h + lift}, kNone); // the dock swallows clicks meant for the graph

        const auto groove = [&g, y, h](const float gx) {
            g.setGradientFill(juce::ColourGradient(juce::Colours::black.withAlpha(.55f), 0.f, y + h * .5f, juce::Colours::transparentBlack, 0.f, y + 6.f, false));
            g.fillRect(gx, y + 6.f, 1.f, h - 12.f);
            g.setGradientFill(juce::ColourGradient(white(.07f), 0.f, y + h * .5f, white(0.f), 0.f, y + 6.f, false));
            g.fillRect(gx + 1.f, y + 6.f, 1.f, h - 12.f);
        };
        const auto value = [&](const float vx, const juce::String& name, const juce::String& val, const juce::String& unit, const float size, const Zone z, const bool live) {
            const auto nf = numFont(size), uf = uiFont(9.f, "Semibold");
            const auto vw = textWidth(nf, val), uw = unit.isEmpty() ? 0.f : textWidth(uf, unit) + 2.5f, bx = vx - (vw + uw) * .5f, base = y + h - 13.f;
            label(g, name, vx, base - size + 1.f, rgb(0x6b6e76), juce::Justification::horizontallyCentred, 7.5f);
            text(g, val, bx, base + 1.f, nf, juce::Colours::black.withAlpha(.6f));
            text(g, val, bx, base, nf, live ? tint(col, hovering(z) ? .7f : .5f) : rgb(0x55585f));
            if (unit.isNotEmpty()) text(g, unit, bx + vw + 2.5f, base, uf, rgb(0x7b7e86));
            zone({vx - 66.f, y - lift + 4.f, 132.f, h + lift - 8.f}, z);
        };
        value(cx - 138.f, "FREQ", freqNumber(b.freq), freqUnit(b.freq), 24.f, kDockFreq, true);
        if (b.isCut()) value(cx + 2.f, "SLOPE", juce::String(b.slopeDb()), "dB/oct", 26.f, kDockSlope, true);
        else value(cx + 2.f, "GAIN", b.hasGain() ? signedDb(b.gain) : juce::String::fromUTF8("\xe2\x80\x94"), b.hasGain() ? "dB" : "", 26.f, kDockGain, b.hasGain());
        value(cx + 138.f, "Q", juce::String(b.q, 2), "", 24.f, kDockQ, true);
        for (const auto dx : {-208.f, -70.f, 70.f, 208.f}) groove(std::round(cx + dx));

        // left wing: which band, what shape
        float lx = x + 22.f;
        g.setColour(col);
        g.fillEllipse(lx + 1.f, my - 13.f, 8.f, 8.f);
        text(g, "Band " + juce::String(static_cast<int>(b.idx) + 1), lx + 15.f, my - 5.f, uiFont(12.f, "Semibold"), rgb(0xe6e7ea));
        icon(g, Icon::chevLeft, lx + 72.f, my - 9.5f, 2.6f, rgb(hovering(kDockPrev) ? 0xd0d1d5 : 0x5f6168));
        icon(g, Icon::chevRight, lx + 86.f, my - 9.5f, 2.6f, rgb(hovering(kDockNext) ? 0xd0d1d5 : 0x5f6168));
        zone({lx + 64.f, my - 18.f, 14.f, 17.f}, kDockPrev);
        zone({lx + 79.f, my - 18.f, 14.f, 17.f}, kDockNext);
        const auto type_font = uiFont(11.f);
        {
            juce::Path shape;
            shape.startNewSubPath(lx, my + 15.f);
            shape.quadraticTo(lx + 7.f, my + 4.f, lx + 14.f, my + 15.f);
            g.setColour(rgb(0x8b8d94));
            g.strokePath(shape, juce::PathStrokeType(1.2f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
        }
        lx += 20.f;
        text(g, kTypeNames[b.type], lx, my + 15.f, type_font, rgb(hovering(kDockType) ? 0xd0d1d5 : 0x9a9ca3));
        const auto tw = textWidth(type_font, kTypeNames[b.type]);
        icon(g, Icon::chevDown, lx + tw + 8.f, my + 11.5f, 2.6f, rgb(0x5f6168));
        zone({lx - 4.f, my + 2.f, tw + 20.f, 18.f}, kDockType);
        if (!b.isCut()) {
            text(g, juce::String(b.slopeDb()) + " dB/oct", lx + tw + 22.f, my + 15.f, uiFont(9.5f), rgb(hovering(kDockSlope) ? 0x9a9ca3 : 0x55585f));
            zone({lx + tw + 18.f, my + 2.f, 62.f, 18.f}, kDockSlope);
        }

        // right wing: routing, dynamics amount, state. Kept quiet.
        float rx = cx + 226.f;
        SegStyle st;
        st.h = 16.f; st.pad = 6.f; st.font = 8.5f; st.weight = "Semibold"; st.track = juce::Colours::black.withAlpha(.2f); st.selected = white(.06f);
        st.on = b.channel == 0 ? rgb(0x8f9198) : tint(col, .4f); st.off = rgb(0x4f5259);
        const int order[] = {0, 3, 4, 1, 2}; // ST M S L R
        int current = 0;
        for (int i = 0; i < 5; ++i) if (order[i] == b.channel) current = i;
        int seg_hover = -1;
        for (int i = 0; i < 5; ++i) if (hovering(kDockChannel, order[i])) seg_hover = i;
        const auto seg = segmented(&g, rx, my - 19.f, {"ST", "M", "S", "L", "R"}, current, st, seg_hover);
        for (size_t i = 0; i < seg.size(); ++i) zone(seg[i], kDockChannel, order[i]);
        label(g, "DYN", rx + 1.f, my + 15.f, rgb(0x5d6068), juce::Justification::left, 7.5f);
        const auto dyn_text = b.dynamic ? signedDb(b.range(), 1) : juce::String("off");
        text(g, dyn_text, rx + 26.f, my + 15.5f, numFont(11.5f, "Bold"), b.dynamic ? rgb(hovering(kDockDyn) ? 0xffffff : 0xc3c5ca) : rgb(hovering(kDockDyn) ? 0x9a9ca3 : 0x62656c));
        if (b.dynamic) text(g, "dB", rx + 28.f + textWidth(numFont(11.5f, "Bold"), dyn_text), my + 15.5f, uiFont(8.f, "Semibold"), rgb(0x5d6068));
        zone({rx - 2.f, my + 3.f, 84.f, 18.f}, kDockDyn);
        const auto soloed = solo_band_ == b.idx;
        icon(g, Icon::phones, rx + 112.f, my - 12.f, 3.8f, soloed ? col : rgb(hovering(kDockSolo) ? 0xc3c5ca : 0x5f6168));
        icon(g, Icon::power, rx + 112.f, my + 10.5f, 4.f, b.on() ? col.withAlpha(hovering(kDockPower) ? 1.f : .6f) : rgb(0x5f6168));
        icon(g, Icon::trash, rx + 134.f, my + 11.5f, 4.f, rgb(hovering(kDockDelete) ? 0xff6b6b : 0x5f6168));
        icon(g, Icon::gear, rx + 134.f, my - 11.f, 3.6f, rgb(hovering(kDockGear) ? 0xc3c5ca : 0x5f6168));
        zone({rx + 125.f, my - 21.f, 18.f, 18.f}, kDockGear);
        zone({rx + 103.f, my - 21.f, 18.f, 18.f}, kDockSolo);
        zone({rx + 103.f, my + 2.f, 18.f, 18.f}, kDockPower);
        zone({rx + 125.f, my + 2.f, 18.f, 18.f}, kDockDelete);
    }

    // Works out what has to be worked out: a band's response when the band changes, a moving band's
    // response when its live gain moves, and the sums when either did. Painting only draws them.
    void Editor::updateCurves() {
        const auto scale = model_.global(zlp::PGainScale::kID);
        const auto gain_q = model_.global(zlp::PGainQInteraction::kID) > .5f;
        const auto vis = visual();
        auto dirty = model_.bands != curve_bands_ || vis != curve_visual_;
        if (std::abs(model_.sample_rate - curve_sr_) > .5) {
            curve_sr_ = model_.sample_rate;
            for (int i = 0; i < kPoints; ++i) {
                const auto f = 20.f * std::pow(1000.f, static_cast<float>(i) / (kPoints - 1));
                ws_[static_cast<size_t>(i)] = static_cast<float>(2.0 * juce::MathConstants<double>::pi * std::min(static_cast<double>(f), curve_sr_ * .499) / curve_sr_);
            }
            for (auto& c : curves_) c.valid = false;
            dirty = true;
        }
        const auto differs = [](const float a, const float b) { return std::abs(a - b) > 1e-6f; };
        for (const auto& b : model_.bands) {
            auto& c = curves_[b.idx];
            if (!c.valid || !(c.band == b) || differs(c.scale, scale) || c.gain_q != gain_q) {
                // every field is compared (a sum of fields can be equal for two settings); only one that bends the curve costs a new response
                const auto bent = !c.valid || c.band.type != b.type || c.band.order != b.order || differs(c.band.freq, b.freq) || differs(c.band.gain, b.gain)
                                  || differs(c.band.q, b.q) || differs(c.band.target, b.target) || c.band.dynamic != b.dynamic || differs(c.scale, scale) || c.gain_q != gain_q;
                c.band = b; c.scale = scale; c.gain_q = gain_q; c.valid = true;
                if (bent) {
                    c.db.resize(ws_.size());
                    c.target.resize(ws_.size());
                    model_.response(b, ws_, c.db);
                    if (b.dynamic && b.hasGain()) model_.response(b, ws_, c.target, true);
                    c.live_gain = 1e9f;
                }
                dirty = true;
            }
            if (spectral(b) && b.hasGain() && vis) { // a spectral band: the gain the engine applies right now, frequency by frequency
                const auto& stage = p_.getController().getSpectralStage();
                c.live.resize(ws_.size());
                for (size_t i = 0; i < c.live.size(); ++i) {
                    const auto g = juce::roundToInt(static_cast<float>(i) * static_cast<float>(zlp::SpectralStage::kGrid - 1) / static_cast<float>(c.live.size() - 1));
                    c.live[i] = c.db[i] + stage.applied(b.idx, g);
                }
                c.live_gain = 1e9f;
                dirty = true;
            } else if (b.dynamic && b.hasGain() && vis && std::abs(live_gain_[b.idx] - c.live_gain) > .004f) { // a dynamic band is drawn where it is right now
                auto now = b;
                now.gain = c.live_gain = live_gain_[b.idx];
                c.live.resize(ws_.size());
                model_.response(now, ws_, c.live);
                dirty = true;
            }
        }
        if (!dirty) return;
        curve_bands_ = model_.bands;
        curve_visual_ = vis;
        for (auto& v : sums_) v.assign(ws_.size(), 0.f);
        has_channel_ = {};
        for (const auto& b : model_.bands) {
            if (!b.on()) continue;
            const auto& c = curves_[b.idx];
            const auto& src = b.dynamic && b.hasGain() && vis && c.live.size() == ws_.size() ? c.live : c.db;
            const auto ch = static_cast<size_t>(juce::jlimit(0, 4, b.channel));
            has_channel_[ch] = true;
            // a stereo band reaches every channel; a Mid band only the mid, and so on
            for (size_t k = 0; k < sums_.size(); ++k) if (ch == 0 || ch == k) for (size_t i = 0; i < src.size(); ++i) sums_[k][i] += src[i];
        }
    }

    int Editor::mainChannel() const {
        const auto* b = model_.find(model_.selected);
        if (b != nullptr && b->channel != 0) return b->channel;
        if (has_channel_[3] || has_channel_[4]) return 3;
        if (has_channel_[1] || has_channel_[2]) return 1;
        return 0;
    }

    // The EQ as a whole. With every band on both channels that is one curve. With bands on Left, Right,
    // Mid or Side the channels differ: the thick curve is the one being worked on, the others are thin
    // lines in their own tint, each with its letter where it leaves the thick one furthest.
    void Editor::paintChannelCurves(juce::Graphics& g, const float main_width) {
        const auto main = mainChannel();
        const auto mine = shown(sums_[static_cast<size_t>(main)], morph_.sums[static_cast<size_t>(main)]); // a copy: the glide's scratch buffer is reused below
        if (mine.size() != ws_.size()) return;
        const juce::Colour tints[5] = {rgb(0xf6f6f7), rgb(0xffb8cc), rgb(0xb4f0c6), rgb(0xffd9a0), rgb(0x9fd8ff)};
        int tagged = -1;
        float widest = .05f;
        for (int ch = 1; ch <= 4; ++ch) {
            const auto pair = ch <= 2 ? has_channel_[1] || has_channel_[2] : has_channel_[3] || has_channel_[4];
            if (ch == main || !pair) continue;
            const auto other = shown(sums_[static_cast<size_t>(ch)], morph_.sums[static_cast<size_t>(ch)]);
            size_t at = 0;
            float far = 0.f;
            for (size_t i = 0; i < other.size(); ++i) if (std::abs(other[i] - mine[i]) > far) { far = std::abs(other[i] - mine[i]); at = i; }
            if (far < .05f) continue; // the same curve: nothing to show
            g.setColour(tints[ch].withAlpha(.8f));
            g.strokePath(curvePath(other), juce::PathStrokeType(1.3f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
            const auto x = screen_.getX() + screen_.getWidth() * static_cast<float>(at) / static_cast<float>(other.size() - 1);
            const auto up = other[at] > mine[at];
            text(g, kChannelShort[ch], x, gy(juce::jlimit(-rangeDb(), rangeDb(), other[at])) + (up ? -6.f : 14.f), uiFont(9.5f, "Bold"), tints[ch], juce::Justification::horizontallyCentred);
            if (far > widest) { widest = far; tagged = static_cast<int>(at); }
        }
        const auto curve = curvePath(mine);
        if (skin_ == 0) {
            g.setColour(juce::Colours::black.withAlpha(.5f));
            g.strokePath(curve, juce::PathStrokeType(main_width + 1.f, juce::PathStrokeType::curved), juce::AffineTransform::translation(0.f, 1.5f));
        }
        g.setColour(skin_ == 0 ? rgb(0xf6f6f7) : rgb(0xecebe7));
        g.strokePath(curve, juce::PathStrokeType(main_width, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
        if (tagged >= 0 && main != 0) { // which channel the thick curve is
            const auto x = screen_.getX() + screen_.getWidth() * static_cast<float>(tagged) / static_cast<float>(mine.size() - 1);
            const auto partner = sums_[static_cast<size_t>(main <= 2 ? 3 - main : 7 - main)][static_cast<size_t>(tagged)];
            const auto up = mine[static_cast<size_t>(tagged)] >= partner;
            text(g, kChannelShort[main], x, gy(juce::jlimit(-rangeDb(), rangeDb(), mine[static_cast<size_t>(tagged)])) + (up ? -7.f : 15.f), uiFont(9.5f, "Bold"),
                 skin_ == 0 ? rgb(0xf6f6f7) : rgb(0xecebe7), juce::Justification::horizontallyCentred);
        }
    }

    // the band a click would make here: a faint line, dashed while a selection means the click deselects first
    void Editor::paintPreview(juce::Graphics& g) {
        if (!preview_on_ || preview_db_.size() != ws_.size()) return;
        const auto line = curvePath(preview_db_);
        g.setColour(white(.16f));
        if (selection_.empty()) {
            g.strokePath(line, juce::PathStrokeType(1.f));
            return;
        }
        juce::Path dashed;
        const float dashes[] = {3.f, 4.f};
        juce::PathStrokeType(1.f).createDashedStroke(dashed, line, dashes, 2);
        g.fillPath(dashed);
    }

    void Editor::paintLasso(juce::Graphics& g) {
        if (drag_zone_ != kLasso || !press_moved_) return;
        const auto box = juce::Rectangle<float>(drag_from_, lasso_to_).getIntersection(screen_);
        g.setColour(white(.05f));
        g.fillRect(box);
        g.setColour(white(.28f));
        g.drawRect(box, 1.f);
    }

    // every band's own curve (and its dynamic target, dashed)
    void Editor::paintResponses(juce::Graphics& g, const bool fills) {
        // with many bands only the selected one keeps its fill: two dozen full-width fills cost 5 ms a frame
        const auto fill_all = fills && model_.bands.size() <= 10;
        const auto below = [this](juce::Path& path, const std::vector<float>& db) { // closes `path` back along another curve
            for (int i = kPoints - 1; i >= 0; --i) {
                path.lineTo(screen_.getX() + screen_.getWidth() * static_cast<float>(i) / (kPoints - 1), gy(juce::jlimit(-rangeDb() * 1.6f, rangeDb() * 1.6f, db[static_cast<size_t>(i)])));
            }
            path.closeSubPath();
        };
        for (const auto& b : model_.bands) {
            const auto& c = curves_[b.idx];
            if (!c.valid || c.db.size() != ws_.size()) continue;
            const auto sel = b.idx == model_.selected;
            const auto alpha = b.on() ? 1.f : .35f;
            const auto line = curvePath(shown(c.db, morph_.db[b.idx]));
            // a dynamic band is drawn where it is right now: the white curve bends with the music
            const auto moving = b.dynamic && b.hasGain() && visual() && c.live.size() == ws_.size();
            if (moving) {
                if (sel || model_.bands.size() <= 10) { // the room it has to move in (with many bands: the selected one only)
                    juce::Path field = line;
                    below(field, c.target);
                    g.setColour(bandColour(b.idx, (sel ? .13f : .07f) * alpha));
                    g.fillPath(field);
                    // and how much of it is in use right now: a filled area that swells and shrinks with the music
                    juce::Path applied = line;
                    below(applied, c.live);
                    g.setColour(bandColour(b.idx, .30f * alpha));
                    g.fillPath(applied);
                }
                g.setColour(bandColour(b.idx, (.55f + .45f * activity(b)) * alpha));
                g.strokePath(curvePath(c.live), juce::PathStrokeType(1.6f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
            }
            if (!moving && (fill_all || (fills && sel))) {
                auto fill = line;
                fill.lineTo(screen_.getRight(), gy(0.f));
                fill.lineTo(screen_.getX(), gy(0.f));
                fill.closeSubPath();
                g.setColour(bandColour(b.idx, (sel ? .10f : .04f) * alpha));
                g.fillPath(fill);
            }
            // a moving band is its live line; its resting and furthest curves are drawn for the selected one only
            if (!moving || sel) {
                g.setColour(bandColour(b.idx, (fills ? (sel ? .6f : .2f) : (sel ? .9f : .32f)) * alpha));
                g.strokePath(line, juce::PathStrokeType(1.f));
            }
            if (b.dynamic && b.hasGain() && (!moving || sel)) {
                juce::Path dashed;
                const float dashes[] = {2.f, 4.f};
                juce::PathStrokeType(1.f).createDashedStroke(dashed, curvePath(c.target), dashes, 2);
                g.setColour(bandColour(b.idx, .5f * alpha));
                g.fillPath(dashed);
            }
        }
    }

    void Editor::paintInstrument(juce::Graphics& g) {
        const auto ink = rgb(0xecebe7), dim = rgb(0x8a8b90), faint = rgb(0x55565b), inset = rgb(0x111214), row_label = rgb(0x6f7075);
        const auto centred = juce::Justification::horizontallyCentred;
        const auto ground = rgb(0x18191c);
        const float hy = 45.f;
        // ---- console header: mode, edit channel, range, tools ---------------------------------
        if (enter(kRegStrip)) {
        g.setColour(ground);
        g.fillRect(region_rect_[kRegStrip]);
        g.setColour(rgb(0x1b1c1f));
        g.fillRect(0.f, hy, kW, 46.f);
        g.setColour(white(.06f));
        g.fillRect(0.f, hy + 46.f, kW, 1.f);
        SegStyle st;
        st.h = 26.f; st.pad = 12.f; st.font = 11.5f; st.track = white(.055f); st.selected = white(.14f); st.on = rgb(0xf2f2f4); st.off = rgb(0x8b8d94);
        auto solid = st; // the mode is the one bright control on the header
        solid.selected = ink; solid.on = rgb(0x141518); solid.weight = "Semibold";
        label(g, "MODE", 18.f, hy + 28.f, dim, juce::Justification::left, 9.f);
        const auto over = [this](const Zone z, const int n) {
            for (int i = 0; i < n; ++i) if (hovering(z, i)) return i;
            return -1;
        };
        auto r = segmented(&g, 56.f, hy + 10.f, kModes, currentMode(), solid, over(kMode, 3));
        for (size_t i = 0; i < r.size(); ++i) zone(r[i], kMode, static_cast<int>(i));
        float x = r.back().getRight() + 26.f;
        label(g, "EDIT", x, hy + 28.f, dim, juce::Justification::left, 9.f);
        r = segmented(&g, x + 34.f, hy + 10.f, {"Stereo", "Mid", "Side"}, edit_channel_ == 3 ? 1 : edit_channel_ == 4 ? 2 : 0, st, over(kEdit, 3));
        for (size_t i = 0; i < r.size(); ++i) zone(r[i], kEdit, static_cast<int>(i));
        x = r.back().getRight() + 26.f;
        label(g, "RANGE", x, hy + 28.f, dim, juce::Justification::left, 9.f);
        st.font = 11.f; st.pad = 10.f;
        const auto pm = juce::String::fromUTF8("\xc2\xb1");
        r = segmented(&g, x + 44.f, hy + 10.f, {pm + "3", pm + "6", pm + "12", pm + "24"}, range_idx_, st, over(kRange, 4));
        for (size_t i = 0; i < r.size(); ++i) zone(r[i], kRange, static_cast<int>(i));
        st.pad = 11.f;
        r = segmented(&g, kW - 304.f, hy + 10.f, {"Stepped", "Target", "Versions", "Recall"}, stepped() ? 0 : has_target_ ? 1 : -1, st,
                      hovering(kTool, 0) ? 0 : hovering(kTool, 1) ? 1 : hovering(kTool, 2) ? 2 : hovering(kTool, 3) ? 3 : -1);
        for (size_t i = 0; i < r.size(); ++i) zone(r[i], kTool, static_cast<int>(i));
        }

        // ---- meter, graph ------------------------------------------------------------------------
        const float top = hy + 59.f, gh = 392.f;
        if (enter(kRegSide)) {
        g.setColour(ground);
        g.fillRect(region_rect_[kRegSide]);
        g.setColour(inset);
        g.fillRoundedRectangle(14.f, top, 44.f, gh, 6.f);
        for (size_t c = 0; c < 2; ++c) {
            const juce::Rectangle<float> track{30.f + static_cast<float>(c) * 7.f, top + 12.f, 4.5f, gh - 100.f};
            g.setColour(white(.05f));
            g.fillRoundedRectangle(track, 2.f);
            const auto level = juce::jlimit(0.f, 1.f, 1.f + juce::Decibels::gainToDecibels(meter_[c], -60.f) / 60.f);
            g.setGradientFill(juce::ColourGradient(rgb(0xecebe7), 0.f, track.getY(), rgb(0x77787c), 0.f, track.getBottom(), false));
            g.fillRoundedRectangle(track.withTop(track.getBottom() - track.getHeight() * level), 2.f);
        }
        paintOutput(g, 36.f, top + gh - 84.f);
        text(g, signedDb(model_.global(zlp::POutputGain::kID), 1), 36.f, top + gh - 18.f, numFont(9.5f, "Bold"), hovering(kOutGain) ? rgb(0xffffff) : ink, centred);
        zone({14.f, top + gh - 32.f, 44.f, 30.f}, kOutGain);
        label(g, "OUT", 36.f, top + gh - 7.f, dim, centred, 7.5f);
        }

        const auto rd = rangeDb();
        const auto* sb = model_.find(model_.selected);
        if (enter(kRegScreen)) {
        {
            juce::RectangleList<float> margin(region_rect_[kRegScreen]);
            margin.subtract(screen_.reduced(6.f));
            g.setColour(ground);
            g.fillRectList(margin);
        }
        zone(screen_, kGraph);
        {
            juce::Graphics::ScopedSaveState state(g);
            g.reduceClipRegion(screen_.toNearestInt());
            paintScreenGround(g);
            auto spectrum = spectrumLine(post_.db, 30.f);
            spectrum.lineTo(screen_.getRight(), screen_.getBottom());
            spectrum.lineTo(screen_.getX(), screen_.getBottom());
            spectrum.closeSubPath();
            g.setColour(ink.withAlpha(.05f));
            if (visual()) g.fillPath(spectrum);
            paintClash(g);
            paintTarget(g);
            paintResponses(g, false);
            paintPreview(g);
            paintTools(g, screen_.getX() + 10.f, screen_.getBottom() - 54.f);
            paintGhosts(g);
            if (sb != nullptr) {
                g.setColour(bandColour(sb->idx, .7f));
                g.fillRect(std::round(fx(sb->freq)), screen_.getY(), 1.f, screen_.getHeight());
            }
            paintChannelCurves(g, 1.5f);
            for (const auto& real : model_.bands) {
                const auto b = shownBand(real);
                const auto px = fx(b.freq), py = gy(juce::jlimit(-rd, rd, b.nodeDb()));
                const auto sel = b.idx == model_.selected, hot = hovering(kNode, static_cast<int>(b.idx));
                const auto col = bandColour(b.idx, b.on() ? 1.f : .4f);
                const auto disc = juce::Rectangle<float>(sel ? 12.f : 10.f, sel ? 12.f : 10.f).withCentre({px, py});
                g.setColour(sel ? col : hot || isSelected(b.idx) ? col.withAlpha(.35f) : inset);
                g.fillEllipse(disc);
                g.setColour(col);
                g.drawEllipse(disc, 1.5f);
                text(g, juce::String(static_cast<int>(b.idx) + 1), px, py - 10.f, numFont(9.f, "Semibold"), sel ? col : dim, centred);
                zone(juce::Rectangle<float>(22.f, 22.f).withCentre({px, py}), kNode, static_cast<int>(b.idx));
                paintNodeDynamics(g, b, px, py, sel);
            }
            for (const auto f : {20.f, 50.f, 100.f, 200.f, 500.f, 1000.f, 2000.f, 5000.f, 10000.f, 20000.f}) {
                if (piano()) break;
                text(g, f >= 1000.f ? juce::String(static_cast<int>(f / 1000.f)) + "k" : juce::String(static_cast<int>(f)),
                     std::min(fx(f) + 4.f, screen_.getRight() - 22.f), screen_.getBottom() - 7.f, numFont(9.f, "Medium"), faint);
            }
            for (const auto d : {-rd, -rd * .5f, 0.f, rd * .5f, rd}) {
                text(g, signedDb(d, std::abs(d - std::round(d)) > .01f ? 1 : 0), screen_.getRight() - 6.f, gy(d) - 4.f, numFont(9.f, "Medium"), faint, juce::Justification::right);
            }
            paintLasso(g);
            paintGrab(g);
            paintPiano(g);
            if (fine_open_ && sb != nullptr && sb->dynamic) paintFine(g, *sb, screen_.getCentreX(), screen_.getBottom() - 100.f, -38.f);
            if (visual() && analyzerChannel() != 0) {
                label(g, "SPECTRUM: " + kChannelNames[analyzerChannel()].toUpperCase(), screen_.getRight() - 40.f, screen_.getY() + 22.f, faint, juce::Justification::right);
            }
            if (model_.bands.empty()) text(g, "Double-click the graph, or press + on a module, to add a band", screen_.getCentreX(), screen_.getCentreY() - 30.f, uiFont(12.5f), dim, centred);
        }
        {
            juce::Path corners;
            corners.addRectangle(screen_);
            corners.addRoundedRectangle(screen_, 6.f);
            corners.setUsingNonZeroWinding(false);
            g.setColour(ground);
            g.fillPath(corners);
        }
        if (sb != nullptr) { // the read-out tag rides the selected band's line
            const auto f = numFont(10.5f, "Bold");
            const auto s = freqNumber(sb->freq) + " " + freqUnit(sb->freq) + "   " + (sb->hasGain() ? signedDb(sb->gain) + " dB" : kTypeNames[sb->type])
                           + "   Q " + juce::String(sb->q, 2) + (has_gap_ ? "   target " + signedDb(gapAt(sb->freq), 1) : juce::String());
            const auto w = textWidth(f, s) + 16.f;
            const auto tx = juce::jlimit(screen_.getX() + 4.f, screen_.getRight() - w - 4.f, fx(sb->freq) - w * .5f);
            g.setColour(bandColour(sb->idx));
            g.fillRoundedRectangle(tx, screen_.getY() + 8.f, w, 20.f, 4.f);
            text(g, s, tx + 8.f, screen_.getY() + 22.f, f, rgb(0x16110a));
        }
        }

        // ---- read-out column ---------------------------------------------------------------------
        const juce::Rectangle<float> ro{kW - 206.f, top, 192.f, gh};
        if (enter(kRegRead)) {
        g.setColour(ground);
        g.fillRect(region_rect_[kRegRead]);
        g.setColour(rgb(0x131417));
        g.fillRoundedRectangle(ro, 6.f);
        if (sb != nullptr) {
            g.setColour(bandColour(sb->idx));
            g.fillRect(ro.getX() + 14.f, ro.getY() + 16.f, 3.f, 13.f);
            text(g, "BAND " + juce::String(static_cast<int>(sb->idx) + 1), ro.getX() + 24.f, ro.getY() + 27.f, uiFont(11.f, "Semibold").withExtraKerningFactor(.05f), ink);
            {   // shape and channel; the channel shortens when the two would run into the band's name ("HIGH SHELF" does)
                const auto title = uiFont(11.f, "Semibold").withExtraKerningFactor(.05f);
                const auto tag_font = uiFont(9.f, "Semibold").withExtraKerningFactor(.09f);
                const auto room = ro.getWidth() - 38.f - textWidth(title, "BAND " + juce::String(static_cast<int>(sb->idx) + 1)) - 10.f;
                const auto full = (kTypeNames[sb->type] + juce::String::fromUTF8(" \xc2\xb7 ") + kChannelNames[sb->channel]).toUpperCase();
                label(g, textWidth(tag_font, full) <= room ? full : (kTypeNames[sb->type] + juce::String::fromUTF8(" \xc2\xb7 ") + kChannelShort[sb->channel]).toUpperCase(),
                      ro.getRight() - 14.f, ro.getY() + 27.f, dim, juce::Justification::right, 9.f);
            }
            const juce::String names[3] = {"FREQ", sb->isCut() ? "SLOPE" : "GAIN", "Q"};
            const juce::String values[3] = {sb->freq >= 1000.f ? juce::String(sb->freq / 1000.f, 3) : juce::String(sb->freq, 1),
                                            sb->isCut() ? juce::String(sb->slopeDb()) : sb->hasGain() ? signedDb(sb->gain) : juce::String::fromUTF8("\xe2\x80\x94"),
                                            juce::String(sb->q, 2)};
            const juce::String units[3] = {freqUnit(sb->freq), sb->isCut() ? "dB/oct" : sb->hasGain() ? "dB" : "", ""};
            // a cut band shows SLOPE (a menu) where the others show GAIN; its Q row is a normal Q
            const Zone zones[3] = {kModFreq, sb->isCut() ? kModQ : kModGain, kModQ};
            for (int i = 0; i < 3; ++i) {
                const auto y = ro.getY() + 70.f + static_cast<float>(i) * 52.f;
                label(g, names[i], ro.getX() + 14.f, y - 14.f, dim);
                text(g, values[i], ro.getRight() - 40.f, y + 6.f, numFont(23.f), ink, juce::Justification::right);
                text(g, units[i], ro.getRight() - 36.f, y + 6.f, uiFont(9.f, "Semibold"), dim);
                g.setColour(white(.06f));
                g.fillRect(ro.getX() + 14.f, y + 16.f, ro.getWidth() - 28.f, 1.f);
                if (i == 1 && !sb->isCut() && !sb->hasGain()) continue;
                zone({ro.getX() + 8.f, y - 26.f, ro.getWidth() - 16.f, 40.f}, zones[i], i == 1 && sb->isCut() ? -1 - static_cast<int>(sb->idx) : static_cast<int>(sb->idx));
            }
            {   // phase of this band: what was asked (the segments) and what it comes to (the word on the right)
                const auto fixed = Model::isDynamic(*sb);
                const auto does = model_.phaseOf(*sb);
                label(g, "PHASE", ro.getX() + 14.f, ro.getY() + 207.f, dim);
                label(g, does == Model::kLinearPhase ? "LINEAR" : does == Model::kNaturalPhase ? "NATURAL" : fixed ? "MINIMUM, DYNAMIC" : "MINIMUM",
                      ro.getRight() - 14.f, ro.getY() + 207.f, fixed ? faint : dim, juce::Justification::right);
                SegStyle ps;
                ps.h = 20.f; ps.pad = 11.f; ps.font = 10.5f; ps.track = white(.055f); ps.selected = white(fixed ? .06f : .14f);
                ps.on = fixed ? faint : rgb(0xf2f2f4); ps.off = fixed ? rgb(0x4a4b50) : rgb(0x8b8d94);
                const auto chosen = fixed || sb->phase == zlp::kPhaseMinimum ? 2 : sb->phase == zlp::kPhaseLinear ? 1 : 0;
                const auto pr = segmented(&g, ro.getX() + 14.f, ro.getY() + 213.f, {"Auto", "Linear", "Minimum"}, chosen, ps,
                                          fixed ? -1 : hovering(kPhase, 0) ? 0 : hovering(kPhase, 1) ? 1 : hovering(kPhase, 2) ? 2 : -1);
                if (fixed) zone(pr.front().getUnion(pr.back()), kPhase, -1); // only there for its tip
                else for (size_t i = 0; i < pr.size(); ++i) zone(pr[i], kPhase, static_cast<int>(i));
            }
        } else {
            text(g, "No band selected", ro.getCentreX(), ro.getY() + 110.f, uiFont(11.f), faint, centred);
        }
        {
            const auto comparing = p_.getController().getCompare() && !blind_;
            const juce::String names[4] = {"PRE-RING", "EQ LOUDNESS", "PEAK", "LATENCY"};
            const juce::String values[4] = {preRingText(),
                                            comparing ? signedDb(p_.getController().getCompareGainDB()) + " dB" : juce::String("hold Compare"),
                                            signedDb(juce::Decibels::gainToDecibels(peak_hold_, -99.f)) + " dBFS",
                                            latencyText()};
            for (int i = 0; i < 4; ++i) {
                const auto y = ro.getY() + 250.f + static_cast<float>(i) * 26.f;
                label(g, names[i], ro.getX() + 14.f, y, dim);
                text(g, values[i], ro.getRight() - 14.f, y, numFont(10.5f, "Medium"), i == 1 && !comparing ? faint : ink, juce::Justification::right);
            }
        }

        paintOptions(g, ro.getX() + 14.f, ro.getY() + 342.f, (ro.getWidth() - 34.f) * .5f, 2);
        }

        // ---- eight identical modules --------------------------------------------------------------
        if (!enter(kRegMods)) return;
        g.setColour(ground);
        g.fillRect(region_rect_[kRegMods]);
        const float by = top + gh + 12.f, bh = kH - by - 14.f, gap = 6.f, bw = (kW - 28.f - gap * 7.f) / 8.f;
        const auto row = model_.rowOf(model_.selected);
        const auto first = static_cast<size_t>(std::max(0, row - 7));
        for (size_t slot = 0; slot < 8; ++slot) {
            const float x0 = 14.f + static_cast<float>(slot) * (bw + gap);
            const juce::Rectangle<float> card{x0, by, bw, bh};
            const auto have = first + slot < model_.bands.size();
            if (!have) {
                const auto next = first + slot == model_.bands.size() && model_.bands.size() < zlp::kBandNum;
                g.setColour(rgb(0x202125).withAlpha(next && hovering(kModAdd) ? 1.f : .55f));
                g.fillRoundedRectangle(card, 6.f);
                g.setColour(white(.05f));
                g.drawRoundedRectangle(card.reduced(.5f), 6.f, 1.f);
                if (next) {
                    icon(g, Icon::plus, card.getCentreX(), card.getCentreY(), 6.f, hovering(kModAdd) ? ink : faint);
                    zone(card, kModAdd);
                }
                continue;
            }
            const auto& b = model_.bands[first + slot];
            const auto sel = b.idx == model_.selected;
            const auto bi = static_cast<int>(b.idx);
            const auto col = bandColour(b.idx), live = b.on() ? ink : faint;
            g.setColour(sel ? rgb(0x26272c) : isSelected(b.idx) ? rgb(0x232429) : rgb(0x202125));
            g.fillRoundedRectangle(card, 6.f);
            zone(card, kModSelect, bi);
            if (sel) { // one thin line of the band's colour is the whole selection state
                juce::Graphics::ScopedSaveState state(g);
                juce::Path clip;
                clip.addRoundedRectangle(card, 6.f);
                g.reduceClipRegion(clip);
                g.setColour(col);
                g.fillRect(x0, by, bw, 1.5f);
            }
            g.setColour(col.withAlpha(sel ? 1.f : .14f));
            g.fillRoundedRectangle(x0 + 6.f, by + 8.f, 20.f, 20.f, 4.f);
            text(g, juce::String(bi + 1), x0 + 16.f, by + 22.5f, numFont(10.5f, "Bold"), sel ? rgb(0x14110b) : col, centred);
            const juce::Rectangle<float> type{x0 + 32.f, by + 8.f, bw - 68.f, 20.f};
            g.setColour(white(hovering(kModType, bi) ? .09f : .055f));
            g.fillRoundedRectangle(type, 4.f);
            text(g, b.type == 3 ? juce::String("Hi Shelf") : kTypeNames[b.type], x0 + 39.f, by + 22.f, uiFont(10.5f), rgb(0xc9c8c4));
            icon(g, Icon::chevDown, x0 + bw - 45.f, by + 18.f, 2.6f, faint);
            zone(type, kModType, bi);
            icon(g, Icon::power, x0 + bw - 19.f, by + 18.5f, 4.2f, b.on() ? col.withAlpha(hovering(kModPower, bi) ? 1.f : .7f) : faint);
            zone({x0 + bw - 30.f, by + 8.f, 22.f, 20.f}, kModPower, bi);

            const juce::String names[3] = {"FREQ", "GAIN", b.isCut() ? "SLOPE" : "Q"};
            const juce::String values[3] = {b.freq >= 1000.f ? juce::String(b.freq / 1000.f, 3) : juce::String(b.freq, 1),
                                            b.hasGain() ? signedDb(b.gain) : juce::String::fromUTF8("\xe2\x80\x94"),
                                            b.isCut() ? juce::String(b.slopeDb()) : juce::String(b.q, 2)};
            const juce::String units[3] = {freqUnit(b.freq), b.hasGain() ? "dB" : "", b.isCut() ? "dB/oct" : ""};
            const Zone zones[3] = {kModFreq, kModGain, kModQ};
            for (int k = 0; k < 3; ++k) {
                const juce::Rectangle<float> cell{x0 + 6.f, by + 33.f + static_cast<float>(k) * 26.f, bw - 12.f, 23.f};
                const auto hot = hovering(zones[k], k == 2 && b.isCut() ? -1 - bi : bi) && !(k == 1 && !b.hasGain());
                g.setColour(hot ? rgb(0x17181b) : inset);
                g.fillRoundedRectangle(cell, 4.f);
                label(g, names[k], x0 + 13.f, cell.getY() + 15.5f, row_label, juce::Justification::left, 7.5f);
                const auto has_unit = units[k].isNotEmpty();
                text(g, values[k], x0 + bw - (has_unit ? 44.f : 14.f), cell.getY() + 17.f, numFont(14.f), hot ? tint(col, .7f) : live, juce::Justification::right);
                if (has_unit) text(g, units[k], x0 + bw - 41.f, cell.getY() + 17.f, uiFont(8.f, "Semibold"), row_label);
                if (!(k == 1 && !b.hasGain())) zone(cell, zones[k], k == 2 && b.isCut() ? -1 - bi : bi);
            }
            const float fy = by + 114.f;
            // channel, phase, dynamics. A dynamic band is always minimum phase, so its DYN chip (which then
            // carries the range) takes the phase chip's place.
            const auto fixed = Model::isDynamic(b);
            const juce::Rectangle<float> chan{x0 + 6.f, fy, 48.f, 18.f}, phase{x0 + 58.f, fy, 28.f, 18.f};
            const auto dyn = juce::Rectangle<float>{x0 + 58.f, fy, bw - 64.f, 18.f}.withTrimmedLeft(fixed ? 0.f : 32.f);
            g.setColour(b.channel == 0 ? white(hovering(kModChannel, bi) ? .09f : .055f) : col.withAlpha(.16f));
            g.fillRoundedRectangle(chan, 4.f);
            label(g, kChannelNames[b.channel].toUpperCase(), chan.getCentreX(), fy + 12.5f, b.channel == 0 ? dim : col, centred);
            zone(chan, kModChannel, bi);
            if (!fixed) { // quiet while it follows the mode, in the band's colour once it is set for this band
                const auto does = model_.phaseOf(b);
                const auto set = b.phase != zlp::kPhaseFollow;
                g.setColour(set ? col.withAlpha(.16f) : white(hovering(kModPhase, bi) ? .09f : .055f));
                g.fillRoundedRectangle(phase, 4.f);
                label(g, does == Model::kLinearPhase ? "LIN" : does == Model::kNaturalPhase ? "NAT" : "MIN", phase.getCentreX(), fy + 12.5f, set ? col : dim, centred);
                zone(phase, kModPhase, bi);
            }
            g.setColour(b.dynamic ? col.withAlpha(.16f) : white(hovering(kModDyn, bi) ? .09f : .055f));
            g.fillRoundedRectangle(dyn, 4.f);
            label(g, "DYN", dyn.getX() + 8.f, fy + 12.5f, b.dynamic ? col : dim);
            if (b.dynamic) text(g, signedDb(b.range(), 1), dyn.getX() + 32.f, fy + 12.5f, numFont(9.5f, "Bold"), col);
            icon(g, b.dynamic ? Icon::chevDown : Icon::chevRight, x0 + bw - 16.f, fy + 9.f, 2.4f, b.dynamic ? col : dim);
            zone(dyn, kModDyn, bi);
            if (b.dynamic) zone(dyn.withTrimmedRight(24.f), kModRange, bi);
            if (b.dynamic && visual()) {
                // Visual: threshold against the live level, then attack and release drawn as one envelope
                const auto y0 = fy + 33.f;
                label(g, "THRESH", x0 + 12.f, y0, dim, juce::Justification::left, 8.f);
                text(g, signedDb(thresholdAbs(b), 1) + " dB", x0 + bw - 12.f, y0, numFont(10.f, "Semibold"), hovering(kThreshBar, bi) ? tint(col, .6f) : ink, juce::Justification::right);
                const juce::Rectangle<float> track{x0 + 12.f, y0 + 6.f, bw - 24.f, 6.f};
                threshBar(g, track, b);
                zone({x0 + 6.f, y0 - 11.f, bw - 12.f, 26.f}, kThreshBar, bi);
                const auto y2 = y0 + 30.f, half = (bw - 24.f) * .5f;
                label(g, "ATT", x0 + 12.f, y2, dim, juce::Justification::left, 8.f);
                text(g, juce::String(b.attack, b.attack < 10.f ? 1 : 0), x0 + 34.f, y2, numFont(10.f, "Semibold"), hovering(kModAttack, bi) ? tint(col, .6f) : ink);
                text(g, juce::String(b.release, 0), x0 + bw - 12.f, y2, numFont(10.f, "Semibold"), hovering(kModRelease, bi) ? tint(col, .6f) : ink, juce::Justification::right);
                label(g, "REL", x0 + bw - 14.f - textWidth(numFont(10.f, "Semibold"), juce::String(b.release, 0)), y2, dim, juce::Justification::right, 8.f);
                envGlyph(g, {x0 + 12.f, y2 + 5.f, half, 10.f}, b, true);
                envGlyph(g, {x0 + 12.f + half, y2 + 5.f, half, 10.f}, b, false);
                zone({x0 + 6.f, y2 - 11.f, bw * .5f - 6.f, 28.f}, kModAttack, bi);
                zone({x0 + bw * .5f, y2 - 11.f, bw * .5f - 6.f, 28.f}, kModRelease, bi);
            } else if (b.dynamic) {
                const juce::String dn[4] = {"RANGE", "THRESH", "ATT", "REL"};
                const juce::String dv[4] = {signedDb(b.range(), 1) + " dB", signedDb(b.threshold, 1) + " dB", juce::String(b.attack, b.attack < 10.f ? 1 : 0) + " ms",
                                            juce::String(b.release, 0) + " ms"};
                const Zone dz[4] = {kModRange, kModThresh, kModAttack, kModRelease};
                for (int k = 0; k < 4; ++k) {
                    const auto y = fy + 33.f + static_cast<float>(k) * 15.f;
                    label(g, dn[k], x0 + 12.f, y, dim, juce::Justification::left, 8.f);
                    text(g, dv[k], x0 + bw - 12.f, y, numFont(10.f, "Semibold"), hovering(dz[k], bi) ? tint(col, .6f) : ink, juce::Justification::right);
                    zone({x0 + 6.f, y - 11.f, bw - 12.f, 15.f}, dz[k], bi);
                }
            } else {
                const auto note = p_.ont_extra_.getProperty("note" + juce::String(bi), "").toString();
                text(g, note.isEmpty() ? juce::String("note") : note, x0 + 10.f, fy + 34.f, uiFont(9.5f, "Regular"), note.isEmpty() ? faint : dim);
                zone({x0 + 6.f, fy + 22.f, bw - 12.f, 18.f}, kModNote, bi);
            }
        }
    }

    // ================================================================================== input
    Editor::Zone Editor::kindOf(const Zone z) {
        switch (z) {
        case kModFreq: return kDockFreq;
        case kModGain: return kDockGain;
        case kModQ: return kDockQ;
        case kModRange: return kDockDyn;
        case kTrayAtt: return kModAttack;
        case kTrayRel: return kModRelease;
        default: return z;
        }
    }

    const char* Editor::idOf(const Zone kind) {
        switch (kind) {
        case kDockFreq: return zlp::PFreq::kID;
        case kDockGain: return zlp::PGain::kID;
        case kDockQ: return zlp::PQ::kID;
        case kDockDyn: case kRangeHandle: return zlp::PTargetGain::kID;
        case kModThresh: case kThreshBar: return zlp::PThreshold::kID;
        case kModAttack: return zlp::PAttack::kID;
        case kModRelease: return zlp::PRelease::kID;
        default: return nullptr;
        }
    }

    float Editor::valueOf(const Zone kind, const Band& b) {
        switch (kind) {
        case kDockFreq: return b.freq;
        case kDockGain: return b.gain;
        case kDockQ: return b.q;
        case kDockDyn: return b.range();
        case kModThresh: return b.threshold;
        case kModAttack: return b.attack;
        case kModRelease: return b.release;
        default: return 0.f;
        }
    }

    void Editor::beginValue(const Zone kind, const size_t band, const juce::Point<float> pos) {
        const auto* b = model_.find(band);
        const auto* id = idOf(kind);
        if (b == nullptr || id == nullptr || (kind == kDockGain && !b->hasGain())) return;
        if (!isSelected(band)) selectOnly(band);
        else model_.selected = band;
        drag_zone_ = kind;
        drag_band_ = band;
        drag_from_ = pos;
        drag_a_ = valueOf(kind, *b);
        drag_start_.clear();
        if (kind == kDockFreq || kind == kDockQ) { // frequency and Q: every selected band by the same ratio
            captureStarts(band);
            for (const auto& s : drag_start_) model_.begin(id, s.idx);
        } else if (kind == kDockGain || kind == kDockDyn) { // gain and range can be traded against each other (Alt), so both are held
            captureStarts(band);
            for (const auto& s : drag_start_) { model_.begin(zlp::PGain::kID, s.idx); model_.begin(zlp::PTargetGain::kID, s.idx); }
        } else {
            model_.begin(id, band);
        }
    }

    // Stepped mode (Instrument): hardware-style positions, so a setting can be written down and rebuilt exactly
    void Editor::applyValue(const Zone kind, const size_t band, float value) {
        const auto snap = skin_ == 1 && stepped();
        switch (kind) {
        case kDockFreq: if (snap) value = 1000.f * std::exp2(std::round(std::log2(value / 1000.f) * 12.f) / 12.f); break;
        case kDockGain: value = std::round(value * (snap ? 2.f : 100.f)) / (snap ? 2.f : 100.f); break;
        case kDockQ: if (snap) value = std::exp2(std::round(std::log2(value) * 4.f) / 4.f); break;
        case kDockDyn: value = std::round(value * (snap ? 2.f : 10.f)) / (snap ? 2.f : 10.f); break;
        case kModThresh: value = std::round(value * (snap ? 1.f : 10.f)) / (snap ? 1.f : 10.f); break;
        default: break;
        }
        if (kind == kDockDyn) model_.setRange(band, value);
        else model_.set(idOf(kind), band, value);
    }

    void Editor::showChannelMenu(const size_t band) {
        juce::PopupMenu menu;
        const auto current = static_cast<int>(std::round(model_.raw(zlp::PLRMode::kID, band)));
        for (const auto c : {0, 3, 4, 1, 2}) menu.addItem(c + 1, kChannelNames[c], true, c == current);
        menu.setLookAndFeel(&look_);
        menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(this).withMousePosition(), [safe = juce::Component::SafePointer(this), band](const int r) {
            if (safe != nullptr && r > 0) safe->touched();
            if (safe != nullptr && r > 0) safe->model_.setOnce(zlp::PLRMode::kID, band, static_cast<float>(r - 1));
        });
    }

    void Editor::setPhase(const size_t band, const int phase) {
        for (const auto i : targets(band)) {
            if (const auto* b = model_.find(i); b != nullptr && !Model::isDynamic(*b)) model_.setOnce(zlp::PBandPhase::kID, i, static_cast<float>(phase));
        }
    }

    juce::String Editor::latencyText() const {
        const auto ms = 1000.0 * p_.getLatencySamples() / model_.sample_rate;
        return ms < .05 ? juce::String("0 ms") : juce::String(ms, 1) + " ms";
    }

    juce::String Editor::preRingText() const { return model_.anyLinear() ? latencyText() : juce::String("none"); }

    void Editor::cyclePhase(const size_t band) {
        const auto* b = model_.find(band);
        if (b == nullptr) return;
        auto follows = *b;
        follows.phase = zlp::kPhaseFollow;
        const auto own = model_.phaseOf(follows) == Model::kMinimumPhase ? zlp::kPhaseMinimum : zlp::kPhaseLinear; // what the mode gives
        const auto other = own == zlp::kPhaseMinimum ? zlp::kPhaseLinear : zlp::kPhaseMinimum;
        setPhase(band, b->phase == zlp::kPhaseFollow ? other : b->phase == other ? own : zlp::kPhaseFollow);
    }

    void Editor::showTypeMenu(const size_t band) {
        juce::PopupMenu menu;
        const auto current = static_cast<int>(std::round(model_.raw(zlp::PFilterType::kID, band)));
        for (const auto t : kTypeMenuOrder) { // each shape is drawn next to its name
            juce::Path p;
            const float w = 20.f, m = 7.f; // box 20 x 14, zero line at m
            switch (t) {
            case 0: p.startNewSubPath(0.f, m + 3.f); p.cubicTo(7.f, m + 3.f, 7.f, 1.f, 10.f, 1.f); p.cubicTo(13.f, 1.f, 13.f, m + 3.f, w, m + 3.f); break; // bell
            case 1: p.startNewSubPath(0.f, 2.f); p.lineTo(5.f, 2.f); p.cubicTo(10.f, 2.f, 9.f, 11.f, 14.f, 11.f); p.lineTo(w, 11.f); break; // low shelf
            case 3: p.startNewSubPath(0.f, 11.f); p.lineTo(6.f, 11.f); p.cubicTo(11.f, 11.f, 10.f, 2.f, 15.f, 2.f); p.lineTo(w, 2.f); break; // high shelf
            case 4: p.startNewSubPath(1.f, 13.f); p.cubicTo(3.f, 4.f, 6.f, 3.f, 10.f, 3.f); p.lineTo(w, 3.f); break; // low cut
            case 2: p.startNewSubPath(0.f, 3.f); p.lineTo(10.f, 3.f); p.cubicTo(14.f, 3.f, 17.f, 4.f, 19.f, 13.f); break; // high cut
            case 5: p.startNewSubPath(0.f, 3.f); p.lineTo(6.f, 3.f); p.lineTo(10.f, 13.f); p.lineTo(14.f, 3.f); p.lineTo(w, 3.f); break; // notch
            case 6: p.startNewSubPath(1.f, 13.f); p.cubicTo(5.f, 3.f, 8.f, 2.f, 10.f, 2.f); p.cubicTo(12.f, 2.f, 15.f, 3.f, 19.f, 13.f); break; // band pass
            case 7: p.startNewSubPath(0.f, 11.f); p.cubicTo(8.f, 11.f, 12.f, 3.f, w, 3.f); break; // tilt shelf
            case 8: p.startNewSubPath(0.f, 12.f); p.lineTo(w, 2.f); break; // flat tilt
            default: p.startNewSubPath(0.f, m); p.lineTo(6.f, m); p.cubicTo(9.f, 0.f, 11.f, 14.f, 14.f, m); p.lineTo(w, m); break; // all pass
            }
            auto shape = std::make_unique<juce::DrawablePath>();
            shape->setPath(p);
            shape->setFill(juce::Colours::transparentBlack);
            shape->setStrokeFill(t == current ? bandColour(band) : rgb(0xc9cacf));
            shape->setStrokeType(juce::PathStrokeType(1.5f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
            menu.addItem(t + 1, kTypeNames[t], true, t == current, std::move(shape));
        }
        menu.setLookAndFeel(&look_);
        menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(this).withMousePosition(), [safe = juce::Component::SafePointer(this), band](const int r) {
            if (safe != nullptr && r > 0) safe->touched();
            if (safe != nullptr && r > 0) safe->model_.setOnce(zlp::PFilterType::kID, band, static_cast<float>(r - 1));
        });
    }

    void Editor::showSlopeMenu(const size_t band) {
        juce::PopupMenu menu;
        const auto current = static_cast<int>(std::round(model_.raw(zlp::POrder::kID, band)));
        for (int i = 0; i < 7; ++i) menu.addItem(i + 1, zlp::POrder::kChoices[i], true, i == current);
        menu.setLookAndFeel(&look_);
        menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(this).withMousePosition(), [safe = juce::Component::SafePointer(this), band](const int r) {
            if (safe != nullptr && r > 0) safe->touched();
            if (safe != nullptr && r > 0) safe->model_.setOnce(zlp::POrder::kID, band, static_cast<float>(r - 1));
        });
    }
}
