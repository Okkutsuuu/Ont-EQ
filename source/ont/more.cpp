// Ont-EQ editor: controls for what the engine could already do but the interface did not show.
// The fine dynamics rows (detector filter, knee, RMS, smoothing, look-ahead, spectral density),
// the output's channel-listen switch and pan, matching to a reference, grabbing a peak off the
// spectrum, and the piano scale.
// Part of a derivative of ZLEqualizer (AGPLv3).

#include "editor.hpp"

namespace ont {
    namespace {
        const juce::Colour kAmber = rgb(0xFFC400);
        const juce::StringArray kSideTypes{"Band Pass", "Low Pass", "High Pass", "All"};
    }

    // ================================================================================ plain parameters
    juce::RangedAudioParameter* Editor::parParam(const int index) const {
        static const char* const ids[kParCount] = {zlp::PKneeW::kID, zlp::PDynamicRMSLength::kID, zlp::PDynamicRMSMix::kID, zlp::PDynamicSmooth::kID, zlp::PSideFreq::kID,
                                                   zlp::PSideQ::kID, zlp::PSpectralDensity::kID, zlp::PLookahead::kID, zlp::POutputPan::kID};
        const auto p = index / 32, band = index % 32;
        if (index < 0 || p >= kParCount) return nullptr;
        return band == kGlobalBand ? model_.globalParam(ids[p]) : model_.param(ids[p], static_cast<size_t>(band));
    }

    juce::String Editor::parText(const int index) const {
        const auto* q = parParam(index);
        if (q == nullptr) return {};
        const auto v = q->convertFrom0to1(q->getValue());
        switch (index / 32) {
        case kParSideFreq: return freqNumber(v) + " " + freqUnit(v);
        case kParSideQ: return juce::String(v, 2);
        case kParPan: { // left / right, or towards the mid / the side when the pan works on those
            const auto ms = model_.global(zlp::POutputPanMode::kID) > .5f;
            return std::abs(v) < .5f ? juce::String("C") : juce::String(v < 0.f ? (ms ? "M " : "L ") : (ms ? "S " : "R ")) + juce::String(juce::roundToInt(std::abs(v)));
        }
        case kParRmsMix: case kParSmooth: case kParDensity: return juce::String(juce::roundToInt(v)) + " %";
        case kParKnee: return juce::String(v, 1) + " dB";
        default: return juce::String(v, 1) + " ms";
        }
    }

    // a named number in a tray row: the same drag, wheel, Cmd-click and typing as every other number
    float Editor::parValue(juce::Graphics& g, const float x, const float baseline, const juce::String& name, const int index, const bool dim) {
        const auto hot = hovering(kPar, index);
        const auto nf = numFont(11.f, "Bold");
        const auto lw = textWidth(uiFont(7.5f, "Semibold").withExtraKerningFactor(.09f), name);
        const auto value = parText(index);
        label(g, name, x, baseline - 1.f, rgb(0x6b6e76), juce::Justification::left, 7.5f);
        text(g, value, x + lw + 6.f, baseline, nf, rgb(hot ? 0xffffff : dim ? 0x6b6e76 : 0xc3c5ca));
        const auto w = lw + 6.f + textWidth(nf, value);
        zone({x - 4.f, baseline - 15.f, w + 8.f, 22.f}, kPar, index);
        return w;
    }

