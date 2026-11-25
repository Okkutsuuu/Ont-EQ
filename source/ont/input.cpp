// Ont-EQ editor: the mouse and the keyboard. The gestures follow the conventions EQ users already
// know (checked against the published Pro-Q 4 manual, pages 8 to 10, 13 and 23):
//   click a dot = select, Cmd-click = add to or take from the selection, Shift-click = a range,
//   drag on the background = selection rectangle, click the background = deselect (or make a band
//   when nothing is selected), double-click or Cmd-click the background = make a band,
//   drag the overall curve = pull a new band off it, Alt while making a band = dynamic,
//   drag a dot = frequency and gain of every selected band (gains scale relative to each other),
//   Shift = fine, Alt = one axis only, Cmd-drag = Q, Alt-click = bypass, Cmd+Alt-click = next shape,
//   Alt+Shift-click = next slope, double-click a dot = type its values (Tab steps through them),
//   wheel = Q (slope on a cut), Cmd+wheel = gain, Alt+wheel = dynamic range, both = trade one for the other.
// A press that could be a click or a drag is decided by whether the pointer moved.
// Part of a derivative of ZLEqualizer (AGPLv3).

#include "editor.hpp"

namespace ont {
    namespace {
        constexpr float kMove = 3.f; // design px the pointer must travel before a press is a drag

        // everything that makes a band, in the order it is written back (the on / off state last)
        const char* const kBandIds[] = {
            zlp::PFilterType::kID, zlp::POrder::kID, zlp::PLRMode::kID, zlp::PFreq::kID, zlp::PGain::kID, zlp::PQ::kID, zlp::PDynamicON::kID, zlp::PTargetGain::kID,
            zlp::PThreshold::kID, zlp::PKneeW::kID, zlp::PAttack::kID, zlp::PRelease::kID, zlp::PDynamicLearn::kID, zlp::PDynamicBypass::kID, zlp::PDynamicRelative::kID,
            zlp::PSpectralON::kID, zlp::PSpectralDensity::kID, zlp::PBandPhase::kID, zlp::PSideSwap::kID, zlp::PSideLink::kID, zlp::PDynamicRMSLength::kID,
            zlp::PDynamicRMSMix::kID, zlp::PDynamicSmooth::kID, zlp::PSideFilterType::kID, zlp::PSideOrder::kID, zlp::PSideFreq::kID, zlp::PSideQ::kID, zlp::PFilterStatus::kID};
        const juce::String kClipHeader{"Ont-EQ bands 1"};

        bool hasGainType(const int type) { return type == 0 || type == 1 || type == 3 || type == 7 || type == 8; }

        // shelves sit at half their gain on the graph
        float nodeScale(const int type) { return type == 1 || type == 3 ? .5f : 1.f; }
    }

    // ================================================================================== selection
    void Editor::selectOnly(const size_t idx) {
        selection_.clear();
        if (idx < zlp::kBandNum) selection_.push_back(idx);
        model_.selected = idx;
    }

    void Editor::toggleSelect(const size_t idx) {
        if (isSelected(idx)) {
            std::erase(selection_, idx);
            if (model_.selected == idx) model_.selected = selection_.empty() ? zlp::kBandNum : selection_.back();
        } else {
            selection_.push_back(idx);
            model_.selected = idx;
        }
    }

    // every band between the two, in the order they stand on the graph
    void Editor::selectRange(const size_t from, const size_t to) {
        const auto* a = model_.find(from);
        const auto* b = model_.find(to);
        if (a == nullptr || b == nullptr) {
            selectOnly(to);
            return;
        }
        const auto lo = std::min(a->freq, b->freq), hi = std::max(a->freq, b->freq);
        selection_.clear();
        for (const auto& band : model_.bands) if (band.freq >= lo && band.freq <= hi) selection_.push_back(band.idx);
        model_.selected = to;
    }

    // other code moves model_.selected directly (a module click, a new band): the selection follows it
    void Editor::pruneSelection() {
        std::erase_if(selection_, [this](const size_t i) { return model_.find(i) == nullptr; });
        if (model_.find(model_.selected) == nullptr) {
            model_.selected = selection_.empty() ? zlp::kBandNum : selection_.back();
        } else if (!isSelected(model_.selected)) {
            selection_ = {model_.selected};
        }
    }

    std::vector<size_t> Editor::targets(const size_t band) const {
        if (!isSelected(band)) return {band};
        std::vector<size_t> out;
        for (const auto i : selection_) if (model_.find(i) != nullptr) out.push_back(i);
        return out;
    }

    void Editor::captureStarts(const size_t band) {
        drag_start_.clear();
        for (const auto i : targets(band)) if (const auto* b = model_.find(i)) drag_start_.push_back({b->idx, b->type, b->freq, b->gain, b->q, b->target, b->dynamic});
    }

    // ================================================================================== making bands
    Band Editor::bandAt(const juce::Point<float> pos, const bool from_curve) const {
        Band b;
        b.freq = xf(pos.x);
        const auto low = (pos.y - screen_.getY()) / screen_.getHeight() > .93f;
        // the far ends cut, the stretches next to them shelve, the very bottom notches, the rest is a bell
        b.type = b.freq < 32.f ? 4 : b.freq > 15000.f ? 2 : (low && !from_curve) ? 5 : b.freq < 70.f ? 1 : b.freq > 9000.f ? 3 : 0;
        b.order = Model::defaultOrder(b.type);
        b.q = Model::defaultQ(b.type);
        b.gain = b.hasGain() && !from_curve ? juce::jlimit(-30.f, 30.f, std::round(yg(pos.y) / nodeScale(b.type) * 10.f) / 10.f) : 0.f;
        return b;
    }

    size_t Editor::createBand(const juce::Point<float> pos, const juce::ModifierKeys mods, const bool from_curve) {
        const auto want = bandAt(pos, from_curve);
        const auto dynamic = mods.isAltDown() && want.hasGain(); // Alt: the band starts as a dynamic one, its gain becomes its range
        const auto band = model_.addBand(want.freq, dynamic ? 0.f : want.gain, want.type, want.order);
        if (band >= zlp::kBandNum) return band;
        if (dynamic || (want.hasGain() && static_cast<bool>(p_.ont_extra_.getProperty("ont_new_dynamic", false)))) {
            model_.begin(zlp::PTargetGain::kID, band);
            model_.setRange(band, dynamic && std::abs(want.gain) >= .5f ? want.gain : -3.f);
            model_.end(zlp::PTargetGain::kID, band);
            if (dynamic && mods.isShiftDown() && zlp::spectralShape(want.type)) model_.setOnce(zlp::PSpectralON::kID, band, 1.f); // Alt+Shift: spectral
        }
        if (skin_ == 1 && edit_channel_ != 0) model_.setOnce(zlp::PLRMode::kID, band, static_cast<float>(edit_channel_));
        model_.refresh();
        selectOnly(band);
        born_band_ = band;
        born_at_ = clock_;
        touched("Band added");
        return band;
    }