    // ================================================================================ fine dynamics
    // two more rows on the dynamics tray: what the band listens to, and how it reacts
    void Editor::paintFine(juce::Graphics& g, const Band& b, const float cx, const float y0, const float step) {
        const float w = 724.f, h = 32.f, x = cx - w * .5f;
        const auto col = bandColour(b.idx);
        const auto bi = static_cast<int>(b.idx);
        const auto f = uiFont(8.5f, "Semibold").withExtraKerningFactor(.07f);
        const auto follow = model_.raw(zlp::PSideLink::kID, b.idx) > .5f;
        for (int row = 0; row < 2; ++row) {
            const auto y = y0 + step * static_cast<float>(row);
            tray_rect_ = tray_rect_.isEmpty() ? juce::Rectangle<float>(x - 2.f, y - 2.f, w + 4.f, h + 6.f) : tray_rect_.getUnion({x - 2.f, y - 2.f, w + 4.f, h + 6.f});
            g.setColour(juce::Colours::black.withAlpha(.35f));
            g.fillRoundedRectangle(x, y + 3.f, w, h, 16.f);
            g.setGradientFill(juce::ColourGradient(rgb(0x272a31), 0.f, y, rgb(0x191a1e), 0.f, y + h, false));
            g.fillRoundedRectangle(x, y, w, h, 16.f);
            g.setGradientFill(juce::ColourGradient(col.withAlpha(.3f), 0.f, y, juce::Colours::black.withAlpha(.4f), 0.f, y + h, false));
            g.drawRoundedRectangle(x + .5f, y + .5f, w - 1.f, h - 1.f, 16.f, 1.f);
            zone({x, y, w, h}, kNone);
            float tx = x + 12.f;
            const auto base = y + h * .5f + 4.f;
            if (row == 0) {
                const juce::String names[3] = {"FOLLOW BAND", "SWAP", "LISTEN"};
                const bool on[3] = {follow, model_.raw(zlp::PSideSwap::kID, b.idx) > .5f, solo_side_ && solo_band_ == b.idx};
                for (int i = 0; i < 3; ++i) {
                    const auto bw = std::ceil(textWidth(f, names[i])) + 30.f;
                    ledButton(g, {tx, y + 6.f, bw, 20.f}, names[i], on[i], kBandOpt, bi * 8 + 3 + i);
                    tx += bw + 6.f;
                }
                tx += 10.f;
                // the detector's own filter: only its own when it does not follow the band
                label(g, "DETECTOR", tx, base - 1.f, rgb(0x6b6e76), juce::Justification::left, 7.5f);
                tx += 52.f;
                const auto type = juce::jlimit(0, 3, static_cast<int>(std::round(model_.raw(zlp::PSideFilterType::kID, b.idx))));
                const auto tf = uiFont(10.5f);
                text(g, kSideTypes[type], tx, base, tf, rgb(hovering(kSideType, bi) ? 0xffffff : follow ? 0x6b6e76 : 0xc3c5ca));
                icon(g, Icon::chevDown, tx + textWidth(tf, kSideTypes[type]) + 8.f, base - 4.f, 2.4f, rgb(0x5f6168));
                zone({tx - 4.f, y + 5.f, textWidth(tf, kSideTypes[type]) + 20.f, 22.f}, kSideType, bi);
                tx += textWidth(tf, kSideTypes[type]) + 28.f;
                tx += parValue(g, tx, base, "FREQ", parIndex(kParSideFreq, b.idx), follow) + 18.f;
                tx += parValue(g, tx, base, "Q", parIndex(kParSideQ, b.idx), follow) + 18.f;
                parValue(g, x + w - 132.f, base, "LOOK-AHEAD", parIndex(kParLookahead, kGlobalBand), false);
            } else {
                tx += 4.f;
                tx += parValue(g, tx, base, "KNEE", parIndex(kParKnee, b.idx), false) + 26.f;
                tx += parValue(g, tx, base, "RMS", parIndex(kParRmsLen, b.idx), false) + 26.f;
                tx += parValue(g, tx, base, "RMS MIX", parIndex(kParRmsMix, b.idx), false) + 26.f;
                tx += parValue(g, tx, base, "SMOOTH", parIndex(kParSmooth, b.idx), false) + 26.f;
                if (model_.raw(zlp::PSpectralON::kID, b.idx) > .5f) parValue(g, tx, base, "SPECTRAL DENSITY", parIndex(kParDensity, b.idx), false);
            }
        }
    }

    void Editor::setSoloSide(const size_t band) {
        const auto on = model_.find(band) != nullptr;
        solo_band_ = on ? band : zlp::kBandNum;
        solo_side_ = on;
        p_.getController().setSoloWholeIdx(on ? zlp::kBandNum + band : 2 * zlp::kBandNum);
    }