    // a click on the graph's background that did not turn into a drag
    void Editor::backgroundClick(const juce::Point<float> pos, const juce::ModifierKeys mods) {
        if (mods.isCommandDown() || (selection_.empty() && clickCreates())) createBand(pos, mods, false);
        else selectOnly(zlp::kBandNum);
    }

    void Editor::updatePreview() {
        const auto show = clickCreates() && hover_.zone == kGraph && !mouse_down_ && !blind_ && model_.bands.size() < zlp::kBandNum && screen_.contains(pointer_);
        if (!show) {
            if (preview_on_) invalidate(region_rect_[kRegScreen]);
            preview_on_ = false;
            return;
        }
        preview_db_.resize(ws_.size());
        model_.response(bandAt(pointer_, false), ws_, preview_db_);
        preview_on_ = true;
        invalidate(region_rect_[kRegScreen]);
    }

    // ================================================================================== band actions
    void Editor::cycleShape(const size_t band) {
        for (const auto i : targets(band)) {
            const auto now = static_cast<int>(std::round(model_.raw(zlp::PFilterType::kID, i)));
            int at = 0;
            for (int k = 0; k < 10; ++k) if (kTypeMenuOrder[k] == now) at = k;
            model_.setOnce(zlp::PFilterType::kID, i, static_cast<float>(kTypeMenuOrder[(at + 1) % 10]));
        }
        touched("Shape changed");
    }

    void Editor::cycleSlope(const size_t band, const int step) {
        for (const auto i : targets(band)) {
            const auto now = static_cast<int>(std::round(model_.raw(zlp::POrder::kID, i)));
            model_.setOnce(zlp::POrder::kID, i, static_cast<float>(step == 0 ? (now + 1) % 7 : juce::jlimit(0, 6, now + step)));
        }
        touched("Slope changed");
    }

    void Editor::deleteSelection() {
        const auto doomed = selection_;
        for (const auto i : doomed) if (model_.find(i) != nullptr) model_.removeBand(i);
        selection_.clear();
        model_.selected = zlp::kBandNum;
        touched(doomed.size() > 1 ? "Bands removed" : "");
    }

    juce::String Editor::bandsAsText(const std::vector<size_t>& bands) const {
        juce::String out = kClipHeader + "\n";
        for (const auto* id : kBandIds) out << id << ' ';
        out << "\n";
        for (const auto i : bands) {
            if (model_.find(i) == nullptr) continue;
            for (const auto* id : kBandIds) out << juce::String(model_.raw(id, i), 4) << ' ';
            out << "\n";
        }
        return out;
    }

    // writes each pasted band into a free slot; returns the bands it made
    std::vector<size_t> Editor::bandsFromText(const juce::String& text) {
        std::vector<size_t> made;
        const auto lines = juce::StringArray::fromLines(text.trim());
        if (lines.size() < 3 || lines[0].trim() != kClipHeader) return made;
        const auto ids = juce::StringArray::fromTokens(lines[1].trim(), " ", {});
        for (int line = 2; line < lines.size(); ++line) {
            const auto values = juce::StringArray::fromTokens(lines[line].trim(), " ", {});
            if (values.size() != ids.size()) continue;
            size_t slot = zlp::kBandNum;
            for (size_t i = 0; i < zlp::kBandNum && slot == zlp::kBandNum; ++i) if (model_.raw(zlp::PFilterStatus::kID, i) < .5f) slot = i;
            if (slot == zlp::kBandNum) break;
            for (const auto* id : kBandIds) { // in our own order, whatever order the text has them in
                const auto at = ids.indexOf(id);
                if (at >= 0) model_.setOnce(id, slot, values[at].getFloatValue());
            }
            made.push_back(slot);
        }
        return made;
    }

    void Editor::splitBand(const size_t band, const bool mid_side) {
        for (const auto i : targets(band)) {
            const auto made = bandsFromText(bandsAsText({i}));
            if (made.empty()) break;
            model_.setOnce(zlp::PLRMode::kID, i, mid_side ? 3.f : 1.f);
            model_.setOnce(zlp::PLRMode::kID, made.front(), mid_side ? 4.f : 2.f);
        }
        touched(mid_side ? "Split into Mid and Side" : "Split into Left and Right");
    }

    void Editor::nudge(const float octaves, const float db) {
        for (const auto i : selection_) {
            const auto* b = model_.find(i);
            if (b == nullptr) continue;
            if (std::abs(octaves) > 0.f) model_.setOnce(zlp::PFreq::kID, i, juce::jlimit(10.f, 30000.f, b->freq * std::exp2(octaves)));
            if (std::abs(db) > 0.f && b->hasGain()) model_.setOnce(zlp::PGain::kID, i, juce::jlimit(-30.f, 30.f, std::round((b->gain + db) * 100.f) / 100.f));
        }
        touched();
    }