    void Editor::showSideTypeMenu(const size_t band) {
        juce::PopupMenu menu;
        const auto now = static_cast<int>(std::round(model_.raw(zlp::PSideFilterType::kID, band)));
        menu.addSectionHeader("What the band listens through");
        for (int i = 0; i < kSideTypes.size(); ++i) menu.addItem(i + 1, kSideTypes[i], true, i == now);
        menu.setLookAndFeel(&look_);
        menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(this).withMousePosition(), [safe = juce::Component::SafePointer(this), band](const int r) {
            if (safe == nullptr || r <= 0) return;
            safe->touched("Detector filter");
            safe->model_.setOnce(zlp::PSideLink::kID, band, 0.f); // choosing its own filter means it no longer follows the band
            safe->model_.setOnce(zlp::PSideFilterType::kID, band, static_cast<float>(r - 1));
            safe->invalidateAll();
        });
    }

    // ================================================================================ output
    // above OUT: which channel you hear (amber when it is not the whole signal) and the pan
    void Editor::paintOutput(juce::Graphics& g, const float cx, const float top) {
        const auto centred = juce::Justification::horizontallyCentred;
        const auto listen = juce::jlimit(0, 4, static_cast<int>(std::round(model_.global(zlp::POutputStereo::kID))));
        const juce::Rectangle<float> chip{cx - 15.f, top, 30.f, 15.f};
        g.setColour(listen != 0 ? kAmber.withAlpha(hovering(kListen) ? .32f : .22f) : white(hovering(kListen) ? .1f : .05f));
        g.fillRoundedRectangle(chip, 4.f);
        label(g, kChannelShort[listen], cx, chip.getCentreY() + 3.f, listen != 0 ? rgb(0xffd666) : rgb(0x8f9198), centred, 7.5f);
        zone(chip.expanded(3.f, 2.f), kListen);
        const auto index = parIndex(kParPan, kGlobalBand);
        const auto centre = parText(index) == "C";
        text(g, parText(index), cx, top + 34.f, numFont(9.5f, "Bold"), rgb(hovering(kPar, index) ? 0xffffff : centre ? 0x8f9198 : 0xd7d8dc), centred);
        zone({cx - 19.f, top + 21.f, 38.f, 16.f}, kPar, index);
        const auto ms = model_.global(zlp::POutputPanMode::kID) > .5f;
        label(g, ms ? "M/S" : "PAN", cx, top + 45.f, rgb(hovering(kPanMode) ? 0xc3c5ca : 0x5d6068), centred, 7.5f);
        zone({cx - 19.f, top + 37.f, 38.f, 11.f}, kPanMode);
    }

    void Editor::showListenMenu() {
        juce::PopupMenu menu;
        const auto now = static_cast<int>(std::round(model_.global(zlp::POutputStereo::kID)));
        menu.addSectionHeader("Listen to");
        for (const auto c : {0, 3, 4, 1, 2}) menu.addItem(c + 1, c == 0 ? juce::String("Everything") : "Only the " + kChannelNames[c].toLowerCase() + " channel", true, c == now);
        menu.setLookAndFeel(&look_);
        menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(this).withMousePosition(), [safe = juce::Component::SafePointer(this)](const int r) {
            if (safe == nullptr || r <= 0) return;
            safe->touched("Listening channel");
            safe->model_.setGlobal(zlp::POutputStereo::kID, static_cast<float>(r - 1));
            safe->invalidateAll();
        });
    }

    // ================================================================================ matching
    void Editor::setReference(const juce::uint32 id, const juce::String& name) {
        ref_watch_ = id != 0 ? shared::watch(id) : nullptr;
        if (ref_watch_ == nullptr) return;
        target_name_ = name;
        has_target_ = false; // until that track has been heard
        p_.ont_extra_.removeProperty("target_grid", nullptr);
    }

    // a reference to match: a track on disk, or another Ont-EQ in the session; then bands that close the difference
    void Editor::showMatchMenu() {
        juce::PopupMenu menu;
        const auto others = shared::others(p_.shared_id_);
        menu.addSectionHeader("Match this track to");
        menu.addItem(1, "A reference track on disk...");
        for (size_t i = 0; i < others.size(); ++i) menu.addItem(100 + static_cast<int>(i), others[i].name, true, ref_watch_ != nullptr && ref_watch_->id() == others[i].id);
        menu.addItem(2, "No reference" + (has_target_ ? " (now: " + target_name_ + ")" : juce::String()), has_target_ || ref_watch_ != nullptr);
        menu.addSeparator();
        for (const auto n : {4, 6, 8}) menu.addItem(10 + n, "Close the difference with " + juce::String(n) + " bands", has_gap_ && !matching_);
        menu.setLookAndFeel(&look_);
        menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(this).withMousePosition(), [safe = juce::Component::SafePointer(this), others](const int r) {
            if (safe == nullptr || r <= 0) return;
            auto& e = *safe;
            if (r == 1) e.chooseTarget();
            if (r >= 100 && static_cast<size_t>(r - 100) < others.size()) e.setReference(others[static_cast<size_t>(r - 100)].id, others[static_cast<size_t>(r - 100)].name);
            if (r > 10 && r < 100) e.matchTarget(r - 10);
            if (r == 2) {
                e.ref_watch_.reset();
                e.has_target_ = e.has_gap_ = false;
                e.p_.ont_extra_.removeProperty("target_grid", nullptr);
            }
            e.invalidateAll();
        });
    }

    // ================================================================================ spectrum grab
    float Editor::spectrumY(const Grid& db, const float x) const {
        const auto top = skin_ == 0 ? 40.f : 30.f;
        const auto i = static_cast<size_t>(Analyzer::pointAt(xf(x)));
        return screen_.getY() + top + (screen_.getHeight() - top) * juce::jlimit(0.f, 1.2f, -db[i] / 84.f);
    }

    // on the graph, where the analyser is shown, and not far above the spectrum (its recent peaks, so the
    // answer does not change every time the music breathes)
    bool Editor::overSpectrum(const juce::Point<float> pos) const {
        if (!screen_.contains(pos) || (skin_ == 0 && analyzer_mode_ == 2) || (skin_ == 1 && !visual())) return false;
        return pos.y > spectrumY(grab_ != kGrabOff ? grab_db_ : grab_env_, pos.x) - 44.f;
    }

    // Rest the pointer on the graph for a second: the spectrum freezes and its peaks can be grabbed. What counts
    // is that the pointer holds still, not that it stays under a line that moves with the music (that was the
    // bug: resting on a peak kept restarting the wait). Press and hold: it stays frozen until the background is clicked.
    void Editor::grabTick(const double dt) {
        if (!grabOn() || blind_) {
            grab_ = kGrabOff;
            return;
        }
        const auto& shown = skin_ == 0 && analyzer_mode_ == 0 ? pre_.db : post_.db;
        for (size_t i = 0; i < grab_env_.size(); ++i) grab_env_[i] = std::max(shown[i], grab_env_[i] - static_cast<float>(6.0 * dt)); // peaks held, falling 6 dB a second
        const auto freeze = [this, &shown](const int mode) {
            grab_db_ = shown;
            grab_peaks_.clear();
            // the peaks that stand out: 4 dB or more above the octave around them, the five tallest
            std::vector<std::pair<float, int>> found;
            for (int i = 3; i < Analyzer::kPoints - 3; ++i) {
                const auto f = Analyzer::frequencyAt(i);
                const auto v = grab_db_[static_cast<size_t>(i)];
                if (f < 40.f || f > 16000.f || v < -90.f || v < grab_db_[static_cast<size_t>(i - 1)] || v < grab_db_[static_cast<size_t>(i + 1)]) continue;
                float around = 0.f;
                for (int k = i - 12; k <= i + 12; ++k) around += grab_db_[static_cast<size_t>(juce::jlimit(0, Analyzer::kPoints - 1, k))];
                if (v - around / 25.f >= 4.f) found.emplace_back(v - around / 25.f, i);
            }
            std::ranges::sort(found, std::greater{});
            for (const auto& [height, at] : found) {
                auto apart = true;
                for (const auto p : grab_peaks_) apart = apart && std::abs(p - at) > 6;
                if (apart && grab_peaks_.size() < 5) grab_peaks_.push_back(at);
            }
            grab_ = mode;
            grab_away_s_ = 0.0;
            invalidate(region_rect_[kRegScreen]);
        };
        if (mouse_down_ && (drag_zone_ == kLasso || drag_zone_ == kPull) && !press_moved_ && clock_ - press_clock_ > .8 && overSpectrum(drag_from_)) {
            drag_zone_ = kNone; // held on the spectrum: it stays frozen, and this press is not a click
            freeze(kGrabHeld);
            return;
        }
        if (grab_ == kGrabOff) {
            const auto still = hover_.zone == kGraph && !mouse_down_ && pointer_.getDistanceFrom(rest_at_) < 4.f && overSpectrum(pointer_);
            if (!still) {
                rest_at_ = pointer_;
                rest_s_ = 0.0;
                return;
            }
            rest_s_ += dt;
            if (rest_s_ >= 1.0) freeze(kGrabAuto);
        } else if (grab_ == kGrabAuto && !mouse_down_) { // the pointer left the spectrum: back to normal
            grab_away_s_ = overSpectrum(pointer_) && hover_.zone == kGraph ? 0.0 : grab_away_s_ + dt;
            if (grab_away_s_ > .5) {
                grab_ = kGrabOff;
                rest_s_ = 0.0;
                rest_at_ = pointer_;
                invalidate(region_rect_[kRegScreen]);
            }
        }
    }

    // A press while the spectrum is frozen. Near a marked peak (its dot or its label) it takes that peak; on
    // the line it takes the spectrum there; anywhere else it only lets the spectrum go. It never adds a band
    // by itself: the click belongs to the frozen spectrum.
    bool Editor::grabPress(const juce::Point<float> pos, const juce::ModifierKeys mods) {
        if (grab_ == kGrabOff) return false;
        int at = -1;
        float nearest = 34.f;
        for (const auto p : grab_peaks_) { // a generous radius around each peak, its label included
            const auto x = fx(Analyzer::frequencyAt(p)), y = spectrumY(grab_db_, x);
            const auto d = std::min(pos.getDistanceFrom({x, y}), pos.getDistanceFrom({x, y - 18.f}));
            if (d < nearest) { nearest = d; at = p; }
        }
        if (at < 0 && std::abs(pos.y - spectrumY(grab_db_, pos.x)) <= 18.f) at = Analyzer::pointAt(xf(pos.x));
        if (at < 0) {
            grab_ = kGrabOff;
            rest_s_ = 0.0;
            rest_at_ = pos;
            invalidate(region_rect_[kRegScreen]);
            return true;
        }
        // the bell is as wide as the peak: its -3 dB points
        const auto top = grab_db_[static_cast<size_t>(at)];
        const auto edge = [&](const int dir) {
            for (int k = at + dir; k > 0 && k < Analyzer::kPoints - 1 && std::abs(k - at) <= 12; k += dir) if (grab_db_[static_cast<size_t>(k)] <= top - 3.f) return k;
            return at + dir * 12;
        };
        const auto freq = Analyzer::frequencyAt(at);
        const auto band = model_.addBand(freq, 0.f, 0);
        if (band >= zlp::kBandNum) return true;
        model_.setOnce(zlp::PQ::kID, band, juce::jlimit(1.f, 10.f, freq / std::max(1.f, Analyzer::frequencyAt(edge(1)) - Analyzer::frequencyAt(edge(-1)))));
        model_.refresh();
        selectOnly(band);
        touched("Peak grabbed");
        press_mods_ = mods;
        press_moved_ = false;
        drag_zone_ = kNode;
        drag_band_ = band;
        drag_from_ = pos;
        press_was_selected_ = true;
        press_clock_ = clock_;
        grab_taken_ = true;
        return true;
    }

    void Editor::paintGrab(juce::Graphics& g) {
        if (grab_ == kGrabOff) return;
        g.setColour(rgb(0x090a0c, .5f)); // the bands step back while the spectrum is in hand
        g.fillRect(screen_);
        const auto held = grab_ == kGrabHeld;
        const auto line = spectrumLine(grab_db_, skin_ == 0 ? 40.f : 30.f);
        g.setColour(held ? rgb(0x8fbaff) : rgb(0xf2f2f4, .9f));
        g.strokePath(line, juce::PathStrokeType(1.4f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
        const auto f = numFont(9.5f, "Semibold");
        for (const auto p : grab_peaks_) {
            const auto freq = Analyzer::frequencyAt(p);
            const auto x = fx(freq), y = spectrumY(grab_db_, x);
            const auto s = piano() ? noteName(freq) : freqNumber(freq) + " " + freqUnit(freq);
            const auto w = textWidth(f, s) + 12.f;
            g.setColour(held ? rgb(0x8fbaff) : rgb(0xf2f2f4));
            g.fillEllipse(juce::Rectangle<float>(7.f, 7.f).withCentre({x, y}));
            g.fillRoundedRectangle(x - w * .5f, y - 26.f, w, 16.f, 8.f);
            text(g, s, x, y - 14.5f, f, rgb(0x141518), juce::Justification::horizontallyCentred);
        }
    }

    // ================================================================================ piano scale
    void Editor::paintPiano(juce::Graphics& g) {
        if (!piano()) return;
        const float h = 13.f, y = screen_.getBottom() - h;
        g.setColour(rgb(0x0c0d10));
        g.fillRect(screen_.getX(), y, screen_.getWidth(), h);
        const auto keyAt = [](const int midi, const float offset) { return 440.f * std::exp2((static_cast<float>(midi - 69) + offset) / 12.f); };
        const auto under = hover_.zone == kGraph || hover_.zone == kPiano ? juce::roundToInt(69.f + 12.f * std::log2(xf(pointer_.x) / 440.f)) : -1;
        for (int midi = 21; midi <= 108; ++midi) { // the 88 keys, A0 to C8
            const auto x0 = fx(keyAt(midi, -.5f)), x1 = fx(keyAt(midi, .5f));
            const auto black = ((1 << (midi % 12)) & 0b010101001010) != 0;
            g.setColour(midi == under ? rgb(0xf2f2f4) : black ? rgb(0x1a1b20) : rgb(0x3c3e45));
            g.fillRect(x0 + .5f, y + 1.f, std::max(1.f, x1 - x0 - 1.f), black ? h * .58f : h - 2.f);
        }
        if (under >= 21 && under <= 108 && screen_.contains(pointer_)) {
            text(g, noteName(keyAt(under, 0.f)), juce::jlimit(screen_.getX() + 14.f, screen_.getRight() - 14.f, fx(keyAt(under, 0.f))), y - 5.f, numFont(9.5f, "Semibold"), rgb(0xc3c5ca),
                 juce::Justification::horizontallyCentred);
        }
        for (const auto& b : model_.bands) { // a dot for every band: a click puts the band on the note
            const auto x = fx(b.freq);
            g.setColour(rgb(0x0c0d10));
            g.fillEllipse(juce::Rectangle<float>(8.f, 8.f).withCentre({x, y + h - 5.f}));
            g.setColour(bandColour(b.idx));
            g.fillEllipse(juce::Rectangle<float>(5.f, 5.f).withCentre({x, y + h - 5.f}));
            zone({x - 6.f, y - 1.f, 12.f, h + 1.f}, kPiano, static_cast<int>(b.idx));
        }
    }
}