    void Editor::showDisplayMenu(const juce::Point<float> pos) {
        juce::PopupMenu menu;
        const auto clip = juce::SystemClipboard::getTextFromClipboard();
        menu.addItem(1, "Add a band here");
        menu.addItem(2, "Add a dynamic band here");
        menu.addSeparator();
        menu.addItem(3, "Paste bands", clip.startsWith(kClipHeader));
        menu.addItem(4, "Copy all bands", !model_.bands.empty());
        menu.addItem(5, "Select all bands", !model_.bands.empty());
        menu.addSeparator();
        menu.addItem(6, "A click on the empty graph adds a band", true, clickCreates());
        menu.setLookAndFeel(&look_);
        menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(this).withMousePosition(), [safe = juce::Component::SafePointer(this), pos](const int r) {
            if (safe == nullptr || r <= 0) return;
            auto& e = *safe;
            if (r == 1) e.createBand(pos, {}, false);
            if (r == 2) e.createBand(pos, juce::ModifierKeys(juce::ModifierKeys::altModifier), false);
            if (r == 3) {
                e.touched("Bands pasted");
                e.selection_ = e.bandsFromText(juce::SystemClipboard::getTextFromClipboard());
                e.model_.selected = e.selection_.empty() ? zlp::kBandNum : e.selection_.back();
            }
            if (r == 4) {
                std::vector<size_t> all;
                for (const auto& b : e.model_.bands) all.push_back(b.idx);
                juce::SystemClipboard::copyTextToClipboard(e.bandsAsText(all));
            }
            if (r == 5) {
                e.selection_.clear();
                for (const auto& b : e.model_.bands) e.selection_.push_back(b.idx);
                if (!e.isSelected(e.model_.selected) && !e.selection_.empty()) e.model_.selected = e.selection_.front();
            }
            if (r == 6) e.p_.ont_extra_.setProperty("click_creates", !e.clickCreates(), nullptr);
            e.model_.refresh();
            e.invalidateAll();
        });
    }

    // ================================================================================== keyboard
    bool Editor::keyPressed(const juce::KeyPress& key) {
        if (edit_ != nullptr) return false; // the text field has the keys
        const auto mods = key.getModifiers();
        const auto code = key.getKeyCode();
        const auto done = [this] { model_.refresh(); pruneSelection(); invalidateAll(); return true; };
        if (key.isKeyCode(juce::KeyPress::deleteKey) || key.isKeyCode(juce::KeyPress::backspaceKey)) {
            if (selection_.empty()) return false;
            deleteSelection();
            return done();
        }
        if (mods.isCommandDown() && (code == 'z' || code == 'Z')) {
            historyJump(history_at_ + (mods.isShiftDown() ? 1 : -1));
            return done();
        }
        if (mods.isCommandDown() && (code == 'a' || code == 'A')) {
            selection_.clear();
            for (const auto& b : model_.bands) selection_.push_back(b.idx);
            if (!isSelected(model_.selected) && !selection_.empty()) model_.selected = selection_.front();
            return done();
        }
        if (mods.isCommandDown() && (code == 'c' || code == 'C')) {
            if (selection_.empty()) return false;
            juce::SystemClipboard::copyTextToClipboard(bandsAsText(selection_));
            return true;
        }
        if (mods.isCommandDown() && (code == 'v' || code == 'V')) {
            const auto made = bandsFromText(juce::SystemClipboard::getTextFromClipboard());
            if (made.empty()) return false;
            touched("Bands pasted");
            selection_ = made;
            model_.selected = made.back();
            return done();
        }
        if (key.isKeyCode(juce::KeyPress::escapeKey)) { // closes what is open; then lets the selection go
            if (help_) help_ = false;
            else if (blind_) blindAction(5);
            else if (!selection_.empty()) selectOnly(zlp::kBandNum);
            else return false;
            return done();
        }
        if (!selection_.empty() && !mods.isCommandDown()) { // arrows: a semitone or half a dB; with Shift a tenth of that
            const auto fine = mods.isShiftDown() ? .1f : 1.f;
            if (key.isKeyCode(juce::KeyPress::leftKey)) { nudge(-fine / 12.f, 0.f); return done(); }
            if (key.isKeyCode(juce::KeyPress::rightKey)) { nudge(fine / 12.f, 0.f); return done(); }
            if (key.isKeyCode(juce::KeyPress::upKey)) { nudge(0.f, .5f * fine); return done(); }
            if (key.isKeyCode(juce::KeyPress::downKey)) { nudge(0.f, -.5f * fine); return done(); }
        }
        return false; // everything else (the space bar above all) belongs to the host
    }

    // ================================================================================== mouse
    void Editor::mouseMove(const juce::MouseEvent& e) { pointerAt(design(e)); }

    void Editor::pointerAt(const juce::Point<float> pos) {
        pointer_ = pos;
        const auto* hit = hitAt(pos);
        setHover(hit);
        const auto z = hit != nullptr ? hit->zone : kNone;
        setMouseCursor(z == kNode ? juce::MouseCursor::DraggingHandCursor
                       : (z == kOutGain || z == kPar || idOf(kindOf(z)) != nullptr) && !(z == kModQ && hit->index < 0) ? juce::MouseCursor::UpDownResizeCursor
                       : (z == kNone || z == kGraph || z == kModSelect) ? juce::MouseCursor::NormalCursor : juce::MouseCursor::PointingHandCursor);
        updatePreview();
    }

    void Editor::mouseDown(const juce::MouseEvent& e) {
        if (isShowing() && !hasKeyboardFocus(true)) grabKeyboardFocus(); // keys work once the plugin has been clicked
        press(design(e), e.mods);
    }

    void Editor::mouseDrag(const juce::MouseEvent& e) { dragTo(design(e), e.mods); }

    void Editor::mouseUp(const juce::MouseEvent& e) {
        pointer_ = design(e);
        release();
    }

    void Editor::mouseDoubleClick(const juce::MouseEvent& e) { doubleClick(design(e), e.mods); }

    void Editor::mouseWheelMove(const juce::MouseEvent& e, const juce::MouseWheelDetails& w) {
        if (w.isInertial) return; // the glide after the fingers lift must not keep changing a value
        // with Shift held macOS sends a wheel's movement on the other axis
        const auto delta = std::abs(w.deltaY) >= std::abs(w.deltaX) ? w.deltaY : w.deltaX;
        wheel(design(e), delta * 25.6f, e.mods); // one click of a wheel arrives as 10 / 256
    }

    juce::Rectangle<float> Editor::rectOf(const Zone z, const int index) const {
        for (const auto& region : hits_) for (const auto& h : region) if (h.zone == z && h.index == index) return h.r;
        return {};
    }

    void Editor::press(const juce::Point<float> pos, const juce::ModifierKeys mods) {
        pointer_ = pos;
        mouse_down_ = true;
        endWheel();
        const auto* hit = hitAt(pos);
        drag_zone_ = kNone;
        press_mods_ = mods;
        press_moved_ = false;
        if (preview_on_) updatePreview();
        if (edit_ != nullptr) commitEdit(true);
        pressed_ = {{}, kNone, 0};
        if (hit == nullptr) return;
        switch (hit->zone) { // the controls that are buttons
        case kSkin: case kUndo: case kRedo: case kAB: case kCompare: case kMode: case kAnalyzer: case kRange: case kDockType: case kDockSlope: case kDockChannel: case kDockPrev:
        case kDockNext: case kDockSolo: case kDockPower: case kDockDelete: case kEdit: case kTool: case kModAdd: case kModType: case kModPower: case kModChannel: case kModDyn:
        case kModPhase: case kPhase:
        case kPresetPrev: case kPresetNext: case kPresetName: case kTopSolo: case kTopGear: case kHelp: case kDockGear: case kBlind: case kOpt: case kBandOpt: case kView: case kHistory:
        case kTools: case kClash: case kListen: case kPanMode: case kSideType: case kFineToggle:
            pressed_ = *hit;
            break;
        default: break;
        }
        touched(hit->zone == kOpt ? "Option switched" : hit->zone == kOutGain ? "Output gain" : hit->zone == kBandOpt ? "Dynamics option" : "");
        if (mods.isPopupMenu()) { // right-click anything that belongs to a band: that band's menu; the empty graph: the graph's menu
            const auto on_band = hit->zone == kNode || hit->zone == kRangeHandle || hit->zone == kModSelect || hit->zone == kModFreq || hit->zone == kModGain
                                 || hit->zone == kModNote || hit->zone == kModDyn || hit->zone == kModChannel || hit->zone == kModPhase;
            const auto band = on_band ? static_cast<size_t>(hit->index) : zlp::kBandNum;
            if (model_.find(band) != nullptr) {
                if (!isSelected(band)) selectOnly(band);
                else model_.selected = band;
                showBandMenu(band);
                invalidateAll();
            } else if (hit->zone == kGraph) {
                showDisplayMenu(pos);
            }
            return;
        }
        const auto sel = model_.selected;
        const auto* sb = model_.find(sel);
        // Cmd-click on a number: back to its default
        if (mods.isCommandDown() && !mods.isAltDown() && (idOf(kindOf(hit->zone)) != nullptr || hit->zone == kOutGain || hit->zone == kPar) && hit->index >= 0
            && hit->zone != kRangeHandle && hit->zone != kThreshBar) {
            if (hit->zone == kOutGain) {
                model_.setGlobal(zlp::POutputGain::kID, 0.f);
            } else if (hit->zone == kPar) {
                if (auto* q = parParam(hit->index)) {
                    q->beginChangeGesture();
                    q->setValueNotifyingHost(q->getDefaultValue());
                    q->endChangeGesture();
                }
            } else {
                const auto kind = kindOf(hit->zone);
                const auto dock = hit->zone == kDockFreq || hit->zone == kDockGain || hit->zone == kDockQ || hit->zone == kDockDyn;
                const auto lead = dock ? sel : static_cast<size_t>(hit->index);
                for (const auto i : kind == kDockFreq || kind == kDockGain || kind == kDockQ || kind == kDockDyn ? targets(lead) : std::vector<size_t>{lead}) {
                    if (model_.find(i) == nullptr) continue;
                    if (kind == kDockDyn) {
                        model_.begin(zlp::PTargetGain::kID, i);
                        model_.setRange(i, 0.f, true);
                        model_.end(zlp::PTargetGain::kID, i);
                    } else if (auto* q = model_.param(idOf(kind), i)) {
                        model_.setOnce(idOf(kind), i, q->convertFrom0to1(q->getDefaultValue()));
                    }
                }
            }
            model_.refresh();
            invalidateAll();
            return;
        }
        switch (hit->zone) {
        case kSkin: setSkin(hit->index); break;
        case kUndo: historyJump(history_at_ - 1); break;
        case kRedo: historyJump(history_at_ + 1); break;
        case kHistory: showHistoryMenu(); break;
        case kAB:
            historyTick();
            beginMorph();
            p_.selectSnapshot(hit->index);
            model_.refresh();
            prev_bands_ = model_.bands; // a snapshot switch is not an edit
            prev_structure_ = model_.structure;
            break;
        case kTools:
            if (hit->index == 0) setSuggest(suggest_ ? kSuggestOff : kSuggestListening);
            if (hit->index == 3) setSuggest(kSuggestListening);
            if (hit->index == 4) { // live follows the music; hold keeps what is on screen
                const auto live = suggest_mode_ != kSuggestLive;
                suggest_mode_ = live ? kSuggestLive : kSuggestHolding;
                if (live) for (auto& gh : ghosts_) gh.missing_s = 0.0;
            }
            if (hit->index == 1) showClashMenu();
            if (hit->index == 2) startBlind();
            if (hit->index == 5) showMatchMenu();
            break;
        case kPar: // a plain parameter: dragged over its whole range in 180 px
            par_drag_ = parParam(hit->index);
            if (par_drag_ == nullptr) break;
            if (hit->index / 32 == kParSideFreq || hit->index / 32 == kParSideQ) model_.setOnce(zlp::PSideLink::kID, static_cast<size_t>(hit->index % 32), 0.f); // its own filter now
            drag_zone_ = kPar;
            drag_from_ = pos;
            drag_a_ = par_drag_->getValue();
            par_drag_->beginChangeGesture();
            break;
        case kListen: showListenMenu(); break;
        case kPanMode: model_.setGlobal(zlp::POutputPanMode::kID, model_.global(zlp::POutputPanMode::kID) > .5f ? 0.f : 1.f); break;
        case kSideType: showSideTypeMenu(static_cast<size_t>(hit->index)); break;
        case kFineToggle: fine_open_ = !fine_open_; break;
        case kPiano: // put the band on the nearest note
            if (const auto* b = model_.find(static_cast<size_t>(hit->index))) {
                model_.setOnce(zlp::PFreq::kID, b->idx, 440.f * std::exp2(std::round(12.f * std::log2(b->freq / 440.f)) / 12.f));
                selectOnly(b->idx);
            }
            break;
        case kGhost: // taken on mouse-up, with the ghost as it was when the mouse went down
            for (const auto& gh : ghosts_) if (gh.id == hit->index) ghost_press_ = gh;
            drag_zone_ = kGhost;
            break;
        case kClash: // taken on mouse-up, with the zone as it was when the mouse went down
            for (const auto& z : clashes_) if (z.id == hit->index) clash_press_ = z;
            drag_zone_ = kClash;
            break;
        case kCompare: p_.getController().setCompare(!p_.getController().getCompare()); break;
        case kMode: applyMode(hit->index); break;
        case kAnalyzer: analyzer_mode_ = hit->index; break;
        case kRange: range_idx_ = hit->index; break;
        case kGraph: { // on the overall curve: pulling makes a band. Anywhere else: a selection rectangle. A plain click is decided on release.
            press_clock_ = clock_;
            if (grabPress(pos, mods)) break; // the spectrum is frozen: this press takes a peak, or lets the spectrum go
            const auto& curve = sum();
            const auto at = juce::jlimit(0, static_cast<int>(curve.size()) - 1, juce::roundToInt((pos.x - screen_.getX()) / screen_.getWidth() * static_cast<float>(curve.size() - 1)));
            const auto on_curve = !curve.empty() && std::abs(pos.y - gy(juce::jlimit(-rangeDb(), rangeDb(), curve[static_cast<size_t>(at)]))) < 7.f;
            drag_zone_ = on_curve && !mods.isCommandDown() && !mods.isShiftDown() ? kPull : kLasso;
            drag_from_ = lasso_to_ = pos;
            lasso_base_ = mods.isShiftDown() || mods.isCommandDown() ? selection_ : std::vector<size_t>{};
            break;
        }
        case kNode: {
            const auto idx = static_cast<size_t>(hit->index);
            const auto* b = model_.find(idx);
            if (b == nullptr) break;
            press_was_selected_ = isSelected(idx);
            // a plain press selects at once (the dock appears, the drag can start); with a modifier the click decides on release
            if (!mods.isCommandDown() && !mods.isShiftDown() && !mods.isAltDown()) {
                if (!press_was_selected_) selectOnly(idx);
                else model_.selected = idx;
            }
            press_clock_ = clock_;
            drag_zone_ = kNode;
            drag_band_ = idx;
            drag_from_ = pos;
            break;
        }
        case kDockFreq: case kDockGain: case kDockQ: case kDockDyn:
            if (sb != nullptr) beginValue(hit->zone, sel, pos);
            break;
        case kModFreq: case kModGain: case kModRange: case kModThresh: case kModAttack: case kModRelease:
            beginValue(kindOf(hit->zone), static_cast<size_t>(hit->index), pos);
            break;
        case kModQ:
            if (hit->index < 0) { model_.selected = static_cast<size_t>(-1 - hit->index); showSlopeMenu(model_.selected); }
            else beginValue(kDockQ, static_cast<size_t>(hit->index), pos);
            break;
        case kModSelect: // the same three kinds of click as on a dot
            if (mods.isCommandDown()) toggleSelect(static_cast<size_t>(hit->index));
            else if (mods.isShiftDown()) selectRange(sel, static_cast<size_t>(hit->index));
            else selectOnly(static_cast<size_t>(hit->index));
            break;
        case kModAdd: {
            const auto band = model_.addBand(1000.f, 0.f, 0);
            if (band < zlp::kBandNum && edit_channel_ != 0) model_.setOnce(zlp::PLRMode::kID, band, static_cast<float>(edit_channel_));
            break;
        }
        case kModType: model_.selected = static_cast<size_t>(hit->index); showTypeMenu(model_.selected); break;
        case kModChannel: model_.selected = static_cast<size_t>(hit->index); showChannelMenu(model_.selected); break;
        case kModPhase:
            if (!isSelected(static_cast<size_t>(hit->index))) selectOnly(static_cast<size_t>(hit->index));
            else model_.selected = static_cast<size_t>(hit->index);
            cyclePhase(model_.selected);
            break;
        case kPhase:
            if (sb != nullptr && hit->index >= 0) setPhase(sel, hit->index == 0 ? zlp::kPhaseFollow : hit->index == 1 ? zlp::kPhaseLinear : zlp::kPhaseMinimum);
            break;
        case kModPower:
            if (const auto* b = model_.find(static_cast<size_t>(hit->index))) model_.setOnce(zlp::PFilterStatus::kID, b->idx, b->on() ? 1.f : 2.f);
            break;
        case kModDyn:
            if (const auto* b = model_.find(static_cast<size_t>(hit->index))) {
                model_.selected = b->idx;
                model_.begin(zlp::PTargetGain::kID, b->idx);
                model_.setRange(b->idx, b->dynamic ? 0.f : -3.f, true);
                model_.end(zlp::PTargetGain::kID, b->idx);
            }
            break;
        case kEdit: edit_channel_ = hit->index == 1 ? 3 : hit->index == 2 ? 4 : 0; break;
        case kTool:
            if (hit->index == 0) p_.ont_extra_.setProperty("stepped", !stepped(), nullptr);
            else showToolMenu(hit->index);
            break;
        case kDockType: if (sb != nullptr) showTypeMenu(sel); break;
        case kDockSlope: if (sb != nullptr) showSlopeMenu(sel); break;
        case kDockChannel: if (sb != nullptr) for (const auto i : targets(sel)) model_.setOnce(zlp::PLRMode::kID, i, static_cast<float>(hit->index)); break;
        case kDockPrev: case kDockNext: { // in the order the bands stand on the graph
            auto order = model_.bands;
            std::ranges::sort(order, [](const Band& a, const Band& b) { return a.freq < b.freq; });
            const auto n = static_cast<int>(order.size());
            int row = -1;
            for (int i = 0; i < n; ++i) if (order[static_cast<size_t>(i)].idx == sel) row = i;
            if (row >= 0) selectOnly(order[static_cast<size_t>((row + (hit->zone == kDockNext ? 1 : n - 1)) % n)].idx);
            break;
        }
        case kDockPower: if (sb != nullptr) for (const auto i : targets(sel)) model_.setOnce(zlp::PFilterStatus::kID, i, sb->on() ? 1.f : 2.f); break;
        case kDockDelete: if (sb != nullptr) deleteSelection(); break;
        case kDockSolo: case kTopSolo: // a click latches; holding it down listens only while held, and dragging sideways sweeps
            if (sb == nullptr && solo_band_ >= zlp::kBandNum) break;
            solo_was_on_ = solo_band_ < zlp::kBandNum;
            if (!solo_was_on_) setSolo(sel);
            press_clock_ = clock_;
            drag_zone_ = kSoloHold;
            drag_band_ = solo_band_;
            drag_from_ = pos;
            break;
        case kDockGear: if (sb != nullptr) showBandMenu(sel); break;
        case kTopGear: showGearMenu(); break;
        case kHelp: help_ = !help_; break;
        case kPresetName: showPresetMenu(); break;
        case kPresetPrev: stepPreset(-1); break;
        case kPresetNext: stepPreset(1); break;
        case kBlind: blindAction(hit->index); break;
        case kOpt: toggleOption(hit->index); break;
        case kBandOpt: toggleBandOption(static_cast<size_t>(hit->index / 8), hit->index % 8); break;
        case kView:
            inst_visual_ = hit->index == 1;
            p_.ont_extra_.setProperty("inst_visual", inst_visual_, nullptr);
            break;
        case kTrayAtt: case kTrayRel:
            beginValue(hit->zone == kTrayAtt ? kModAttack : kModRelease, static_cast<size_t>(hit->index), pos);
            break;
        case kRangeHandle: case kThreshBar:
            if (const auto* b = model_.find(static_cast<size_t>(hit->index))) {
                if (!isSelected(b->idx)) selectOnly(b->idx);
                drag_zone_ = hit->zone;
                drag_band_ = b->idx;
                drag_from_ = pos;
                drag_a_ = hit->zone == kRangeHandle ? b->range() : b->threshold;
                drag_b_ = 80.f / std::max(20.f, hit->r.getWidth() - 4.f); // threshold bar: dB per pixel
                model_.begin(idOf(hit->zone), b->idx);
            }
            break;
        case kOutGain:
            drag_zone_ = kOutGain;
            drag_from_ = pos;
            drag_a_ = model_.global(zlp::POutputGain::kID);
            if (auto* q = model_.globalParam(zlp::POutputGain::kID)) q->beginChangeGesture();
            break;
        case kModNote: model_.selected = static_cast<size_t>(hit->index); break;
        case kNone: default: break;
        }
        model_.refresh();
        pruneSelection();
        invalidateAll();
    }

    void Editor::beginNodeDrag(const juce::Point<float> pos, const juce::ModifierKeys mods) {
        if (!isSelected(drag_band_)) selectOnly(drag_band_); // a modifier drag on a dot outside the selection moves that dot
        model_.selected = drag_band_;
        captureStarts(drag_band_);
        for (const auto& s : drag_start_) {
            model_.begin(zlp::PFreq::kID, s.idx);
            model_.begin(zlp::PGain::kID, s.idx);
            model_.begin(zlp::PQ::kID, s.idx);
        }
        drag_from_ = pos;
        drag_q_ = mods.isCommandDown();
        drag_axis_ = 0;
    }

    void Editor::endStarts(const bool freq_gain_q) {
        if (freq_gain_q) {
            for (const auto& s : drag_start_) {
                model_.end(zlp::PFreq::kID, s.idx);
                model_.end(zlp::PGain::kID, s.idx);
                model_.end(zlp::PQ::kID, s.idx);
            }
        }
        drag_start_.clear();
    }

    void Editor::moveNodes(const juce::Point<float> pos, const juce::ModifierKeys mods) {
        if (mods.isCommandDown() != drag_q_) { // up and down just changed meaning: carry on from here, without a jump
            model_.refresh();
            for (auto& s : drag_start_) if (const auto* b = model_.find(s.idx)) s = {b->idx, b->type, b->freq, b->gain, b->q, b->target, b->dynamic};
            drag_from_ = pos;
            drag_q_ = mods.isCommandDown();
            drag_axis_ = 0;
        }
        auto d = pos - drag_from_;
        if (mods.isAltDown()) { // one axis only: whichever the pointer took first
            if (drag_axis_ == 0 && d.getDistanceFromOrigin() >= 5.f) drag_axis_ = std::abs(d.x) >= std::abs(d.y) ? 1 : 2;
            if (drag_axis_ == 0) return;
            (drag_axis_ == 1 ? d.y : d.x) = 0.f;
        } else {
            drag_axis_ = 0;
        }
        if (mods.isShiftDown()) d *= .1f;
        const Start* lead = nullptr;
        for (const auto& s : drag_start_) if (s.idx == drag_band_) lead = &s;
        if (lead == nullptr) return;
        // frequency: every selected band by the same ratio
        const auto ratio = xf(fx(lead->freq) + d.x) / lead->freq;
        if (std::abs(d.x) > 0.f) for (const auto& s : drag_start_) applyValue(kDockFreq, s.idx, juce::jlimit(10.f, 30000.f, s.freq * ratio));
        if (drag_q_ || !hasGainType(lead->type)) { // Cmd, or a band without a gain: up and down is the width
            const auto factor = std::exp2(-d.y / 80.f);
            for (const auto& s : drag_start_) applyValue(kDockQ, s.idx, juce::jlimit(.025f, 40.f, s.q * factor));
            return;
        }
        // gain: the dragged band follows the pointer, the others keep their proportion to it
        const auto k = nodeScale(lead->type);
        const auto steps = mods.isShiftDown() ? 100.f : 10.f; // tenths of a dB; hundredths with Shift
        const auto lead_gain = juce::jlimit(-30.f, 30.f, yg(gy(lead->gain * k) + d.y) / k);
        for (const auto& s : drag_start_) {
            if (!hasGainType(s.type)) continue;
            const auto gain = s.idx == lead->idx ? lead_gain : std::abs(lead->gain) > .05f ? s.gain * lead_gain / lead->gain : s.gain + lead_gain - lead->gain;
            applyValue(kDockGain, s.idx, juce::jlimit(-30.f, 30.f, std::round(gain * steps) / steps));
        }
    }

    void Editor::dragTo(const juce::Point<float> pos, const juce::ModifierKeys mods) {
        pointer_ = pos;
        if (drag_zone_ == kOutGain) {
            const auto v = std::round((drag_a_ - (pos.y - drag_from_.y) * (mods.isShiftDown() ? .005f : .05f)) * 10.f) / 10.f;
            if (auto* q = model_.globalParam(zlp::POutputGain::kID)) q->setValueNotifyingHost(q->convertTo0to1(juce::jlimit(-30.f, 30.f, v)));
            invalidateAll();
            return;
        }
        const auto d = pos - drag_from_;
        if (drag_zone_ == kPar) {
            if (par_drag_ != nullptr) {
                const auto v = juce::jlimit(0.f, 1.f, drag_a_ - d.y * (mods.isShiftDown() ? .1f : 1.f) / 180.f);
                par_drag_->setValueNotifyingHost(par_drag_->convertTo0to1(par_drag_->getNormalisableRange().snapToLegalValue(par_drag_->convertFrom0to1(v))));
            }
            invalidateAll();
            return;
        }
        if (drag_zone_ == kLasso || drag_zone_ == kPull) {
            if (!press_moved_ && d.getDistanceFromOrigin() < kMove) return;
            if (drag_zone_ == kPull && !press_moved_) { // the curve is being pulled: a new band comes off it and follows the pointer
                const auto band = createBand(drag_from_, press_mods_, true);
                if (band >= zlp::kBandNum) { drag_zone_ = kNone; return; }
                press_moved_ = true;
                drag_zone_ = kNode;
                drag_band_ = band;
                beginNodeDrag(drag_from_, mods);
                moveNodes(pos, mods);
            } else { // a rectangle: every dot inside it is selected
                press_moved_ = true;
                lasso_to_ = pos;
                const auto box = juce::Rectangle<float>(drag_from_, lasso_to_);
                selection_ = lasso_base_;
                for (const auto& b : model_.bands) {
                    const juce::Point<float> node{fx(b.freq), gy(juce::jlimit(-rangeDb(), rangeDb(), b.nodeDb()))};
                    if (box.contains(node) && !isSelected(b.idx)) selection_.push_back(b.idx);
                }
                if (!isSelected(model_.selected)) model_.selected = selection_.empty() ? zlp::kBandNum : selection_.front();
            }
            model_.refresh();
            invalidateAll();
            return;
        }
        if (drag_zone_ == kNone || drag_band_ >= zlp::kBandNum) return;
        const auto fine = mods.isShiftDown() ? .1f : 1.f;
        const auto* b = model_.find(drag_band_);
        if (b == nullptr) return;
        switch (drag_zone_) {
        case kNode:
            if (!press_moved_ && d.getDistanceFromOrigin() < kMove) break; // still holding still
            if (!press_moved_) {
                press_moved_ = true;
                beginNodeDrag(drag_from_, mods); // measured from where the mouse went down: the dot stays under the pointer
                if (autoListen() && !hold_solo_ && solo_band_ >= zlp::kBandNum) { // the option: hear the band alone while it is dragged
                    setSolo(drag_band_);
                    auto_solo_ = true;
                }
            }
            moveNodes(pos, mods);
            break;
        case kSoloHold: // sideways sweeps the band being listened to; Cmd and up or down changes its width
            if (!press_moved_ && d.getDistanceFromOrigin() < kMove) break;
            if (!press_moved_) {
                press_moved_ = true;
                drag_a_ = b->freq;
                drag_b_ = b->q;
                model_.begin(zlp::PFreq::kID, drag_band_);
                model_.begin(zlp::PQ::kID, drag_band_);
            }
            model_.set(zlp::PFreq::kID, drag_band_, juce::jlimit(10.f, 30000.f, drag_a_ * std::exp2(d.x * fine / 120.f)));
            if (mods.isCommandDown()) model_.set(zlp::PQ::kID, drag_band_, juce::jlimit(.025f, 40.f, drag_b_ * std::exp2(-d.y * fine / 80.f)));
            break;
        case kDockFreq: case kDockQ: { // the other selected bands move by the same ratio
            const auto factor = std::exp2(-d.y * fine / (drag_zone_ == kDockFreq ? 120.f : 150.f));
            for (const auto& s : drag_start_) applyValue(drag_zone_, s.idx, (drag_zone_ == kDockFreq ? s.freq : s.q) * factor);
            break;
        }
        case kModAttack: case kModRelease:
            applyValue(drag_zone_, drag_band_, drag_a_ * std::exp2(-d.y * fine / 150.f));
            break;
        case kRangeHandle: { // follows the graph's own scale, so the handle stays under the pointer
            const auto k = b->type == 1 || b->type == 3 ? .5f : 1.f;
            applyValue(kDockDyn, drag_band_, drag_a_ + (yg(pos.y) - yg(drag_from_.y)) * fine / k);
            break;
        }
        case kThreshBar: applyValue(kModThresh, drag_band_, drag_a_ + d.x * fine * drag_b_); break;
        case kDockGain: case kDockDyn: { // Alt trades one for the other: the gain moves, the far end of the range stays (or the reverse)
            const auto delta = -d.y * fine * .05f;
            for (const auto& s : drag_start_) {
                if (!hasGainType(s.type)) continue;
                const auto range = s.dynamic ? s.target - s.gain : 0.f;
                if (drag_zone_ == kDockGain) {
                    applyValue(kDockGain, s.idx, juce::jlimit(-30.f, 30.f, s.gain + delta));
                    if (mods.isAltDown() && s.dynamic) model_.set(zlp::PTargetGain::kID, s.idx, s.target);
                } else {
                    if (mods.isAltDown()) model_.set(zlp::PGain::kID, s.idx, juce::jlimit(-30.f, 30.f, std::round((s.gain - delta) * 100.f) / 100.f));
                    applyValue(kDockDyn, s.idx, range + delta);
                }
            }
            break;
        }
        case kModThresh:
            applyValue(drag_zone_, drag_band_, drag_a_ - d.y * fine * .15f);
            break;
        default: break;
        }
        model_.refresh();
        invalidateAll();
    }

    void Editor::release() {
        mouse_down_ = false;
        if (pressed_.zone != kNone) invalidate(pressed_.r.expanded(4.f));
        pressed_ = {{}, kNone, 0};
        const auto held = hold_solo_;
        if (hold_solo_) {
            hold_solo_ = false;
            setSolo(zlp::kBandNum);
        }
        if (auto_solo_) {
            auto_solo_ = false;
            setSolo(zlp::kBandNum);
        }
        if (drag_zone_ == kPar && par_drag_ != nullptr) par_drag_->endChangeGesture();
        par_drag_ = nullptr;
        if (grab_taken_) { // a peak was taken: the spectrum moves again (unless it was frozen for good)
            grab_taken_ = false;
            if (grab_ == kGrabAuto) grab_ = kGrabOff;
            rest_s_ = 0.0;
            rest_at_ = pointer_;
        }
        if (drag_zone_ == kOutGain) if (auto* q = model_.globalParam(zlp::POutputGain::kID)) q->endChangeGesture();
        if (drag_zone_ == kGhost) { // let go on the same ghost: take it
            const auto* hit = hitAt(pointer_);
            if (hit != nullptr && hit->zone == kGhost && hit->index == ghost_press_.id) { touched("Suggestion taken"); acceptGhost(ghost_press_); }
            ghost_press_ = {};
        }
        if (drag_zone_ == kClash) { // let go on the same button: take it
            const auto* hit = hitAt(pointer_);
            if (hit != nullptr && hit->zone == kClash && hit->index == clash_press_.id) duckClash(clash_press_);
            clash_press_ = {};
        }
        if ((drag_zone_ == kLasso || drag_zone_ == kPull) && !press_moved_) backgroundClick(drag_from_, press_mods_);
        if (drag_zone_ == kSoloHold) {
            if (press_moved_) {
                model_.end(zlp::PFreq::kID, drag_band_);
                model_.end(zlp::PQ::kID, drag_band_);
            }
            // held down or dragged: listening ends with the press. A quick click latches it, or lets a latched one go.
            if (press_moved_ || clock_ - press_clock_ > .3 || solo_was_on_) setSolo(zlp::kBandNum);
        } else if (drag_zone_ == kNode) {
            if (press_moved_) {
                endStarts(true);
            } else if (!held && model_.find(drag_band_) != nullptr) { // a click on a dot: the modifiers say what it means
                const auto m = press_mods_;
                if (m.isCommandDown() && m.isAltDown()) cycleShape(drag_band_);
                else if (m.isAltDown() && m.isShiftDown()) cycleSlope(drag_band_, 0);
                else if (m.isAltDown()) {
                    const auto on = model_.find(drag_band_)->on();
                    for (const auto i : targets(drag_band_)) model_.setOnce(zlp::PFilterStatus::kID, i, on ? 1.f : 2.f);
                } else if (m.isCommandDown()) toggleSelect(drag_band_);
                else if (m.isShiftDown()) selectRange(model_.selected, drag_band_);
                else if (press_was_selected_ && selection_.size() > 1) selectOnly(drag_band_); // a plain click inside a group picks that one
            }
        } else if (drag_band_ < zlp::kBandNum) {
            if (drag_zone_ == kDockGain || drag_zone_ == kDockDyn) {
                for (const auto& s : drag_start_) { model_.end(zlp::PGain::kID, s.idx); model_.end(zlp::PTargetGain::kID, s.idx); }
            } else if (drag_zone_ == kDockFreq || drag_zone_ == kDockQ) {
                for (const auto& s : drag_start_) model_.end(idOf(drag_zone_), s.idx);
            } else if (const auto* id = idOf(drag_zone_)) {
                model_.end(id, drag_band_);
            }
        }
        drag_start_.clear();
        const auto was = drag_zone_;
        drag_zone_ = kNone;
        drag_band_ = zlp::kBandNum;
        if (was != kNone) {
            model_.refresh();
            pruneSelection();
            invalidateAll();
        }
        updatePreview();
    }

    void Editor::doubleClick(const juce::Point<float> pos, const juce::ModifierKeys mods) {
        const auto* hit = hitAt(pos);
        touched();
        if (hit == nullptr) return;
        // the first click of this double-click may already have made a band here: leave it alone
        const auto just_born = model_.find(born_band_) != nullptr && clock_ - born_at_ < .6
                               && pos.getDistanceFrom({fx(model_.find(born_band_)->freq), gy(model_.find(born_band_)->nodeDb())}) < 14.f;
        if (hit->zone == kGraph) {
            if (!just_born) createBand(pos, mods, false);
        } else if (hit->zone == kNode) { // double-click a dot: type its values, Tab steps through them
            const auto idx = static_cast<size_t>(hit->index);
            if (just_born && idx == born_band_) return;
            selectOnly(idx);
            auto box = skin_ == 0 ? rectOf(kDockFreq) : rectOf(kModFreq, hit->index);
            if (box.isEmpty()) box = juce::Rectangle<float>(110.f, 24.f).withCentre({juce::jlimit(70.f, kW - 70.f, pos.x), std::max(60.f, pos.y - 34.f)});
            beginEdit(kDockFreq, idx, box);
        } else if (hit->zone == kOutGain) {
            beginEdit(kOutGain, zlp::kBandNum, hit->r);
        } else if (hit->zone == kPar) {
            beginEdit(kPar, static_cast<size_t>(hit->index), hit->r);
        } else if (hit->zone == kModNote) {
            beginEdit(kModNote, static_cast<size_t>(hit->index), hit->r);
        } else if (idOf(kindOf(hit->zone)) != nullptr && hit->index >= 0) { // double-click a number: type it
            const auto dock = hit->zone == kDockFreq || hit->zone == kDockGain || hit->zone == kDockQ || hit->zone == kDockDyn;
            beginEdit(kindOf(hit->zone), dock ? model_.selected : static_cast<size_t>(hit->index), hit->r);
        }
        model_.refresh();
        pruneSelection();
        invalidateAll();
    }

    // The value follows the wheel in proportion: a trackpad's small movements add up instead of each
    // counting as a whole step. The running values are kept unrounded, so snapping cannot swallow them.
    void Editor::wheel(const juce::Point<float> pos, const float notches, const juce::ModifierKeys mods) {
        const auto* hit = hitAt(pos);
        if (hit == nullptr || std::abs(notches) <= 0.f) return;
        if (hit->zone == kPar) {
            if (auto* q = parParam(hit->index)) {
                touched();
                q->beginChangeGesture();
                const auto v = juce::jlimit(0.f, 1.f, q->getValue() + notches * (mods.isShiftDown() ? .004f : .02f));
                q->setValueNotifyingHost(q->convertTo0to1(q->getNormalisableRange().snapToLegalValue(q->convertFrom0to1(v))));
                q->endChangeGesture();
                invalidateAll();
            }
            return;
        }
        const auto graph = hit->zone == kNode || hit->zone == kGraph || hit->zone == kRangeHandle;
        const auto dock = hit->zone == kDockFreq || hit->zone == kDockGain || hit->zone == kDockQ || hit->zone == kDockDyn;
        Zone kind;
        size_t lead;
        auto trade = false;
        if (graph) { // on the graph the modifiers choose what turns: Q, gain (Cmd), dynamic range (Alt), or gain against range (both)
            lead = hit->zone == kGraph ? (drag_zone_ == kNode ? drag_band_ : model_.selected) : static_cast<size_t>(hit->index);
            trade = mods.isAltDown() && mods.isCommandDown();
            kind = trade || mods.isCommandDown() ? kDockGain : mods.isAltDown() ? kDockDyn : kDockQ;
        } else {
            kind = kindOf(hit->zone);
            lead = dock ? model_.selected : hit->index >= 0 ? static_cast<size_t>(hit->index) : zlp::kBandNum;
        }
        const auto* id = idOf(kind);
        if (model_.find(lead) == nullptr || id == nullptr) return;
        touched();
        if (wheel_.kind != kind || wheel_.band != lead || wheel_.trade != trade) {
            endWheel();
            wheel_.kind = kind;
            wheel_.band = lead;
            wheel_.trade = trade;
            const auto wide = kind == kDockFreq || kind == kDockGain || kind == kDockQ || kind == kDockDyn;
            for (const auto i : wide ? targets(lead) : std::vector<size_t>{lead}) {
                const auto* b = model_.find(i);
                if (b == nullptr || ((kind == kDockGain || kind == kDockDyn) && !b->hasGain())) continue;
                wheel_.items.push_back({i, valueOf(kind, *b), b->target});
                model_.begin(id, i);
                if (trade) model_.begin(zlp::PTargetGain::kID, i);
            }
        }
        wheel_.until = clock_ + .4;
        const auto n = notches * (mods.isShiftDown() ? .25f : 1.f);
        wheel_.steps += n;
        const auto whole = static_cast<int>(wheel_.steps);
        wheel_.steps -= static_cast<float>(whole);
        for (auto& item : wheel_.items) {
            const auto* b = model_.find(item.band);
            if (b == nullptr) continue;
            if (kind == kDockQ && b->isCut() && graph) { // on a cut the wheel steps the slope
                if (whole != 0) model_.setOnce(zlp::POrder::kID, item.band, static_cast<float>(juce::jlimit(0, 6, b->order + whole)));
                continue;
            }
            if (kind == kDockQ || kind == kModAttack || kind == kModRelease) item.value *= std::exp2(n / 12.f);
            else if (kind == kDockFreq) item.value *= std::exp2(n / 24.f);
            else item.value += n * (kind == kDockGain ? .1f : .5f);
            if (auto* q = model_.param(id, item.band); q != nullptr && kind != kDockDyn) item.value = q->getNormalisableRange().getRange().clipValue(item.value);
            if (kind == kDockDyn) item.value = juce::jlimit(-30.f - b->gain, 30.f - b->gain, item.value);
            applyValue(kind, item.band, item.value);
            if (trade) model_.set(zlp::PTargetGain::kID, item.band, item.other); // the far end of the range stays where it was
        }
        model_.refresh();
        invalidateAll();
    }

    void Editor::endWheel() {
        if (wheel_.kind != kNone) {
            for (const auto& item : wheel_.items) {
                model_.end(idOf(wheel_.kind), item.band);
                if (wheel_.trade) model_.end(zlp::PTargetGain::kID, item.band);
            }
        }
        wheel_ = {};
    }
}
