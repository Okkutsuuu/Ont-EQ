// Ont-EQ interface test (`Ont-EQ --uitest`): paints both skins and drives them through the same
// entry points the mouse uses, then checks what the plugin's parameters ended up as.
// Also the small hooks the standalone's screenshot mode uses.
// Part of a derivative of ZLEqualizer (AGPLv3).

#include "../chore/eq_match/eq_match_optimizer.hpp"
#include "editor.hpp"

void lumenSelectBand(juce::AudioProcessorEditor* editor, size_t band);
void lumenSelectBand(juce::AudioProcessorEditor* editor, const size_t band) {
    if (auto* o = dynamic_cast<ont::Editor*>(editor)) o->model().selected = band;
}

void lumenDemo(juce::AudioProcessorEditor* editor, const juce::String& what);
void lumenDemo(juce::AudioProcessorEditor* editor, const juce::String& what) {
    if (auto* o = dynamic_cast<ont::Editor*>(editor)) o->demo(what);
}

void lumenPointer(juce::AudioProcessorEditor* editor, float x, float y);
void lumenPointer(juce::AudioProcessorEditor* editor, const float x, const float y) {
    if (auto* o = dynamic_cast<ont::Editor*>(editor)) o->pointerAt({x, y});
}

std::array<double, 3> lumenBenchFrame(juce::AudioProcessorEditor* editor, double dt, juce::Image& image);
std::array<double, 3> lumenBenchFrame(juce::AudioProcessorEditor* editor, const double dt, juce::Image& image) {
    if (auto* o = dynamic_cast<ont::Editor*>(editor)) return o->benchFrame(dt, image);
    return {};
}

int lumenUiTest(juce::AudioProcessorEditor* editor);
int lumenUiTest(juce::AudioProcessorEditor* editor) {
    if (auto* o = dynamic_cast<ont::Editor*>(editor)) return o->uiTest();
    std::printf("FAIL the plugin did not create the Ont-EQ editor\n");
    return 1;
}

namespace ont {
    void Editor::demo(const juce::String& what) {
        setSkin(what.startsWith("instrument") ? 1 : 0);
        if (what == "blind") startBlind();
        if (what == "suggest") setSuggest(kSuggestLive);
        if (what.contains("fine")) fine_open_ = true;
        if (what.contains("piano")) p_.ont_extra_.setProperty("piano", true, nullptr);
        if (what == "midside" || what == "instrument-midside") { // two bands split between Mid and Side: the channels get different curves
            setSkin(what == "midside" ? 0 : 1);
            model_.setOnce(zlp::PLRMode::kID, 1, 3.f);
            model_.setOnce(zlp::PLRMode::kID, 2, 4.f);
        }
        if (what.startsWith("instrument-phase")) { // every state of the phase chip: follows the mode, linear, minimum, and a dynamic band
            model_.setOnce(zlp::PBandPhase::kID, 1, static_cast<float>(zlp::kPhaseLinear));
            model_.setOnce(zlp::PBandPhase::kID, 2, static_cast<float>(zlp::kPhaseMinimum));
            model_.begin(zlp::PTargetGain::kID, 3);
            model_.setRange(3, -3.f);
            model_.end(zlp::PTargetGain::kID, 3);
            if (what.endsWith("dynamic")) model_.selected = 3;
        }
        // review-dyn0: a dynamic band dragged to 0 dB stays dynamic; review-spectral: SPECTRAL on a shape it cannot do
        if (what == "review-dyn0" || what == "review-spectral") {
            if (what == "review-spectral") model_.setOnce(zlp::PFilterType::kID, 1, 8.f); // Flat Tilt
            model_.begin(zlp::PTargetGain::kID, 1);
            model_.setRange(1, -3.f);
            if (what == "review-dyn0") model_.setRange(1, 0.f);
            model_.end(zlp::PTargetGain::kID, 1);
            model_.selected = 1;
            model_.refresh();
            if (what == "review-spectral") {
                juce::Image probe(juce::Image::ARGB, getWidth(), getHeight(), true);
                juce::Graphics g(probe);
                paint(g); // zones exist after a paint
                for (const auto& h : allHits()) if (h.zone == kBandOpt && h.index == 1 * 8 + 2) hover_ = h;
            }
        }
        if (what == "review-cut") model_.selected = 4; // the demo session's low cut, as a click makes it: Q 1, 24 dB/oct
        if (what == "help") {
            help_ = true;
            for (const auto& h : allHits()) if (h.zone == kDockDyn) hover_ = h;
        }
    }

    int Editor::uiTest() {
        int failures = 0, checks = 0;
        const auto check = [&](const bool ok, const juce::String& what) {
            ++checks;
            if (!ok) ++failures;
            std::printf("%s %s\n", ok ? "PASS" : "FAIL", what.toRawUTF8());
        };
        const juce::ModifierKeys none, shift(juce::ModifierKeys::shiftModifier), alt(juce::ModifierKeys::altModifier);
        // paint for real: zones only exist after a paint
        const auto shoot = [this](const float scale = 1.f) {
            setSize(juce::roundToInt(kW * scale), juce::roundToInt(kH * scale));
            juce::Image image(juce::Image::ARGB, getWidth(), getHeight(), true);
            juce::Graphics g(image);
            model_.refresh();
            dock_y_ = -1.f; // no frames pass between the test's steps: everything is drawn where it belongs, not mid-glide
            morph_.t = ring_t_ = 1.0;
            ring_band_ = model_.selected;
            paint(g);
            return image;
        };
        const auto spot = [this](const Zone z, const int index = 0) -> juce::Point<float> {
            for (const auto& h : allHits()) if (h.zone == z && h.index == index) return h.r.getCentre();
            return {-1.f, -1.f};
        };
        const auto has = [&](const Zone z, const int index = 0) { return spot(z, index).x >= 0.f; };
        const auto click = [&](const Zone z, const int index = 0, const juce::ModifierKeys mods = {}) {
            const auto at = spot(z, index);
            if (at.x < 0.f) return false;
            press(at, mods);
            release();
            shoot();
            return true;
        };
        const auto drag = [&](const Zone z, const int index, const float dx, const float dy, const juce::ModifierKeys mods = {}) {
            const auto at = spot(z, index);
            if (at.x < 0.f) return false;
            press(at, mods);
            for (int i = 1; i <= 4; ++i) dragTo(at + juce::Point<float>(dx, dy) * (static_cast<float>(i) / 4.f), mods);
            release();
            shoot();
            return true;
        };
        const auto band = [this](const size_t idx) { model_.refresh(); return model_.find(idx) != nullptr ? *model_.find(idx) : Band{}; };
        bool probe_bad = false;
        const auto probe = [&](const char* where) { // one block of quiet noise through the engine: is what comes out a number?
            if (probe_bad) return;
            juce::AudioBuffer<float> b(std::max(p_.getTotalNumInputChannels(), p_.getTotalNumOutputChannels()), 512);
            juce::MidiBuffer m;
            b.clear();
            for (int i = 0; i < 512; ++i) for (int c = 0; c < std::min(2, b.getNumChannels()); ++c) b.setSample(c, i, .01f * static_cast<float>(std::sin(i * .37)));
            p_.processBlock(b, m);
            for (int i = 0; i < 512; ++i) probe_bad = probe_bad || !std::isfinite(b.getSample(0, i));
            if (probe_bad) std::printf("  engine output not a number after: %s\n", where);
        };
        const auto near = [](const float a, const float b, const float tol) { return std::abs(a - b) <= tol; };

        while (!model_.bands.empty()) { model_.removeBand(model_.bands.front().idx); model_.refresh(); }
        setSkin(0);

        // LUMEN_MENU_SHOT=<file.png>: the menu style, drawn the way a menu draws its rows (menus are their own windows, out of reach of a screenshot)
        if (const auto shot = juce::SystemStats::getEnvironmentVariable("LUMEN_MENU_SHOT", {}); shot.isNotEmpty()) {
            juce::PopupMenu sub;
            sub.addItem(1, "x");
            std::vector<juce::PopupMenu::Item> rows;
            const auto row = [&rows](const juce::String& t, const bool ticked = false, const bool enabled = true, const bool has_sub = false, const bool sep = false) {
                juce::PopupMenu::Item it(t);
                it.isTicked = ticked; it.isEnabled = enabled; it.isSeparator = sep;
                if (has_sub) it.subMenu = std::make_unique<juce::PopupMenu>();
                rows.push_back(std::move(it));
            };
            row("Shape", false, true, true); row("Slope", false, true, true); row("Channel", false, true, true); row("Split into Mid and Side"); row("", false, true, false, true);
            row("Make dynamic"); row("Set the threshold automatically", true); row("Spectral: react per frequency inside the band", false, false); row("", false, true, false, true);
            row("Copy band"); row("Delete band");
            const juce::PopupMenu::Options options;
            int width = 0, height = 10;
            for (const auto& it : rows) {
                int w = 0, h = 0;
                look_.getIdealPopupMenuItemSizeWithOptions(it.text, it.isSeparator, 26, w, h, options);
                width = std::max(width, w);
                height += h;
            }
            juce::Image image(juce::Image::ARGB, (width + 10) * 2, height * 2, true);
            juce::Graphics g(image);
            g.addTransform(juce::AffineTransform::scale(2.f));
            look_.drawPopupMenuBackgroundWithOptions(g, width + 10, height, options);
            int y = 5, n = 0;
            for (const auto& it : rows) {
                int w = 0, h = 0;
                look_.getIdealPopupMenuItemSizeWithOptions(it.text, it.isSeparator, 26, w, h, options);
                look_.drawPopupMenuItemWithOptions(g, {5, y, width, h}, n++ == 3, it, options);
                y += h;
            }
            juce::File file(shot);
            file.deleteFile();
            juce::FileOutputStream out(file);
            juce::PNGImageFormat().writeImageToStream(image, out);
        }

        // 1. both skins paint at 1x and 2x and leave something on screen
        for (int skin = 0; skin < 2; ++skin) {
            setSkin(skin);
            for (const auto scale : {1.f, 2.f}) {
                const auto image = shoot(scale);
                int lit = 0;
                for (int y = 60; y < image.getHeight(); y += 23) for (int x = 0; x < image.getWidth(); x += 29) lit += image.getPixelAt(x, y).getBrightness() > .12f ? 1 : 0;
                check(lit > 20 && !allHits().empty(), kSkinNames[skin] + " paints at " + juce::String(scale, 0) + "x (" + juce::String(lit) + " lit samples)");
            }
        }
        setSkin(0);
        shoot();
        bool inside = true;
        for (const auto& h : allHits()) inside = inside && juce::Rectangle<float>(0.f, 0.f, kW, kH).expanded(1.f).contains(h.r);
        check(inside, "every clickable zone is inside the window");

        // 2. Aurora: add a band by double-clicking the graph
        doubleClick({fx(1000.f), gy(4.f)});
        shoot();
        check(model_.bands.size() == 1, "double-click on the graph adds a band");
        const auto a = model_.bands.empty() ? size_t{0} : model_.bands.front().idx;
        const auto ai = static_cast<int>(a);
        check(model_.selected == a && near(band(a).freq, 1000.f, 30.f) && near(band(a).gain, 4.f, .3f),
              "the new band is selected at the clicked point (" + juce::String(band(a).freq, 0) + " Hz, " + juce::String(band(a).gain, 2) + " dB)");
        check(has(kDockFreq) && has(kDockGain) && has(kDockQ) && has(kDockDyn), "the dock appears for the selected band");

        // 3. node drag, wheel, dock drags
        const auto before = band(a);
        drag(kNode, ai, 120.f, 40.f);
        check(band(a).freq > before.freq * 1.3f && band(a).gain < before.gain - .5f, "dragging the node moves frequency and gain");
        {   // Shift: a tenth of the travel, and no snapping to tenths of a dB
            const auto g_before = band(a).gain;
            drag(kNode, ai, 0.f, -7.f, shift);
            const auto moved = band(a).gain - g_before;
            check(moved > .01f && moved < .1f, "a fine drag moves the gain by less than a tenth of a dB (" + juce::String(moved, 3) + ")");
        }
        const auto node = spot(kNode, ai);
        wheel(node, 1.f, none);
        check(band(a).q > before.q * 1.02f, "the wheel over a node changes Q");
        {   // the wheel is proportional: a trackpad's many small movements add up to the same as one click
            press(spot(kGraph), none); // (ends the scroll above)
            release();
            model_.selected = a;
            shoot();
            const auto q0 = band(a).q;
            for (int i = 0; i < 20; ++i) wheel(spot(kNode, ai), .05f, none);
            check(near(band(a).q / q0, std::exp2(1.f / 12.f), .002f), "twenty small wheel movements equal one click (Q x " + juce::String(band(a).q / q0, 4) + ")");
            historyTick();
            const auto steps = history_.size();
            const auto gain0 = band(a).gain;
            for (int i = 0; i < 50; ++i) { wheel(spot(kDockGain), .02f, none); historyTick(); }
            check(near(band(a).gain - gain0, .1f, .011f), "fifty tiny movements on the gain add up to 0.1 dB (" + juce::String(band(a).gain - gain0, 3) + ")");
            check(history_.size() == steps, "while the scroll goes on, history waits");
            tick(.5);
            historyTick();
            check(history_.size() == steps + 1 && wheel_.kind == kNone, "a finished scroll is one history step");
        }
        const auto g0 = band(a).gain;
        drag(kDockGain, 0, 0.f, -40.f);
        const auto g1 = band(a).gain;
        check(near(g1 - g0, 2.f, .05f), "dragging the dock gain up 40 px adds 2 dB (" + juce::String(g1 - g0, 2) + ")");
        drag(kDockGain, 0, 0.f, -40.f, shift);
        check(near(band(a).gain - g1, .2f, .03f), "Shift makes the drag ten times finer");
        const auto f0 = band(a).freq;
        drag(kDockFreq, 0, 0.f, -120.f);
        check(near(band(a).freq / f0, 2.f, .05f), "dragging the dock frequency 120 px moves one octave");

        probe("3 node, wheel, dock");
        // 4. dynamic amount from the dock, and the range follows gain moves
        drag(kDockDyn, 0, 0.f, 80.f);
        const auto dyn = band(a);
        check(dyn.dynamic && near(dyn.range(), -4.f, .11f), "dragging DYN makes the band dynamic by that amount (" + juce::String(dyn.range(), 1) + " dB)");
        drag(kDockGain, 0, 0.f, 30.f);
        check(near(band(a).range(), dyn.range(), .11f), "moving the gain keeps the dynamic range (" + juce::String(band(a).range(), 2) + ")");
        check(has(kRangeHandle, ai) && has(kThreshBar, ai) && has(kBandOpt, ai * 8) && has(kTrayAtt, ai), "a dynamic band shows its range handle and the dynamics tray");
        {
            const auto r0 = band(a).range();
            const auto at = spot(kRangeHandle, ai);
            press(at, none);
            dragTo(at + juce::Point<float>(0.f, gy(-2.f) - gy(0.f)), none);
            release();
            shoot();
            check(near(band(a).range() - r0, -2.f, .15f), "dragging the range handle 2 dB down on the graph adds 2 dB of range (" + juce::String(band(a).range() - r0, 2) + ")");
            const auto t0 = band(a).threshold;
            drag(kThreshBar, ai, -40.f, 0.f);
            check(band(a).threshold < t0 - 10.f, "dragging the threshold marker left lowers the threshold");
            click(kBandOpt, ai * 8);
            const auto learn = model_.raw(zlp::PDynamicLearn::kID, a) > .5f;
            click(kBandOpt, ai * 8);
            check(learn != (model_.raw(zlp::PDynamicLearn::kID, a) > .5f), "the AUTO button switches the automatic threshold");
            live_gain_[a] = band(a).target; // as if the music pushed it all the way
            check(near(activity(band(a)), 1.f, .01f), "a band at the end of its range reads as fully active");
        }
        drag(kDockDyn, 0, 0.f, band(a).range() / .05f); // exactly back to zero
        check(band(a).dynamic && near(band(a).range(), 0.f, .01f), "dragging DYN back to zero leaves a dynamic band at 0 dB (it keeps its threshold and detector)");
        click(kDockDyn, 0, juce::ModifierKeys(juce::ModifierKeys::commandModifier));
        check(!band(a).dynamic, "Cmd-click on DYN makes it a plain band");
        check(has(kRangeHandle, ai), "a plain band offers a grip to pull into a dynamic band");
        {
            const auto at = spot(kRangeHandle, ai);
            press(at, none);
            dragTo(at + juce::Point<float>(0.f, gy(-3.f) - gy(0.f)), none);
            release();
            shoot();
            check(band(a).dynamic && near(band(a).range(), -3.f, .15f), "pulling the grip down 3 dB makes the band dynamic by 3 dB");
            drag(kDockDyn, 0, 0.f, band(a).range() / .05f); // exactly back to zero: still dynamic, at 0 dB
            click(kDockDyn, 0, juce::ModifierKeys(juce::ModifierKeys::commandModifier)); // a plain band again
        }

        probe("4 dynamics");
        // 5. channel, power, modes, range, undo
        click(kDockChannel, 3);
        check(band(a).channel == 3, "the M segment puts the band on the mid channel");
        click(kDockChannel, 0);
        click(kDockPower);
        check(!band(a).on(), "power bypasses the band");
        click(kNode, ai, alt);
        check(band(a).on(), "Alt-click on the node turns it back on");
        click(kMode, 1);
        check(model_.structure == 5, "Linear Phase selects the linear structure");
        click(kMode, 0);
        check(model_.structure == 0 && currentMode() == 0, "Minimum Phase selects the zero latency structure");
        click(kMode, 2);
        check(currentMode() == 2, "Dynamic lights up when chosen");
        doubleClick({fx(6000.f), gy(3.f)});
        shoot();
        {
            const auto born = model_.selected;
            check(model_.bands.size() == 2 && band(born).dynamic, "in Dynamic mode a new band is born dynamic");
            // a deep cut puts the node where the dock normally sits: it must stay reachable
            model_.setOnce(zlp::PGain::kID, born, -rangeDb());
            shoot();
            shoot();
            const auto* over = hitAt(spot(kNode, static_cast<int>(born)));
            check(over != nullptr && over->zone == kNode, "the dock moves away from a node at the bottom of the graph");
            model_.removeBand(born);
            model_.selected = a;
        }
        click(kMode, 0);
        check(currentMode() == 0 && model_.bands.size() == 1, "back to Minimum Phase");
        model_.setGlobal(zlp::PFilterStructure::kID, 3.f);
        shoot();
        check(currentMode() == -1, "Natural Phase lights none of the three modes");
        model_.setGlobal(zlp::PFilterStructure::kID, 0.f);
        shoot();
        const auto out0 = model_.global(zlp::POutputGain::kID);
        press(spot(kOutGain), none);
        dragTo(spot(kOutGain) + juce::Point<float>(0.f, -40.f), none);
        release();
        check(near(model_.global(zlp::POutputGain::kID) - out0, 2.f, .05f), "dragging OUT changes the output gain");
        press(spot(kOutGain), juce::ModifierKeys(juce::ModifierKeys::commandModifier));
        release();
        check(near(model_.global(zlp::POutputGain::kID), 0.f, .01f), "Cmd-click on OUT returns to 0 dB");
        doubleClick(spot(kOutGain));
        if (edit_ != nullptr) { edit_->setText("-3", false); commitEdit(true); }
        check(near(model_.global(zlp::POutputGain::kID), -3.f, .01f), "double-click on OUT lets you type the gain");
        model_.setGlobal(zlp::POutputGain::kID, 0.f);
        shoot();
        click(kRange, 0);
        check(near(rangeDb(), 3.f, .01f), "range switches to 3 dB");
        click(kRange, 2);
        // history: the timer records each finished change; the test calls that step by hand
        historyTick();
        const auto undo_from = band(a).gain;
        const auto steps = history_.size();
        drag(kDockGain, 0, 0.f, -60.f);
        historyTick();
        check(history_.size() == steps + 1 && history_.back().label.contains("gain"), "a finished drag becomes one named history step (" + history_.back().label + ")");
        click(kUndo);
        check(near(band(a).gain, undo_from, .02f), "undo takes back a whole drag");
        click(kRedo);
        check(near(band(a).gain, undo_from + 3.f, .05f), "redo brings it back");
        historyJump(0);
        check(model_.bands.empty() || history_at_ == 0, "the history list jumps to any earlier step");
        historyJump(static_cast<int>(history_.size()) - 1);
        shoot();
        {   // host automation is not the user: it must not fill the history, and undo must not fight it
            const auto before_steps = history_.size();
            model_.setOnce(zlp::PGain::kID, a, band(a).gain + 1.f);
            historyTick();
            check(history_.size() == before_steps, "a parameter moved by the host adds no history step");
            model_.setOnce(zlp::PGain::kID, a, band(a).gain - 1.f);
            historyTick();
            click(kOpt, 0);
            historyTick();
            check(history_.size() == before_steps + 1 && history_.back().label == "Option switched", "switching an option is its own step");
            drag(kDockGain, 0, 0.f, -20.f);
            historyTick();
            click(kUndo);
            check(model_.global(zlp::PAutoGain::kID) > .5f, "undoing a gain move leaves the option that was switched before it");
            click(kUndo);
            check(model_.global(zlp::PAutoGain::kID) < .5f, "one more undo switches the option back");
            historyJump(static_cast<int>(before_steps) - 1);
            shoot();
        }
        // four snapshots
        const auto in_a = band(a).gain;
        shoot();
        press(spot(kAB, 2), none);
        release();
        check(near(static_cast<float>(morph_.t), 0.f, .001f), "switching snapshot starts a glide instead of a jump");
        {   // half way through, the dot is between where it was and where it is going
            morph_.bands[0].gain = band(a).gain + 6.f;
            tick(.08);
            const auto mid = shownBand(band(a)).gain - band(a).gain;
            tick(.2);
            check(mid > .2f && mid < 5.8f && morph_.t >= 1.0 && near(shownBand(band(a)).gain, band(a).gain, .001f), "the picture glides to the new state and arrives (" + juce::String(mid, 2) + " dB to go at half time)");
            // the dock changes sides without a jump
            model_.selected = a;
            shoot();
            tick(.5);
            const auto rest = dock_y_;
            model_.setOnce(zlp::PGain::kID, a, -rangeDb());
            model_.refresh();
            tick(1.0 / 60.0);
            const auto moving = dock_y_;
            tick(.5);
            check(rest > 400.f && moving < rest - 20.f && moving > dock_y_ + 20.f && dock_y_ < 200.f, "the dock glides to the top when its dot goes to the bottom");
            model_.setOnce(zlp::PGain::kID, a, in_a);
            model_.refresh();
            tick(.5);
            shoot();
        }
        drag(kDockGain, 0, 0.f, 50.f);
        const auto in_c = band(a).gain;
        click(kAB, 0);
        check(near(band(a).gain, in_a, .02f) && p_.getABIndex() == 0, "snapshot A keeps its own setting");
        click(kAB, 2);
        check(near(band(a).gain, in_c, .02f) && !near(in_a, in_c, .5f), "snapshot C keeps its own setting");
        click(kAB, 0);
        // hold a node still: solo while held
        press(spot(kNode, ai), none);
        clock_ += .2;
        holdTick();
        check(solo_band_ >= zlp::kBandNum, "a short press on a node does not solo");
        clock_ += .4;
        holdTick();
        check(solo_band_ == a && hold_solo_, "holding a node still solos its band");
        release();
        check(solo_band_ >= zlp::kBandNum && !hold_solo_, "letting go ends the solo");
        shoot();

        probe("5 modes, history, snapshots");
        // 6. typed value
        shoot();
        doubleClick(spot(kDockFreq));
        check(edit_ != nullptr, "double-click on a number opens a text field");
        if (edit_ != nullptr) {
            edit_->setText("2.5k", false);
            commitEdit(true);
        }
        check(near(band(a).freq, 2500.f, 1.f), "typing 2.5k sets 2500 Hz (" + juce::String(band(a).freq, 1) + ")");

        // 7. solo, compare, blind test
        shoot();
        click(kDockSolo);
        check(solo_band_ == a, "solo listens to the selected band");
        click(kDockSolo);
        check(solo_band_ >= zlp::kBandNum, "solo switches off again");
        click(kCompare);
        check(p_.getController().getCompare(), "Compare switches to the matched bypass");
        click(kCompare);
        check(!p_.getController().getCompare(), "Compare switches back");
        startBlind();
        shoot();
        bool blind_ok = has(kBlind, 0) && has(kBlind, 2);
        for (int round = 0; round < kBlindRounds && blind_ok; ++round) {
            const auto slot = blind_eq_slot_;
            click(kBlind, 1 - slot); // listening to the other one must be the bypass
            blind_ok = blind_ok && p_.getController().getCompare();
            click(kCompare); // covered: must do nothing
            blind_ok = blind_ok && p_.getController().getCompare();
            const auto* top = hitAt(spot(kCompare));
            blind_ok = blind_ok && top != nullptr && top->zone == kNone;
            click(kBlind, slot);
            blind_ok = blind_ok && !p_.getController().getCompare();
            click(kBlind, 2 + slot); // always prefer the EQ
        }
        check(blind_ok && blind_round_ == kBlindRounds && blind_picks_ == kBlindRounds, "blind test runs eight rounds and counts the picks");
        {
            const auto* over = hitAt(spot(kNode, ai));
            check(over != nullptr && over->zone != kNode, "the blind test covers the graph while it is open");
        }
        click(kBlind, 5);
        check(!blind_ && !p_.getController().getCompare(), "closing the blind test restores the EQ");

        probe("7 solo, compare, blind");
        // 8. Instrument
        click(kSkin, 1);
        check(skin_ == 1 && static_cast<int>(p_.ont_extra_.getProperty("ont_mode", 0)) == 1, "the skin switch is saved with the session");
        check(has(kModFreq, ai) && has(kModGain, ai) && has(kModQ, ai) && has(kModAdd), "Instrument shows the band's module and an empty slot");
        click(kEdit, 1);
        click(kModAdd);
        check(model_.bands.size() == 2, "the empty module adds a band");
        const auto b = model_.bands.size() == 2 ? model_.bands.back().idx : a;
        const auto bi = static_cast<int>(b);
        check(band(b).channel == 3, "with EDIT on Mid the new band is a mid band");
        click(kEdit, 0);
        click(kTool, 0);
        drag(kModGain, bi, 0.f, -37.f);
        const auto stepped_gain = band(b).gain;
        check(stepped() && near(stepped_gain * 2.f, std::round(stepped_gain * 2.f), .02f) && stepped_gain > 1.f,
              "Stepped mode lands on 0.5 dB steps (" + juce::String(stepped_gain, 2) + ")");
        click(kTool, 0);
        click(kView, 0);
        check(!inst_visual_ && !visual(), "Ear switches the animations off");
        click(kModDyn, bi);
        check(band(b).dynamic && has(kModThresh, bi) && !has(kThreshBar, bi), "Ear: DYN on a module opens plain dynamics rows");
        const auto t0 = band(b).threshold;
        drag(kModThresh, bi, 0.f, 40.f);
        check(band(b).threshold < t0 - 3.f, "dragging THRESH lowers the threshold");
        click(kView, 1);
        check(inst_visual_ && has(kThreshBar, bi) && static_cast<bool>(p_.ont_extra_.getProperty("inst_visual", false)), "Visual shows the threshold bar and is saved");
        const auto t1 = band(b).threshold;
        drag(kThreshBar, bi, 30.f, 0.f);
        check(band(b).threshold > t1 + 5.f, "dragging the threshold bar right raises the threshold (" + juce::String(band(b).threshold - t1, 1) + " dB)");
        const auto r0 = band(b).range();
        drag(kModRange, bi, 0.f, 40.f);
        check(band(b).range() < r0 - 1.f, "the number on the DYN chip drags the range");
        const auto a0 = band(b).attack;
        drag(kModAttack, bi, 0.f, -60.f);
        check(band(b).attack > a0 * 1.1f, "dragging ATT changes the attack");
        {
            const auto at = spot(kModDyn, bi) + juce::Point<float>(spot(kModDyn, bi).x > 0.f ? 30.f : 0.f, 0.f); // the chevron end
            press(at, none);
            release();
            shoot();
        }
        check(!band(b).dynamic, "the chevron on the DYN chip switches dynamics off");
        click(kOpt, 0);
        check(model_.global(zlp::PAutoGain::kID) > .5f && ledsOn(), "the AUTO GAIN button switches auto gain on and lights up");
        click(kOpt, 0);
        click(kOpt, 3);
        check(static_cast<int>(std::round(model_.global(zlp::PCharacter::kID))) == 1, "the character button steps to Subtle");
        click(kOpt, 3);
        click(kOpt, 3);
        check(static_cast<int>(std::round(model_.global(zlp::PCharacter::kID))) == 0 && !ledsOn(), "and back to Clean, light off");
        click(kModPower, bi);
        check(!band(b).on(), "the module power button bypasses its band");
        {   // a cut band: SLOPE is a menu row, Q is a draggable Q, in the module and in the read-out
            model_.setOnce(zlp::PFilterType::kID, b, 4.f);
            model_.selected = b;
            shoot();
            int slope_rows = 0, q_rows = 0;
            bool order_ok = true;
            float slope_y = 0.f;
            for (const auto& h : allHits()) {
                if (h.zone != kModQ || h.r.getX() < kW - 210.f) continue;
                if (h.index == -1 - bi) { ++slope_rows; slope_y = h.r.getCentreY(); }
                if (h.index == bi) { ++q_rows; order_ok = h.r.getCentreY() > slope_y; }
            }
            check(slope_rows == 1 && q_rows == 1 && order_ok, "the read-out of a cut band has a slope row above a draggable Q row");
            const auto q0 = band(b).q;
            for (const auto& h : allHits()) {
                if (h.zone == kModQ && h.index == bi && h.r.getX() > kW - 210.f) {
                    press(h.r.getCentre(), none);
                    dragTo(h.r.getCentre() + juce::Point<float>(0.f, -60.f), none);
                    release();
                    break;
                }
            }
            check(band(b).q > q0 * 1.1f, "dragging the read-out Q of a cut band changes Q");
            model_.setOnce(zlp::PFilterType::kID, b, 0.f);
            shoot();
        }
        click(kModSelect, ai);
        check(model_.selected == a, "clicking a module selects its band");
        const auto sheet = recallSheet();
        check(sheet.contains("2500.0 Hz") && sheet.contains("Mid") && sheet.contains("byp"), "the recall sheet lists every band");
        doubleClick(spot(kModNote, ai));
        if (edit_ != nullptr) {
            edit_->setText("lift the vocal", false);
            commitEdit(true);
        }
        check(p_.ont_extra_.getProperty("note" + juce::String(ai), "").toString() == "lift the vocal" && recallSheet().contains("lift the vocal"), "a module note is saved and exported");

        probe("8 instrument");
        // suggestions, collision and target, fed with made-up spectra
        click(kSkin, 0);
        {
            // one analysis frame: a floor at -40 dB with narrow bumps (frequency, height in dB) on it
            const auto frame = [](const std::vector<std::pair<float, float>>& bumps) {
                Grid out{};
                for (int i = 0; i < Analyzer::kPoints; ++i) {
                    auto db = -40.f;
                    for (const auto& [f0, h] : bumps) db += h * std::exp(-std::pow(std::log2(Analyzer::frequencyAt(i) / f0) * 8.f, 2.f));
                    out[static_cast<size_t>(i)] = std::pow(10.f, db * .1f);
                }
                return out;
            };
            const float notes[4] = {700.f, 880.f, 1050.f, 1320.f};
            // a singer: the note moves every 0.6 s; a resonance at 400 Hz that is always there
            const auto sing = [&](const double seconds, const bool resonance) {
                for (double t = 0.0; t < seconds; t += 1.0 / 30.0) {
                    std::vector<std::pair<float, float>> bumps{{notes[static_cast<int>(clock_ / .6) % 4], 14.f}};
                    if (resonance) bumps.emplace_back(400.f, 12.f);
                    hear(frame(bumps), 1.0 / 30.0);
                    clock_ += 1.0 / 30.0;
                    updateGhosts(1.0 / 30.0);
                }
            };
            const auto ghostAt = [this](const float f) -> const Ghost* {
                for (const auto& gh : ghosts_) if (gh.alpha > .99f && std::abs(std::log2(gh.freq / f)) < 1.f / 6.f) return &gh;
                return nullptr;
            };
            listener_.reset();
            setSuggest(kSuggestLive);
            sing(1.5, true);
            check(ghosts_.empty() || ghosts_[0].alpha <= 0.f, "Suggest shows nothing in the first moments of a sung line");
            sing(12.0, true);
            shoot();
            const auto* res = ghostAt(400.f);
            bool on_note = false;
            for (const auto n : notes) on_note = on_note || ghostAt(n) != nullptr;
            juce::String all;
            for (const auto& gh : ghosts_) all << juce::String(gh.freq, 0) << " Hz " << signedDb(gh.gain, 1) << "/" << signedDb(gh.range, 1) << " a" << juce::String(gh.alpha, 2) << " " << gh.why << "; ";
            check(res != nullptr && !on_note, "Suggest proposes the resonance that stays at 400 Hz, not the notes being sung (" + all + ")");
            check(res != nullptr && res->gain <= -1.f && res->gain >= -3.f && res->why.contains("of the time"),
                  "the proposed cut is gentle and says why (" + (res != nullptr ? signedDb(res->gain, 1) + " dB, " + res->why : juce::String("none")) + ")");
            check(res != nullptr && res->q >= 1.5f && res->q <= 8.f && res->q > 3.f, "its Q comes from the width of the peak (" + juce::String(res != nullptr ? res->q : 0.f, 1) + ")");
            const auto res_id = res != nullptr ? res->id : 0;
            const auto res_freq = res != nullptr ? res->freq : 1.f;
            sing(5.0, true);
            res = ghostAt(400.f);
            check(res != nullptr && res->id == res_id && near(res->freq, res_freq, res_freq * .02f), "the ghost stays put while the singing goes on");
            shoot();
            pointerAt(spot(kGhost, res_id) + juce::Point<float>(20.f, 10.f));
            sing(8.0, false); // the resonance is gone, but the pointer is next to the ghost
            res = ghostAt(400.f);
            check(res != nullptr && res->id == res_id, "a ghost holds still while the pointer is near it");
            {   // taken when the mouse comes up, as it was when the mouse went down
                const auto count = model_.bands.size();
                const auto want = res != nullptr ? *res : Ghost{};
                press(spot(kGhost, res_id), none);
                check(model_.bands.size() == count, "pressing a ghost changes nothing yet");
                for (auto& gh : ghosts_) gh.freq *= 3.f; // the analysis moves on under the held button
                release();
                shoot();
                check(model_.bands.size() == count + 1 && near(band(model_.selected).freq, want.freq, 2.f) && near(band(model_.selected).gain, want.gain, .01f)
                      && near(band(model_.selected).q, want.q, .01f), "letting go adds the band the ghost showed (" + juce::String(band(model_.selected).freq, 0) + " Hz)");
                model_.removeBand(model_.selected);
                shoot();
            }
            pointerAt({-1.f, -1.f});
            setSkin(1);
            listener_.reset();
            setSuggest(kSuggestLive);
            sing(12.0, true);
            res = ghostAt(400.f);
            check(res != nullptr && res->gain >= -1.5f && res->gain <= -1.f, "in Instrument a proposal is never deeper than 1.5 dB");
            setSkin(0);
            setSuggest(kSuggestOff);
            shoot();

            probe("8b1 live suggest + accept");
            // the capture flow: press Suggest, it listens for eight seconds, the proposals then stay
            click(kTools, 0);
            check(suggest_mode_ == kSuggestListening && ghosts_.empty(), "Suggest starts by listening");
            sing(7.0, true);
            check(suggest_mode_ == kSuggestListening && ghosts_.empty(), "after seven seconds it is still listening");
            sing(1.5, true);
            sing(.5, true);
            shoot();
            res = ghostAt(400.f);
            check(suggest_mode_ == kSuggestHolding && res != nullptr && has(kGhost, res != nullptr ? res->id : 0), "after eight seconds the proposals appear");
            const auto held_id = res != nullptr ? res->id : 0;
            const auto held_freq = res != nullptr ? res->freq : 0.f;
            sing(15.0, false);
            res = ghostAt(400.f);
            check(res != nullptr && res->id == held_id && near(res->freq, held_freq, .01f), "and stay exactly where they are, whatever plays next");
            click(kTools, 3);
            check(suggest_mode_ == kSuggestListening && ghosts_.empty(), "Listen again starts over");
            click(kTools, 0);
            check(!suggest_, "Suggest switches off");

            probe("8b2 capture flow");
            // target: a flat reference against a track with a 400 Hz build-up leaves a dip to fill
            listener_.reset();
            for (int i = 0; i < 60; ++i) hear(frame({{400.f, 12.f}}), 1.0 / 30.0);
            for (auto& v : target_db_) v = -40.f;
            has_target_ = true;
            shoot();
            updateGap();
            check(has_gap_ && gapAt(400.f) < -6.f && std::abs(gapAt(5000.f)) < 2.f, "the target difference shows the 400 Hz excess (" + juce::String(gapAt(400.f), 1) + " dB)");
            {   // the optimiser behind "Match it with N bands" must put a cut on that excess
                std::vector<float> freqs, target;
                for (int i = 0; i < Analyzer::kPoints; ++i) {
                    const auto f = Analyzer::frequencyAt(i);
                    if (f < 30.f || f > 16000.f) continue;
                    freqs.push_back(f);
                    target.push_back(juce::jlimit(-12.f, 12.f, gap_[static_cast<size_t>(i)]));
                }
                const auto fit = zlchore::eq_match::fit(model_.sample_rate, freqs, target, 4, [] { return false; });
                bool cut = false;
                for (const auto& fp : fit.by_band_count.back()) cut = cut || (std::abs(std::log2(fp.freq / 400.0)) < .3 && fp.gain < -3.0);
                check(fit.by_band_count.size() > 1 && cut, "matching the target fits a cut at the excess");
            }
            has_target_ = has_gap_ = false;

            probe("8b3 target");
            // collision: both tracks loud between 200 and 400 Hz
            clash_id_ = 9999;
            clash_name_ = "Bass";
            has_clash_ = has_mine_ = true;
            clashes_ = {{7, 200.f, 400.f, 280.f, 200.f, 400.f, 280.f, 1.f, 2.f, true}};
            shoot();
            const auto count2 = model_.bands.size();
            check(has(kClash, 7), "the collision view marks the shared stretch with a button");
            const auto pill = spot(kClash, 7);
            press(pill, none);
            check(model_.bands.size() == count2, "pressing the button changes nothing yet");
            clashes_[0].centre = clashes_[0].to_centre = 2000.f; // the analysis moves on while the button is held
            release();
            shoot();
            const auto made = band(model_.selected);
            check(model_.bands.size() == count2 + 1 && made.dynamic && near(made.range(), -3.f, .1f) && near(made.freq, 280.f, 2.f) && near(made.gain, 0.f, .01f),
                  "letting go adds a dynamic cut where the zone was when it was pressed (" + juce::String(made.freq, 0) + " Hz)");
            model_.removeBand(model_.selected);
            clashes_ = {{8, 200.f, 400.f, 280.f, 200.f, 400.f, 280.f, 1.f, 2.f, true}};
            shoot();
            press(spot(kClash, 8), none);
            dragTo({fx(5000.f), screen_.getCentreY()}, none);
            release();
            shoot();
            check(model_.bands.size() == count2, "sliding off the button before letting go takes nothing");
            model_.selected = a;
            clash_id_ = 0;
            clashes_.clear();
            model_.selected = a;
            shoot();
        }

            probe("8b4 synthetic clash");
        {   // the same three features on real audio: this instance plays a full mix with one ringing tone,
            // a second instance plays a bass. Both run through the real engine and the shared hub.
            PluginProcessor other;
            other.setPlayConfigDetails(2, 2, 48000.0, 512);
            other.prepareToPlay(48000.0, 512);
            juce::MidiBuffer midi;
            double t = 0.0;
            const auto run = [&](PluginProcessor& proc, const bool bass) {
                juce::AudioBuffer<float> buffer(std::max(proc.getTotalNumInputChannels(), proc.getTotalNumOutputChannels()), 512);
                buffer.clear();
                for (int i = 0; i < 512; ++i) {
                    const auto time = (t + i) / 48000.0;
                    double s = 0.0;
                    int k = 0;
                    for (double f = 60.0; f < (bass ? 400.0 : 12000.0); f *= 1.0595, ++k) s += .012 / std::sqrt(f / 1000.0) * std::sin(juce::MathConstants<double>::twoPi * f * time + k * 1.7);
                    if (!bass) s += .12 * std::sin(juce::MathConstants<double>::twoPi * 6000.0 * time); // the ringing tone
                    for (int c = 0; c < std::min(2, buffer.getNumChannels()); ++c) buffer.setSample(c, i, static_cast<float>(s));
                }
                proc.processBlock(buffer, midi);
            };
            const auto others = shared::others(p_.shared_id_);
            bool listed = false;
            for (const auto& o : others) listed = listed || o.id == other.shared_id_;
            setClash(other.shared_id_, "Bass"); // the hub only listens to tracks somebody is watching
            for (int block = 0; block < 260; ++block) {
                run(p_, false);
                run(other, true);
                t += 512.0;
                if (block % 20 == 19) juce::Thread::sleep(120); // let the hub listen while the audio runs
            }
            Grid their{}, their_slow{}, mine{}, mine_slow{};
            const auto their_live = clash_watch_ != nullptr && clash_watch_->read(their, their_slow);
            const auto mine_live = mine_watch_ != nullptr && mine_watch_->read(mine, mine_slow);
            check(listed && their_live && mine_live, "a second instance shows up in the shared hub with a live spectrum");
            {   // each instance's spectrum must be its own: the bass has nothing at 6 kHz, whatever this track plays there
                const auto at6k = static_cast<size_t>(Analyzer::pointAt(6000.f));
                check(their_slow[at6k] < mine_slow[at6k] - 30.f && their[at6k] < mine[at6k] - 30.f,
                      "the bass instance's spectrum has none of this track's 6 kHz tone (" + juce::String(their_slow[at6k], 1) + " dB against " + juce::String(mine_slow[at6k], 1) + " dB)");
            }
            analyzer_.analyse(p_.tap_, false, model_.sample_rate, raw_pre_);
            for (int i = 0; i < 40; ++i) hear(raw_pre_, .25); // this track before its EQ, as the listener has it after ten seconds
            for (int i = 0; i < 20; ++i) updateClash(.25);    // five seconds pass
            bool in_bass = !clashes_.empty();
            for (const auto& c : clashes_) in_bass = in_bass && c.lo > 30.f && c.hi < 700.f && c.alpha > .99f;
            check(in_bass, "against a bass the collision is found in the low end only (" + (clashes_.empty() ? juce::String("none") : juce::String(clashes_[0].lo, 0) + " to " + juce::String(clashes_[0].hi, 0) + " Hz") + ")");
            {   // zones are steady: a band whose score wobbles around the threshold neither flickers nor jumps
                const auto id = clashes_.empty() ? 0 : clashes_[0].id;
                const auto lo = clashes_.empty() ? 0.f : clashes_[0].lo;
                int changes = 0;
                bool same = true;
                for (int i = 0; i < 40; ++i) {
                    const auto was = clashes_.size();
                    updateClash(.05);
                    changes += clashes_.size() != was ? 1 : 0;
                    same = same && !clashes_.empty() && clashes_[0].id == id && near(clashes_[0].lo, lo, lo * .02f);
                }
                check(changes == 0 && same, "the zone keeps its identity and its edges from frame to frame");
                shoot();
                pointerAt(spot(kClash, id));
                const auto centre = clashes_.empty() ? 0.f : clashes_[0].centre;
                if (!clashes_.empty()) clashes_[0].to_centre = centre * 2.f;
                for (int i = 0; i < 20; ++i) updateClash(.1);
                check(!clashes_.empty() && near(clashes_[0].centre, centre, .01f), "a zone under the pointer holds still");
                pointerAt({-1.f, -1.f});
            }
            setClash(0, {});
            clashes_.clear();
            probe("8b5 hub + clash zones");
            {   // the other track as a reference to match: its average spectrum arrives through the hub
                setReference(other.shared_id_, "Bass");
                listener_.reset();
                has_track_ = false;
                for (int block = 0; block < 120; ++block) {
                    run(p_, false);
                    run(other, true);
                    t += 512.0;
                    if (block % 20 == 19) {
                        juce::Thread::sleep(60);
                        analyzer_.analyse(p_.tap_, false, model_.sample_rate, raw_pre_);
                        extrasTick(.2);
                    }
                }
                updateGap();
                check(has_target_ && has_gap_ && target_name_ == "Bass" && gapAt(100.f) > gapAt(6000.f) + 6.f,
                      "another instance can be the reference: against a bass this track lacks lows, not highs (" + juce::String(gapAt(100.f), 1) + " and " + juce::String(gapAt(6000.f), 1) + " dB)");
                ref_watch_.reset();
                has_target_ = has_gap_ = false;
            }

            listener_.reset();
            setSuggest(kSuggestLive);
            for (int i = 0; i < 120; ++i) { // four seconds of the same passage
                analyzer_.analyse(p_.tap_, false, model_.sample_rate, raw_pre_);
                hear(raw_pre_, 1.0 / 30.0);
                updateGhosts(1.0 / 30.0);
            }
            bool tone = false;
            juce::String seen;
            for (const auto& gh : ghosts_) {
                tone = tone || (std::abs(std::log2(gh.freq / 6000.f)) < .08f && gh.gain <= -1.f && gh.gain >= -3.f && gh.alpha > .99f);
                seen << juce::String(gh.freq, 0) << " Hz " << signedDb(gh.gain, 1) << " dB " << gh.why << "; ";
            }
            check(tone, "on real audio Suggest finds the 6 kHz ringing tone and proposes at most 3 dB (" + seen + ")");
            setSuggest(kSuggestOff);
            has_track_ = false;
            probe("8b6 reference + tone suggest");
            {   // the analyser tells 50 Hz from 62 Hz (a 4096-point FFT put both in neighbouring bins), and it can hear one channel
                juce::AudioBuffer<float> buffer(std::max(p_.getTotalNumInputChannels(), p_.getTotalNumOutputChannels()), 512);
                const auto play = [&](const bool side_only) {
                    for (int block = 0; block < 80; ++block, t += 512.0) {
                        buffer.clear();
                        for (int i = 0; i < 512; ++i) {
                            const auto time = (t + i) / 48000.0;
                            const auto v = static_cast<float>(.2 * std::sin(juce::MathConstants<double>::twoPi * 50.0 * time) + .2 * std::sin(juce::MathConstants<double>::twoPi * 62.0 * time));
                            buffer.setSample(0, i, v);
                            buffer.setSample(1, i, side_only ? -v : v);
                        }
                        p_.processBlock(buffer, midi);
                    }
                };
                play(false);
                probe("8b7 two low tones");
                Grid low{};
                analyzer_.analyse(p_.tap_, false, model_.sample_rate, low);
                const auto at = [&low](const float f) { return powerToDb(low[static_cast<size_t>(Analyzer::pointAt(f))]); };
                check(at(50.f) > at(55.7f) + 6.f && at(62.f) > at(55.7f) + 6.f,
                      "the analyser separates 50 Hz from 62 Hz (" + juce::String(at(50.f), 1) + ", " + juce::String(at(55.7f), 1) + ", " + juce::String(at(62.f), 1) + " dB)");
                play(true);
                probe("8b8 side-only signal");
                Grid both{}, side{};
                analyzer_.analyse(p_.tap_, false, model_.sample_rate, both);
                analyzer_.analyse(p_.tap_, false, model_.sample_rate, side, Tap::kSide);
                const auto i50 = static_cast<size_t>(Analyzer::pointAt(50.f));
                check(powerToDb(side[i50]) > powerToDb(both[i50]) + 40.f, "on the Side channel it hears what the sum of both channels cancels");
                for (int block = 0; block < 140; ++block) { buffer.clear(); p_.processBlock(buffer, midi); } // silence in: the buffer holds the last output, and feeding that back 140 times overflows
            }
            other.releaseResources();
            shoot();
        }

        probe("8b suggest, clash, real audio");
        // 9. back in Aurora: delete
        click(kSkin, 0);
        model_.selected = b;
        shoot();
        click(kDockDelete);
        check(model_.bands.size() == 1 && model_.find(b) == nullptr, "delete removes the band");
        check(model_.selected != b, "the deleted band is no longer selected");

        probe("9 delete");
        // 10. the gestures EQ users already know
        {
            const juce::ModifierKeys cmd(juce::ModifierKeys::commandModifier), cmd_alt(juce::ModifierKeys::commandModifier | juce::ModifierKeys::altModifier),
                alt_shift(juce::ModifierKeys::altModifier | juce::ModifierKeys::shiftModifier);
            const auto clear = [&] {
                model_.refresh();
                while (!model_.bands.empty()) { model_.removeBand(model_.bands.front().idx); model_.refresh(); }
                selectOnly(zlp::kBandNum);
                clock_ += 2.0; // long after the last click
                shoot();
            };
            const auto at = [this](const float f, const float db) { return juce::Point<float>{fx(f), gy(db)}; };
            const auto clickAt = [&](const juce::Point<float> p, const juce::ModifierKeys m = {}) { press(p, m); release(); shoot(); };
            click(kMode, 0);
            clear();

            // making bands
            clickAt(at(1000.f, 3.f));
            check(model_.bands.size() == 1 && near(band(model_.selected).freq, 1000.f, 30.f) && near(band(model_.selected).gain, 3.f, .2f), "a click on the empty graph adds a band there");
            const auto b1 = model_.selected;
            press(at(1000.f, 3.f), none); // the second click of a double-click lands on the new dot
            release();
            doubleClick(at(1000.f, 3.f));
            check(model_.bands.size() == 1 && edit_ == nullptr, "a double-click adds one band, not two, and does not start typing");
            clock_ += 2.0;
            clickAt(at(4000.f, -6.f));
            check(model_.bands.size() == 1 && selection_.empty(), "with a band selected, a click on the background only deselects");
            clickAt(at(4000.f, -6.f), cmd);
            check(model_.bands.size() == 2, "Cmd-click adds a band whatever is selected");
            const auto b2 = model_.selected;
            clock_ += 2.0;
            doubleClick(at(250.f, 2.f), alt);
            shoot();
            const auto b3 = model_.selected;
            check(model_.bands.size() == 3 && band(b3).dynamic && near(band(b3).gain, 0.f, .01f) && near(band(b3).range(), 2.f, .2f), "Alt makes the new band dynamic: its gain becomes its range");
            clock_ += 2.0;
            selectOnly(zlp::kBandNum);
            doubleClick(at(24.f, 0.f));
            check(band(model_.selected).type == 4, "at the far left a new band is a low cut");
            model_.removeBand(model_.selected);
            clock_ += 2.0;
            doubleClick({fx(600.f), screen_.getBottom() - 12.f});
            check(band(model_.selected).type == 5, "at the very bottom it is a notch");
            model_.removeBand(model_.selected);
            clock_ += 2.0;
            doubleClick(at(12000.f, 4.f));
            check(band(model_.selected).type == 3 && near(band(model_.selected).gain, 8.f, .4f), "near the right end it is a high shelf whose dot sits under the pointer");
            model_.removeBand(model_.selected);
            clock_ += 2.0;
            shoot();
            {   // pulling the overall curve: a new band comes off it and follows the pointer
                selectOnly(zlp::kBandNum);
                shoot();
                const auto count = model_.bands.size();
                const auto& curve = sum();
                const juce::Point<float> start{fx(2000.f), gy(curve[static_cast<size_t>(juce::roundToInt(std::log(2000.f / 20.f) / std::log(1000.f) * static_cast<float>(curve.size() - 1)))])};
                press(start, none);
                dragTo(start + juce::Point<float>(0.f, gy(4.f) - gy(0.f)), none);
                release();
                shoot();
                check(model_.bands.size() == count + 1 && near(band(model_.selected).freq, 2000.f, 60.f) && near(band(model_.selected).gain, 4.f, .2f),
                      "dragging the white curve pulls a new band off it (" + juce::String(band(model_.selected).freq, 0) + " Hz, " + juce::String(band(model_.selected).gain, 1) + " dB)");
                model_.removeBand(model_.selected);
                shoot();
            }

            // selecting
            clickAt(spot(kNode, static_cast<int>(b1)));
            check(selection_.size() == 1 && model_.selected == b1, "a click on a dot selects it");
            clickAt(spot(kNode, static_cast<int>(b2)), cmd);
            check(selection_.size() == 2 && isSelected(b1) && isSelected(b2), "Cmd-click adds a dot to the selection");
            clickAt(spot(kNode, static_cast<int>(b2)), cmd);
            check(selection_.size() == 1 && isSelected(b1), "and takes it out again");
            clickAt(spot(kNode, static_cast<int>(b3)));
            clickAt(spot(kNode, static_cast<int>(b2)), shift);
            check(selection_.size() == 3, "Shift-click selects every band from the selected one to the clicked one");
            clickAt(at(90.f, -9.f));
            check(selection_.empty(), "a click on the background deselects");
            press(at(700.f, 8.f), none);
            dragTo(at(6000.f, -9.f), none);
            check(drag_zone_ == kLasso && selection_.size() == 2 && isSelected(b1) && isSelected(b2), "dragging on the background draws a rectangle that selects the dots inside");
            release();
            shoot();

            // moving a group
            const auto f1 = band(b1).freq, f2 = band(b2).freq, g1 = band(b1).gain, g2 = band(b2).gain;
            {
                const auto p = spot(kNode, static_cast<int>(b1));
                press(p, none);
                dragTo(p + juce::Point<float>(60.f, gy(g1 * .5f) - gy(g1)), none);
                release();
                shoot();
            }
            check(near(band(b1).freq / f1, band(b2).freq / f2, .01f) && band(b1).freq > f1 * 1.1f, "dragging one selected dot moves the frequency of all of them by the same ratio");
            check(near(band(b1).gain / g1, .5f, .05f) && near(band(b2).gain / g2, .5f, .05f), "and scales their gains relative to each other (" + juce::String(band(b1).gain / g1, 2) + ", " + juce::String(band(b2).gain / g2, 2) + ")");
            clickAt(spot(kNode, static_cast<int>(b1)));
            check(selection_.size() == 1, "a plain click on one dot of a group selects just that one");
            {   // Cmd: up and down is the width; Alt: one axis only
                const auto p = spot(kNode, static_cast<int>(b1));
                const auto was = band(b1);
                press(p, cmd);
                dragTo(p + juce::Point<float>(0.f, -80.f), cmd);
                release();
                shoot();
                check(near(band(b1).q / was.q, 2.f, .05f) && near(band(b1).gain, was.gain, .001f) && selection_.size() == 1, "Cmd-drag up doubles the Q and leaves the gain alone");
                const auto p2 = spot(kNode, static_cast<int>(b1));
                const auto was2 = band(b1);
                press(p2, alt);
                dragTo(p2 + juce::Point<float>(40.f, 9.f), alt);
                dragTo(p2 + juce::Point<float>(70.f, 30.f), alt);
                release();
                shoot();
                check(band(b1).freq > was2.freq * 1.05f && near(band(b1).gain, was2.gain, .001f) && band(b1).on(), "Alt-drag keeps to the axis it started on, and does not bypass");
            }
            clickAt(spot(kNode, static_cast<int>(b1)), cmd_alt);
            check(band(b1).type == 1, "Cmd+Alt-click steps to the next shape");
            model_.setOnce(zlp::PFilterType::kID, b1, 0.f);
            shoot();
            const auto order0 = band(b1).order;
            clickAt(spot(kNode, static_cast<int>(b1)), alt_shift);
            check(band(b1).order == (order0 + 1) % 7, "Alt+Shift-click steps to the next slope");
            model_.setOnce(zlp::POrder::kID, b1, static_cast<float>(order0));
            shoot();

            // typing
            clock_ += 2.0;
            clickAt(spot(kNode, static_cast<int>(b1)));
            doubleClick(spot(kNode, static_cast<int>(b1)));
            check(edit_ != nullptr && edit_kind_ == kDockFreq, "a double-click on a dot starts typing its frequency");
            if (edit_ != nullptr) edit_->setText("A4", false);
            editNext(1);
            check(near(band(b1).freq, 440.f, .5f) && edit_ != nullptr && edit_kind_ == kDockGain, "a note name is a frequency, and Tab moves on to the gain");
            if (edit_ != nullptr) edit_->setText("2x", false);
            editNext(1);
            check(near(band(b1).gain, 6.02f, .02f) && edit_ != nullptr && edit_kind_ == kDockQ, "2x is +6 dB, and Tab moves on to the Q");
            if (edit_ != nullptr) edit_->setText("50%", false);
            commitEdit(true);
            check(near(band(b1).q, 1.f, .02f), "50% puts a value in the middle of its range");
            check(near(parseNote("C#3+13"), 138.59f * std::exp2(.13f / 12.f), .05f) && near(parseNote("Bb2"), 116.54f, .05f) && !std::isfinite(parseNote("2k")) && noteName(440.f) == "A4",
                  "note names with sharps, flats and cents are read (" + noteName(446.f) + ")");
            shoot();

            // the wheel and its modifiers
            clickAt(spot(kNode, static_cast<int>(b1)));
            {
                const auto p = spot(kNode, static_cast<int>(b1));
                const auto was = band(b1);
                wheel(p, 3.f, cmd);
                check(near(band(b1).gain - was.gain, .3f, .011f) && near(band(b1).q, was.q, .001f), "Cmd+wheel changes the gain");
                wheel(p, -4.f, alt);
                check(band(b1).dynamic && near(band(b1).range(), -2.f, .11f), "Alt+wheel sets the dynamic range and makes the band dynamic");
                const auto target = band(b1).target, gain = band(b1).gain;
                wheel(p, 5.f, juce::ModifierKeys(juce::ModifierKeys::commandModifier | juce::ModifierKeys::altModifier));
                check(near(band(b1).gain - gain, .5f, .011f) && near(band(b1).target, target, .011f), "both together trade gain for range: the far end stays where it was");
                tick(.5);
                clickAt(spot(kDockDyn), cmd);
                check(!band(b1).dynamic, "Cmd-click on a number puts it back to its default (no dynamics)");
                clickAt(spot(kDockGain), cmd);
                check(near(band(b1).gain, 0.f, .001f), "Cmd-click on the gain gives 0 dB");
                model_.setOnce(zlp::PFilterType::kID, b1, 4.f);
                shoot();
                const auto slope = band(b1).order;
                wheel(spot(kNode, static_cast<int>(b1)), 1.f, none);
                check(band(b1).order == slope + 1, "on a cut the wheel steps the slope");
                tick(.5);
                model_.setOnce(zlp::PFilterType::kID, b1, 0.f);
                model_.setOnce(zlp::PGain::kID, b1, 2.f);
                shoot();
            }

            // the solo button: a click latches, holding and dragging sweeps and lets go
            {
                clickAt(spot(kNode, static_cast<int>(b1)));
                const auto was = band(b1).freq;
                const auto p = spot(kDockSolo);
                press(p, none);
                check(solo_band_ == b1, "pressing the headphones listens to the band at once");
                dragTo(p + juce::Point<float>(120.f, 0.f), none);
                check(near(band(b1).freq / was, 2.f, .05f), "dragging sideways while it is held sweeps the band");
                release();
                check(solo_band_ >= zlp::kBandNum, "letting go after a sweep ends the listening");
                shoot();
            }

            // keyboard
            keyPressed(juce::KeyPress('a', cmd, 0));
            check(selection_.size() == model_.bands.size() && model_.bands.size() == 3, "Cmd-A selects every band");
            const auto text_form = bandsAsText(selection_);
            const auto made = bandsFromText(text_form);
            model_.refresh();
            check(made.size() == 3 && model_.bands.size() == 6 && near(band(made[0]).freq, band(selection_[0]).freq, .2f) && band(made[0]).type == band(selection_[0]).type,
                  "bands copied as text paste back as the same bands");
            for (const auto i : made) model_.removeBand(i);
            model_.refresh();
            selectOnly(b1);
            const auto before_keys = band(b1);
            keyPressed(juce::KeyPress(juce::KeyPress::rightKey));
            keyPressed(juce::KeyPress(juce::KeyPress::upKey));
            check(near(band(b1).freq / before_keys.freq, std::exp2(1.f / 12.f), .002f) && near(band(b1).gain - before_keys.gain, .5f, .011f), "the arrows nudge by a semitone and by half a dB");
            keyPressed(juce::KeyPress(juce::KeyPress::upKey, shift, 0));
            check(near(band(b1).gain - before_keys.gain, .55f, .011f), "with Shift by a tenth of that");
            check(!keyPressed(juce::KeyPress(juce::KeyPress::spaceKey)), "the space bar is left to the host");
            historyTick();
            keyPressed(juce::KeyPress(juce::KeyPress::deleteKey));
            check(model_.find(b1) == nullptr && model_.bands.size() == 2, "Delete removes the selected band");
            historyTick();
            keyPressed(juce::KeyPress('z', cmd, 0));
            check(model_.find(b1) != nullptr, "Cmd-Z brings it back");
            selectOnly(b2);
            keyPressed(juce::KeyPress(juce::KeyPress::escapeKey));
            check(selection_.empty(), "Esc lets the selection go");
            check(&history_ == &p_.ont_history_ && history_.size() > 3, "the history belongs to the plugin, so it outlives the window");
            clear();
        }

        probe("10 gestures");
        // 10b. painting only what changed must give the same picture as painting everything
        for (int skin = 0; skin < 2; ++skin) {
            while (!model_.bands.empty()) { model_.removeBand(model_.bands.front().idx); model_.refresh(); }
            clock_ += 2.0;
            setSkin(skin);
            setSize(juce::roundToInt(kW), juce::roundToInt(kH));
            bench_driven_ = true;
            bench_dirty_.clear();
            juce::Image kept(juce::Image::ARGB, getWidth() * 2, getHeight() * 2, true);
            invalidateAll();
            benchFrame(1.0 / 60.0, kept);
            // a session: add two bands, hover things, select, make one dynamic, drag, deselect; a frame after every step
            const auto frames = [&](const int n) { for (int i = 0; i < n; ++i) benchFrame(1.0 / 60.0, kept); };
            doubleClick({fx(300.f), gy(5.f)});
            frames(3);
            clock_ += 2.0;
            press({fx(3000.f), gy(-4.f)}, juce::ModifierKeys(juce::ModifierKeys::commandModifier));
            release();
            frames(12);
            const auto second = model_.selected;
            pointerAt(skin == 0 ? spot(kDockGain) : spot(kModGain, static_cast<int>(second)));
            frames(2);
            pointerAt(spot(kCompare));
            frames(2);
            pointerAt({fx(800.f), gy(2.f)});
            frames(2);
            if (const auto handle = spot(kRangeHandle, static_cast<int>(second)); handle.x >= 0.f) {
                press(handle, none);
                dragTo(handle + juce::Point<float>(0.f, 30.f), none);
                frames(2);
                release();
            }
            frames(20);
            if (const auto node = spot(kNode, static_cast<int>(second)); node.x >= 0.f) {
                press(node, none);
                dragTo(node + juce::Point<float>(-140.f, -60.f), none);
                frames(2);
                dragTo(node + juce::Point<float>(-260.f, 120.f), none);
                frames(2);
                release();
            }
            frames(30);
            press({fx(60.f), gy(9.f)}, none); // click the background: deselect, the dock goes
            release();
            pointerAt({-1.f, -1.f});
            updatePreview();
            frames(40);
            juce::Image fresh(juce::Image::ARGB, getWidth() * 2, getHeight() * 2, true);
            {
                juce::Graphics g(fresh);
                g.addTransform(juce::AffineTransform::scale(2.f));
                paint(g);
            }
            int differing = 0, worst = 0;
            const juce::Image::BitmapData a(kept, juce::Image::BitmapData::readOnly), b(fresh, juce::Image::BitmapData::readOnly);
            for (int y = 0; y < a.height; ++y) {
                for (int x = 0; x < a.width; ++x) {
                    const auto ca = a.getPixelColour(x, y), cb = b.getPixelColour(x, y);
                    const auto d = std::max({std::abs(ca.getRed() - cb.getRed()), std::abs(ca.getGreen() - cb.getGreen()), std::abs(ca.getBlue() - cb.getBlue())});
                    differing += d > 6 ? 1 : 0;
                    worst = std::max(worst, d);
                }
            }
            check(differing == 0, kSkinNames[skin] + ": painting only what changed leaves the same picture as painting everything ("
                                  + juce::String(differing) + " pixels differ, worst by " + juce::String(worst) + ")");
            if (differing > 0) {
                if (const auto dump = juce::SystemStats::getEnvironmentVariable("LUMEN_DIFF_SHOT", {}); dump.isNotEmpty()) {
                    for (const auto& [img, tag] : {std::pair{kept, "kept"}, std::pair{fresh, "fresh"}}) {
                        juce::File file(dump + "-" + tag + "-" + juce::String(skin) + ".png");
                        file.deleteFile();
                        juce::FileOutputStream out(file);
                        juce::PNGImageFormat().writeImageToStream(img, out);
                    }
                }
            }
            bench_driven_ = false;
            bench_dirty_.clear();
        }
        setSkin(0);

        probe("10b partial paint");
        // 11. controls for the rest of the engine
        {
            const juce::ModifierKeys cmd(juce::ModifierKeys::commandModifier);
            while (!model_.bands.empty()) { model_.removeBand(model_.bands.front().idx); model_.refresh(); }
            clock_ += 2.0;
            setSkin(0);
            shoot();
            doubleClick({fx(1000.f), gy(-2.f)}, alt);
            shoot();
            const auto d = model_.selected;
            const auto di = static_cast<int>(d);
            check(band(d).dynamic && has(kFineToggle), "a dynamic band's tray has a way to the rest of its controls");
            click(kFineToggle);
            const auto knee = parIndex(kParKnee, d), sc_freq = parIndex(kParSideFreq, d), look = parIndex(kParLookahead, kGlobalBand), pan = parIndex(kParPan, kGlobalBand);
            check(fine_open_ && has(kPar, knee) && has(kPar, parIndex(kParRmsLen, d)) && has(kPar, parIndex(kParSmooth, d)) && has(kPar, sc_freq) && has(kPar, look) && has(kSideType, di),
                  "it opens knee, RMS, smoothing, the detector filter and look-ahead");
            const auto knee0 = model_.raw(zlp::PKneeW::kID, d);
            drag(kPar, knee, 0.f, -60.f);
            check(model_.raw(zlp::PKneeW::kID, d) > knee0 + 1.f, "dragging KNEE changes the knee (" + juce::String(model_.raw(zlp::PKneeW::kID, d), 1) + " dB)");
            click(kPar, knee, cmd);
            check(near(model_.raw(zlp::PKneeW::kID, d), knee0, .01f), "Cmd-click puts it back");
            check(model_.raw(zlp::PSideLink::kID, d) > .5f, "a new dynamic band listens to its own range");
            const auto f0 = model_.raw(zlp::PSideFreq::kID, d);
            drag(kPar, sc_freq, 0.f, -40.f);
            check(model_.raw(zlp::PSideLink::kID, d) < .5f && model_.raw(zlp::PSideFreq::kID, d) > f0 * 1.2f, "moving the detector's frequency gives it its own filter");
            click(kBandOpt, di * 8 + 3);
            check(model_.raw(zlp::PSideLink::kID, d) > .5f, "FOLLOW BAND ties it to the band again");
            click(kBandOpt, di * 8 + 5);
            check(solo_side_ && solo_band_ == d, "LISTEN plays what the detector hears");
            click(kBandOpt, di * 8 + 5);
            check(!solo_side_ && solo_band_ >= zlp::kBandNum, "and stops");
            drag(kPar, look, 0.f, -90.f);
            check(model_.global(zlp::PLookahead::kID) > 1.f, "look-ahead can be set (" + juce::String(model_.global(zlp::PLookahead::kID), 1) + " ms)");
            click(kPar, look, cmd);
            click(kBandOpt, di * 8 + 2);
            check(model_.raw(zlp::PSpectralON::kID, d) > .5f && has(kPar, parIndex(kParDensity, d)), "a spectral band shows its density");
            click(kBandOpt, di * 8 + 2);

            // output: pan and the channel you hear
            check(has(kListen) && has(kPar, pan) && has(kPanMode), "the output has a channel-listen switch and a pan");
            drag(kPar, pan, 0.f, -36.f);
            check(model_.global(zlp::POutputPan::kID) > 15.f && parText(pan).startsWith("R "), "dragging the pan up goes right (" + parText(pan) + ")");
            click(kPanMode);
            check(model_.global(zlp::POutputPanMode::kID) > .5f && parText(pan).startsWith("S "), "the pan can work between mid and side instead");
            click(kPanMode);
            click(kPar, pan, cmd);
            check(parText(pan) == "C", "Cmd-click centres it");
            setSkin(1);
            shoot();
            check(has(kListen) && has(kPar, pan) && has(kPar, knee), "Instrument has the same output controls and fine dynamics rows");
            setSkin(0);
            fine_open_ = false;
            shoot();

            // spectrum grab: rest on the spectrum, it freezes; drag a peak down, a bell follows
            {
                analyzer_mode_ = 1;
                for (int i = 0; i < Analyzer::kPoints; ++i) post_.db[static_cast<size_t>(i)] = -50.f + 22.f * std::exp(-std::pow(std::log2(Analyzer::frequencyAt(i) / 3000.f) * 6.f, 2.f));
                const juce::Point<float> on_peak{fx(3000.f), spectrumY(post_.db, fx(3000.f)) + 4.f};
                shoot();
                pointerAt(on_peak);
                grabTick(.5);
                grabTick(.5);
                check(grab_ == kGrabOff, "half a second on the spectrum changes nothing");
                grabTick(.5);
                grabTick(.5);
                bool labelled = false;
                for (const auto p : grab_peaks_) labelled = labelled || std::abs(std::log2(Analyzer::frequencyAt(p) / 3000.f)) < .06f;
                check(grab_ == kGrabAuto && labelled, "resting on the spectrum freezes it and marks its peak");
                const auto count = model_.bands.size();
                press(on_peak, none);
                dragTo(on_peak + juce::Point<float>(0.f, gy(-4.f) - gy(0.f)), none);
                release();
                shoot();
                const auto made = band(model_.selected);
                check(model_.bands.size() == count + 1 && near(made.freq, 3000.f, 120.f) && near(made.gain, -4.f, .2f) && made.type == 0 && made.q > 1.5f && grab_ == kGrabOff,
                      "dragging the peak down makes a bell there, as wide as the peak (" + juce::String(made.freq, 0) + " Hz, " + juce::String(made.gain, 1) + " dB, Q " + juce::String(made.q, 1) + ")");
                model_.removeBand(model_.selected);
                shoot();
                press(on_peak + juce::Point<float>(40.f, 170.f), none); // press and hold under the line: frozen until the background is clicked
                clock_ += 1.0;
                grabTick(.1);
                release();
                check(grab_ == kGrabHeld && model_.bands.size() == count, "holding the mouse on the spectrum keeps it frozen");
                press({fx(200.f), screen_.getY() + 80.f}, none);
                release();
                check(grab_ == kGrabOff && model_.bands.size() == count, "a click on the background lets it go, and does nothing else");
                pointerAt({-1.f, -1.f});
                for (auto& v : post_.db) v = -140.f;
            }

            // piano scale and auto-listen
            p_.ont_extra_.setProperty("piano", true, nullptr);
            model_.setOnce(zlp::PFreq::kID, d, 452.f);
            shoot();
            check(has(kPiano, di), "the piano scale shows a dot for the band");
            click(kPiano, di);
            check(near(band(d).freq, 440.f, .5f), "a click on it puts the band on the note");
            p_.ont_extra_.setProperty("piano", false, nullptr);
            p_.ont_extra_.setProperty("auto_listen", true, nullptr);
            shoot();
            {
                const auto p = spot(kNode, di);
                press(p, none);
                check(solo_band_ >= zlp::kBandNum, "with auto-listen on, a press alone does not solo");
                dragTo(p + juce::Point<float>(30.f, 0.f), none);
                check(solo_band_ == d, "dragging the dot plays the band alone");
                release();
                check(solo_band_ >= zlp::kBandNum, "and letting go ends it");
            }
            p_.ont_extra_.setProperty("auto_listen", false, nullptr);
            model_.removeBand(d);
            shoot();
        }

        probe("11 engine controls");
        // 12. the fix batch of 2026-11-24
        {
            while (!model_.bands.empty()) { model_.removeBand(model_.bands.front().idx); model_.refresh(); }
            selectOnly(zlp::kBandNum);
            clock_ += 2.0;
            setSkin(0);
            shoot();
            check(kSkinNames[0] == "Prism" && kSkinNames[1] == "Instrument", "the mixing view is called Prism");
            p_.ont_extra_.setProperty("ont_mode", "aurora", nullptr);
            const auto from_old_name = skinFromProperty(p_.ont_extra_.getProperty("ont_mode"));
            p_.ont_extra_.setProperty("ont_mode", 0, nullptr);
            check(from_old_name == 0 && skinFromProperty(p_.ont_extra_.getProperty("ont_mode")) == 0 && skinFromProperty(juce::var("instrument")) == 1 && skinFromProperty(juce::var(1)) == 1,
                  "a session saved with the old name or number opens in Prism");
            check(signedDb(-.004f) == "0.00" && signedDb(.004f) == "0.00" && signedDb(-.006f) == kMinus + "0.01", "a value that rounds to zero is shown without a sign");

            // one analysis frame: a floor at -50 dB with humps (centre, height in dB, width in octaves)
            const auto frame = [](const std::vector<std::array<float, 3>>& humps) {
                Grid out{};
                for (int i = 0; i < Analyzer::kPoints; ++i) {
                    auto db = -50.f;
                    for (const auto& h : humps) db += h[1] * std::exp(-std::pow(std::log2(Analyzer::frequencyAt(i) / h[0]) / h[2], 2.f));
                    out[static_cast<size_t>(i)] = std::pow(10.f, db * .1f);
                }
                return out;
            };
            // Clash: two tracks that really fight around 800 Hz. Take every proposal, again and again.
            const auto mine = frame({{800.f, 22.f, 1.1f}}), theirs = frame({{900.f, 22.f, .9f}});
            setClash(0, {});
            clash_id_ = 9999;
            clash_name_ = "Keys";
            clash_fed_ = true;
            has_clash_ = true;
            listener_.reset();
            for (size_t i = 0; i < theirs.size(); ++i) clash_fast_[i] = clash_db_[i] = powerToDb(theirs[i]);
            const auto play = [&](const double seconds) {
                for (double t = 0.0; t < seconds; t += .25) {
                    raw_pre_ = mine;
                    hear(mine, .25);
                    clock_ += .25;
                    updateCurves();
                    updateClash(.25);
                }
            };
            play(6.0);
            shoot();
            int shown = 0;
            for (const auto& z : clashes_) shown += z.alive ? 1 : 0;
            check(shown >= 1 && shown <= 3 && clashes_[0].both > .9f && clashes_[0].to_lo < 900.f && clashes_[0].to_hi > 800.f,
                  "two tracks that fight around 800 Hz: at most three proposals, each with its evidence (" + juce::String(shown) + " shown, both busy "
                  + juce::String(juce::roundToInt(clashes_.empty() ? 0.f : clashes_[0].both * 100.f)) + "% of the time)");
            int rounds = 0, accepts = 0;
            for (; rounds < 6; ++rounds) {
                std::vector<Clash> offered;
                for (const auto& z : clashes_) if (z.alive) offered.push_back(z);
                if (offered.empty()) break;
                for (const auto& z : offered) { duckClash(z); ++accepts; }
                model_.refresh();
                updateCurves();
                int during = 0;
                play(5.0);
                for (const auto& z : clashes_) during += z.alive ? 1 : 0;
                if (rounds == 0) check(during == 0, "a stretch just tamed is not proposed again while the change settles");
                play(7.0);
            }
            shoot();
            bool apart = true, within = true;
            float deepest = 0.f;
            for (const auto& a1 : model_.bands) {
                within = within && a1.range() >= -kTameBudget - .01f;
                for (const auto& b1 : model_.bands) apart = apart && (a1.idx == b1.idx || std::abs(std::log2(a1.freq / b1.freq)) >= 1.f / 3.f);
            }
            for (const auto v : clash_eq_) deepest = std::min(deepest, v);
            check(rounds <= 3 && clashes_.empty(), "taking every proposal ends it: none are left after " + juce::String(rounds) + " rounds (" + juce::String(accepts) + " taken, "
                                                    + juce::String(static_cast<int>(model_.bands.size())) + " bands)");
            check(apart && within && deepest >= -kTameBudget - .3f && !model_.bands.empty(),
                  "no two bands within a third of an octave, and no stretch cut by more than 6 dB (deepest " + juce::String(deepest, 1) + " dB)");
            const auto note_image = shoot();
            juce::ignoreUnused(note_image);
            check(clashes_.empty() && has_clash_ && clash_heard_ > 3.0, "with nothing left Clash says so instead of proposing more");
            clash_fed_ = false;
            setClash(0, {});
            while (!model_.bands.empty()) { model_.removeBand(model_.bands.front().idx); model_.refresh(); }
        }
        {   // on the real engine: a Tame band rests on steady material, where the automatic threshold kept it engaged;
            // the automatic threshold's marker stays put through silence; a spectral band shows what it reduces
            juce::AudioBuffer<float> buffer(std::max(p_.getTotalNumInputChannels(), p_.getTotalNumOutputChannels()), 512);
            juce::MidiBuffer midi;
            std::uint32_t seed = 4242u;
            double t = 0.0;
            bool bad_seen = false;
            const auto run = [&](const double seconds, const float noise, const float tone_level, const double tone_hz, const std::function<void()>& every_frame) {
                for (int block = 0; block < juce::roundToInt(seconds * 48000.0 / 512.0); ++block, t += 512.0) {
                    buffer.clear();
                    for (int i = 0; i < 512; ++i) {
                        seed = seed * 1664525u + 1013904223u;
                        const auto v = (static_cast<float>(seed >> 8) / 8388608.f - 1.f) * noise + tone_level * static_cast<float>(std::sin(juce::MathConstants<double>::twoPi * tone_hz * (t + i) / 48000.0));
                        for (int c = 0; c < std::min(2, buffer.getNumChannels()); ++c) buffer.setSample(c, i, v);
                    }
                    p_.processBlock(buffer, midi);
                    for (int i = 0; i < 512 && !bad_seen; ++i) bad_seen = !std::isfinite(buffer.getSample(0, i));
                    if (block % 2 == 1 && every_frame) every_frame();
                }
            };
            p_.getController().setEditorON(true);
            float mean_gain = 0.f; // of the last run, in dB
            const auto engaged = [&](const size_t idx, const double seconds, const float noise) { // the share of the time the band is more than half way into its range
                int frames = 0, busy = 0;
                float sum = 0.f;
                run(seconds, noise, 0.f, 1000.0, [&] {
                    model_.refresh();
                    analyzer_.analyse(p_.tap_, false, model_.sample_rate, raw_pre_);
                    updateClash(1024.0 / 48000.0);
                    p_.tameTick(1024.0 / 48000.0); // the plugin's timer does this in a host
                    live_gain_[idx] = static_cast<float>(p_.getController().getCurrentGain(idx));
                    ++frames;
                    sum += live_gain_[idx];
                    busy += activity(band(idx)) > .5f ? 1 : 0;
                });
                mean_gain = sum / static_cast<float>(std::max(1, frames));
                return static_cast<float>(busy) / static_cast<float>(std::max(1, frames));
            };
            // the old way: the automatic threshold
            model_.addBand(800.f, 0.f, 0);
            model_.refresh();
            const auto old_way = model_.selected;
            model_.begin(zlp::PTargetGain::kID, old_way);
            model_.setRange(old_way, -3.f);
            model_.end(zlp::PTargetGain::kID, old_way);
            model_.setOnce(zlp::PThreshold::kID, old_way, -40.f); // the automatic threshold as a new band has it
            model_.setOnce(zlp::PKneeW::kID, old_way, 8.f);
            engaged(old_way, 4.0, .05f);
            const auto with_auto = engaged(old_way, 3.0, .05f);
            model_.removeBand(old_way);
            model_.refresh();
            // the new way: Tame measures the level and puts the threshold above it
            Clash zone{1, 600.f, 1100.f, 800.f, 600.f, 1100.f, 800.f, 1.f, 2.f, true};
            duckClash(zone);
            const auto tame = model_.selected;
            engaged(tame, 4.0, .05f);
            const auto measured = band(tame).threshold;
            const auto with_tame = engaged(tame, 3.0, .05f);
            const auto gain_steady = mean_gain;
            const auto plus6 = engaged(tame, 2.0, .1f); // where it starts to work
            const auto gain6 = mean_gain;
            const auto plus12 = engaged(tame, 2.0, .2f);
            const auto gain12 = mean_gain;
            const auto when_busy = engaged(tame, 2.0, .4f); // the stretch gets 18 dB louder
            const auto gain18 = mean_gain;
            check(model_.raw(zlp::PDynamicLearn::kID, tame) < .5f && measured < -1.f && measured > -80.f && with_tame < .5f && when_busy > .5f && plus6 <= plus12 && plus12 <= when_busy,
                  "a Tame band rests on steady material and dips when the stretch gets busy: engaged " + juce::String(juce::roundToInt(with_tame * 100.f)) + "% of the time, "
                  + juce::String(juce::roundToInt(plus6 * 100.f)) + "% at +6 dB, " + juce::String(juce::roundToInt(plus12 * 100.f)) + "% at +12 dB, "
                  + juce::String(juce::roundToInt(when_busy * 100.f)) + "% at +18 dB; mean gain of -3: " + juce::String(gain_steady, 2) + ", " + juce::String(gain6, 2) + ", "
                  + juce::String(gain12, 2) + ", " + juce::String(gain18, 2) + " dB (threshold measured at " + juce::String(measured, 1) + " dB; with the automatic threshold: "
                  + juce::String(juce::roundToInt(with_auto * 100.f)) + "%)");
            model_.removeBand(tame);
            model_.refresh();

            // the automatic threshold's marker through a pause
            model_.addBand(1000.f, 0.f, 0);
            model_.refresh();
            const auto au = model_.selected;
            model_.begin(zlp::PTargetGain::kID, au);
            model_.setRange(au, -6.f);
            model_.end(zlp::PTargetGain::kID, au);
            run(5.0, .05f, 0.f, 1000.0, nullptr);
            const auto marker = thresholdAbs(band(au));
            run(10.0, 0.f, 0.f, 1000.0, nullptr);
            check(model_.raw(zlp::PDynamicLearn::kID, au) > .5f && near(thresholdAbs(band(au)), marker, 1.f) && marker > -70.f,
                  "the automatic threshold's marker does not move during ten seconds of silence (" + juce::String(marker, 1) + " to " + juce::String(thresholdAbs(band(au)), 1) + " dB)");
            // the same band made spectral, with a tone standing out inside it
            model_.setOnce(zlp::PSpectralON::kID, au, 1.f);
            run(6.0, .01f, .004f, 1000.0, nullptr);
            model_.refresh();
            liveTick(.1);
            liveTick(.1);
            liveTick(.1);
            updateCurves();
            const auto& live = curves_[au].live;
            size_t low = 0;
            for (size_t i = 0; i < live.size(); ++i) if (live[i] < live[low]) low = i;
            const auto low_hz = 20.f * std::pow(1000.f, static_cast<float>(low) / static_cast<float>(std::max<size_t>(1, live.size() - 1)));
            check(spectral(band(au)) && activity(band(au)) > .4f && !live.empty() && live[low] < -2.f && std::abs(std::log2(low_hz / 1000.f)) < .12f
                  && near(live_side_[au], thresholdAbs(band(au)), 14.f),
                  "a spectral band shows what it does: " + juce::String(juce::roundToInt(activity(band(au)) * 100.f)) + "% engaged, the curve dips " + juce::String(live.empty() ? 0.f : live[low], 1)
                  + " dB at " + juce::String(low_hz, 0) + " Hz, level and threshold on one scale (" + juce::String(live_side_[au], 1) + " and " + juce::String(thresholdAbs(band(au)), 1) + " dB)");
            model_.removeBand(au);
            run(.5, 0.f, 0.f, 1000.0, nullptr);
            model_.refresh();
            check(!bad_seen, "the engine's output stayed a number through the Tame, pause and spectral runs");
        }
        {   // spectrum grab on a spectrum that moves, as music does, with the pointer resting on the tip of a peak
            setSkin(0);
            analyzer_mode_ = 1;
            selectOnly(zlp::kBandNum);
            const auto peak = [](const float height) {
                Grid db{};
                for (int i = 0; i < Analyzer::kPoints; ++i) db[static_cast<size_t>(i)] = -55.f + height * std::exp(-std::pow(std::log2(Analyzer::frequencyAt(i) / 2500.f) * 6.f, 2.f));
                return db;
            };
            post_.db = peak(26.f);
            shoot();
            const juce::Point<float> tip{fx(2500.f), spectrumY(post_.db, fx(2500.f))};
            pointerAt(tip);
            for (int i = 0; i < 16; ++i) { // 1.6 s: the peak breathes between 26 and 12 dB above the floor
                post_.db = peak(i % 2 == 0 ? 26.f : 12.f);
                grabTick(.1);
            }
            bool marked = false;
            for (const auto p : grab_peaks_) marked = marked || std::abs(std::log2(Analyzer::frequencyAt(p) / 2500.f)) < .06f;
            check(grab_ == kGrabAuto && marked, "resting on the tip of a peak that moves with the music freezes the spectrum and marks the peak");
            const auto count = model_.bands.size();
            const juce::Point<float> on_label{fx(2500.f) + 6.f, spectrumY(grab_db_, fx(2500.f)) - 18.f}; // people aim at the label as much as at the line
            pointerAt(on_label);
            for (int i = 0; i < 8; ++i) grabTick(.1);
            check(grab_ == kGrabAuto, "moving the pointer up to the peak's label keeps it frozen");
            press(on_label, none);
            dragTo(on_label + juce::Point<float>(0.f, gy(-5.f) - gy(0.f)), none);
            release();
            shoot();
            const auto made = band(model_.selected);
            check(model_.bands.size() == count + 1 && near(made.freq, 2500.f, 90.f) && near(made.gain, -5.f, .2f) && made.type == 0 && grab_ == kGrabOff,
                  "dragging the marked peak makes a bell at its frequency that follows the drag (" + juce::String(made.freq, 0) + " Hz, " + juce::String(made.gain, 1) + " dB)");
            model_.removeBand(model_.selected);
            selectOnly(zlp::kBandNum);
            clock_ += 2.0;
            post_.db = peak(26.f);
            shoot();
            pointerAt(tip);
            for (int i = 0; i < 16; ++i) grabTick(.1);
            const auto frozen = grab_ == kGrabAuto;
            press({fx(300.f), screen_.getY() + 120.f}, none); // a click away from the frozen line lets it go and adds nothing
            release();
            check(frozen && grab_ == kGrabOff && model_.bands.size() == count, "a click away from the frozen spectrum lets it go without adding a band (" + juce::String(frozen ? 1 : 0)
                  + " " + juce::String(grab_) + " " + juce::String(static_cast<int>(model_.bands.size())) + "/" + juce::String(static_cast<int>(count)) + ")");
            for (const auto clash_on : {true, false}) { // the same with Clash and Suggest switched on: nothing of theirs is in the way
                if (clash_on) { clash_id_ = 9999; has_clash_ = true; clash_fed_ = true; setSuggest(kSuggestLive); }
                else { clash_fed_ = false; setClash(0, {}); setSuggest(kSuggestOff); }
                grab_ = kGrabOff;
                rest_s_ = 0.0;
                clock_ += 2.0;
                post_.db = peak(26.f);
                shoot();
                pointerAt({-1.f, -1.f});
                pointerAt(tip);
                for (int i = 0; i < 16; ++i) grabTick(.1);
                check(grab_ == kGrabAuto, juce::String("the spectrum can be grabbed with Clash and Suggest ") + (clash_on ? "on" : "off"));
            }
            grab_ = kGrabOff;
            pointerAt({-1.f, -1.f});
            for (auto& v : post_.db) v = -140.f;
            shoot();
        }

        probe("12 fix batch");
        {   // 13. phase per band, in Instrument: a chip on every module, a row in the band panel, and what they come to
            while (!model_.bands.empty()) { model_.removeBand(model_.bands.front().idx); model_.refresh(); }
            setSkin(1);
            model_.setGlobal(zlp::PFilterStructure::kID, 0.f);
            const auto a = model_.addBand(300.f, 6.f, 0);
            const auto b = model_.addBand(3000.f, -4.f, 0);
            const auto ai = static_cast<int>(a), bi = static_cast<int>(b);
            const auto engine = [&](const size_t idx) { // let the engine take the settings in, then ask it
                for (int i = 0; i < 3; ++i) probe("13 phase");
                model_.refresh();
                return p_.getController().phaseInUse(idx);
            };
            selectOnly(a);
            shoot();
            check(has(kModPhase, ai) && has(kModPhase, bi) && has(kPhase, 0) && has(kPhase, 1) && has(kPhase, 2) && band(a).phase == zlp::kPhaseFollow,
                  "Instrument: every module has a phase chip and the band panel a PHASE row; a new band follows the mode");
            check(model_.phaseOf(band(a)) == Model::kMinimumPhase && !model_.anyLinear() && engine(a) == 0, "in Minimum Phase mode a band that follows is minimum phase: no pre-ring to show");
            const auto readout = [&] { // PRE-RING and LATENCY as the band panel prints them, once the engine and the host have the change
                for (int i = 0; i < 3; ++i) engine(a);
                p_.getController().flushLatency();
                return std::pair{preRingText(), latencyText()};
            };
            const auto none_linear = readout();
            click(kModPhase, ai);
            shoot();
            check(band(a).phase == zlp::kPhaseLinear && model_.phaseOf(band(a)) == Model::kLinearPhase && model_.phaseOf(band(b)) == Model::kMinimumPhase
                  && model_.anyLinear() && engine(a) == 1 && engine(b) == 0,
                  "a click on the chip makes that band linear phase and leaves the others minimum (the engine agrees), and the panel now has pre-ring to show");
            const auto one_linear = readout();
            click(kModPhase, ai);
            shoot();
            const auto second = band(a).phase;
            click(kModPhase, ai);
            shoot();
            check(second == zlp::kPhaseMinimum && band(a).phase == zlp::kPhaseFollow, "the next clicks hold it minimum, then let it follow the mode again");
            click(kPhase, 1);
            shoot();
            const auto row_linear = band(a).phase;
            click(kPhase, 2);
            shoot();
            const auto row_minimum = band(a).phase;
            click(kPhase, 0);
            shoot();
            check(row_linear == zlp::kPhaseLinear && row_minimum == zlp::kPhaseMinimum && band(a).phase == zlp::kPhaseFollow, "the PHASE row sets Auto, Linear and Minimum for the selected band");
            // in Linear Phase mode the first click is the other way round, and a held Minimum band leaves nothing linear but the latency stays
            click(kMode, 1);
            shoot();
            const auto follows_linear = model_.phaseOf(band(a)) == Model::kLinearPhase && engine(a) == 1;
            click(kModPhase, ai);
            click(kModPhase, bi);
            shoot();
            check(follows_linear && band(a).phase == zlp::kPhaseMinimum && band(b).phase == zlp::kPhaseMinimum && !model_.anyLinear() && engine(a) == 0 && engine(b) == 0
                  && model_.structure == 5,
                  "in Linear Phase mode a band follows as linear, a click holds it minimum, and with every band minimum there is no pre-ring left to show");
            const auto held_minimum = readout();
            check(none_linear == std::pair{juce::String("none"), juce::String("0 ms")} && one_linear.first == one_linear.second && one_linear.second != "0 ms"
                  && held_minimum.first == "none" && held_minimum.second == one_linear.second,
                  "the band panel's PRE-RING and LATENCY follow the linear bands only: " + none_linear.first + " and " + none_linear.second + " with none, " + one_linear.first + " and "
                  + one_linear.second + " with one Linear band beside a minimum one, " + held_minimum.first + " and " + held_minimum.second + " in Linear Phase mode with every band held minimum");
            // a dynamic band is always minimum phase: no chip, and the row is only there to say so
            click(kMode, 0);
            selectOnly(b);
            setPhase(b, zlp::kPhaseFollow);
            setPhase(a, zlp::kPhaseFollow);
            shoot();
            click(kModDyn, bi);
            selectOnly(b);
            shoot();
            const auto chip_gone = !has(kModPhase, bi) && has(kModPhase, ai) && has(kPhase, -1) && !has(kPhase, 1);
            click(kPhase, -1);
            setPhase(b, zlp::kPhaseLinear);
            shoot();
            check(chip_gone && band(b).phase == zlp::kPhaseFollow && model_.phaseOf(band(b)) == Model::kMinimumPhase && engine(b) == 0,
                  "a dynamic band has no phase chip, its PHASE row cannot be set, and it stays minimum phase");
            {   // a dynamic band asked to be Linear (as a session or automation could) brings no pre-ring and no latency
                model_.setOnce(zlp::PBandPhase::kID, b, static_cast<float>(zlp::kPhaseLinear));
                const auto dynamic_linear = readout();
                model_.setOnce(zlp::PBandPhase::kID, b, static_cast<float>(zlp::kPhaseFollow));
                check(dynamic_linear == std::pair{juce::String("none"), juce::String("0 ms")}, "a dynamic band set to Linear behind the interface's back leaves PRE-RING at none and LATENCY at 0 ms");
            }
            press(spot(kModDyn, bi) + juce::Point<float>(30.f, 0.f), none); // the chevron end: the rest of the chip is the range
            release();
            shoot();
            check(!band(b).dynamic && has(kModPhase, bi) && has(kPhase, 1), "made static again, the band has its phase chip and row back");
            // what the interface says a band does is what the engine does: every structure, every choice, dynamic or not, a bell and a cut
            int wrong = 0, cases = 0;
            juce::String first_wrong;
            for (int structure = 0; structure < 6; ++structure) {
                for (int phase = 0; phase < 3; ++phase) {
                    for (const bool dynamic : {false, true}) {
                        for (const int type : {0, 2}) {
                            model_.setGlobal(zlp::PFilterStructure::kID, static_cast<float>(structure));
                            model_.setOnce(zlp::PFilterType::kID, a, static_cast<float>(type));
                            model_.setOnce(zlp::PBandPhase::kID, a, static_cast<float>(phase));
                            model_.setOnce(zlp::PDynamicON::kID, a, dynamic ? 1.f : 0.f);
                            const auto does = engine(a);
                            const auto says = static_cast<int>(model_.phaseOf(band(a)));
                            ++cases;
                            if (does != says && wrong++ == 0) {
                                first_wrong = "structure " + juce::String(structure) + ", choice " + juce::String(phase) + (dynamic ? ", dynamic" : "") + ", type " + juce::String(type)
                                              + ": engine " + juce::String(does) + ", interface " + juce::String(says);
                            }
                        }
                    }
                }
            }
            check(wrong == 0, "the phase the interface shows is the phase the engine runs, in " + juce::String(cases) + " combinations" + (wrong > 0 ? " (" + juce::String(wrong) + " wrong, first: " + first_wrong + ")" : juce::String()));
            model_.setGlobal(zlp::PFilterStructure::kID, 0.f);
            while (!model_.bands.empty()) { model_.removeBand(model_.bands.front().idx); model_.refresh(); }
            setSkin(0);
            shoot();
        }
        probe("13 phase per band");

        {   // 14. pre-beta review fixes (app/CODE_REVIEW_2026-11-25.md)
            while (!model_.bands.empty()) { model_.removeBand(model_.bands.front().idx); model_.refresh(); }
            setSkin(0);
            shoot();
            const auto dynamicBand = [&](const float freq) {
                const auto b = model_.addBand(freq, 0.f, 0);
                model_.begin(zlp::PTargetGain::kID, b);
                model_.setRange(b, -3.f);
                model_.end(zlp::PTargetGain::kID, b);
                model_.refresh();
                return b;
            };
            // review 11: a new band does not inherit slope, timing or detector settings from the slot's earlier band
            {
                const auto old = dynamicBand(2000.f);
                model_.setOnce(zlp::POrder::kID, old, 6.f);
                model_.setOnce(zlp::PAttack::kID, old, 5.f);
                model_.setOnce(zlp::PRelease::kID, old, 2000.f);
                model_.setOnce(zlp::PSideLink::kID, old, 0.f);
                model_.setOnce(zlp::PSideFreq::kID, old, 300.f);
                model_.removeBand(old);
                const auto cut = model_.addBand(25.f, 0.f, 4);
                const auto bell = model_.addBand(1000.f, 0.f, 0);
                model_.refresh();
                const auto defaultOf = [&](const char* id) { auto* q = model_.param(id, cut); return q->convertFrom0to1(q->getDefaultValue()); };
                check(cut == old && band(cut).order == 2 && band(bell).order == zlp::POrder::kDefaultI && near(band(cut).attack, defaultOf(zlp::PAttack::kID), .01f)
                      && near(band(cut).release, defaultOf(zlp::PRelease::kID), .01f) && near(model_.raw(zlp::PSideFreq::kID, cut), defaultOf(zlp::PSideFreq::kID), .01f)
                      && near(model_.raw(zlp::PSideLink::kID, cut), defaultOf(zlp::PSideLink::kID), .01f),
                      "a band in a reused slot starts fresh: slope " + juce::String(band(cut).slopeDb()) + " dB/oct for a cut, attack " + juce::String(band(cut).attack, 0)
                      + " ms, release " + juce::String(band(cut).release, 0) + " ms, detector at " + juce::String(model_.raw(zlp::PSideFreq::kID, cut), 0) + " Hz");
                model_.removeBand(cut);
                model_.removeBand(bell);
                model_.refresh();
            }
            // review 12: a cut made from the interface is the flat (Butterworth) one: -3 dB at its frequency, the same as a Q 1 bell switched to a cut
            {
                shoot();
                doubleClick({fx(25.f), gy(0.f)});
                model_.refresh();
                const auto cut = model_.selected;
                const auto made = band(cut);
                const auto bell = model_.addBand(made.freq, 0.f, 0);
                model_.setOnce(zlp::PFilterType::kID, bell, 4.f);
                model_.setOnce(zlp::POrder::kID, bell, static_cast<float>(made.order));
                model_.refresh();
                std::vector<float> w{2.f * juce::MathConstants<float>::pi * made.freq / static_cast<float>(model_.sample_rate)}, a(1), b(1);
                model_.response(made, w, a);
                model_.response(band(bell), w, b);
                check(made.type == 4 && near(made.q, 1.f, .001f) && near(a[0], -3.01f, .1f) && near(a[0], b[0], .01f),
                      "a Low Cut from a click is flat: Q " + juce::String(made.q, 2) + ", " + juce::String(a[0], 2) + " dB at its frequency (a switched Q 1 bell: " + juce::String(b[0], 2) + " dB)");
                model_.removeBand(cut);
                model_.removeBand(bell);
                model_.refresh();
            }
            // review 4: a dynamic range dragged through 0 dB keeps the band's own threshold and detector
            {
                const auto d = dynamicBand(1500.f);
                model_.setOnce(zlp::PDynamicLearn::kID, d, 0.f);
                model_.setOnce(zlp::PThreshold::kID, d, -25.f);
                model_.setOnce(zlp::PSideLink::kID, d, 0.f);
                model_.setOnce(zlp::PSideFreq::kID, d, 300.f);
                for (const auto r : {-2.f, -1.f, 0.f, 1.f, 2.f}) applyValue(kDockDyn, d, r);
                model_.refresh();
                check(band(d).dynamic && near(band(d).range(), 2.f, .01f) && model_.raw(zlp::PDynamicLearn::kID, d) < .5f && near(band(d).threshold, -25.f, .01f)
                      && model_.raw(zlp::PSideLink::kID, d) < .5f && near(model_.raw(zlp::PSideFreq::kID, d), 300.f, .01f),
                      "a range dragged from -3 to +2 dB through 0 keeps the threshold (" + juce::String(band(d).threshold, 1) + " dB), Auto off and the detector at "
                      + juce::String(model_.raw(zlp::PSideFreq::kID, d), 0) + " Hz");
                setSkin(1);
                shoot();
                { // the chip's arrow end: its left part is the range, which drags
                    const auto r = rectOf(kModDyn, static_cast<int>(d));
                    press({r.getRight() - 6.f, r.getCentreY()}, {});
                    release();
                    shoot();
                }
                check(!band(d).dynamic, "the DYN switch still makes the band static");
                setSkin(0);
                model_.removeBand(d);
                model_.refresh();
                shoot();
            }
            // review 3: a number box that is opened and left (Return, or a click elsewhere) changes nothing
            {
                const auto d = dynamicBand(3000.f);
                model_.setOnce(zlp::PSideLink::kID, d, 0.f);
                model_.setOnce(zlp::PSideFreq::kID, d, 2000.f);
                model_.setOnce(zlp::PQ::kID, d, .707f);
                model_.setGlobal(zlp::POutputPan::kID, -30.f);
                model_.refresh();
                selectOnly(d);
                fine_open_ = true;
                shoot();
                juce::String changed;
                const auto box = [&](const Zone kind, const int index, const juce::String& name, const std::function<float()>& read) {
                    const auto before = read();
                    beginEdit(kind, kind == kPar ? static_cast<size_t>(index) : d, {100.f, 100.f, 80.f, 22.f});
                    commitEdit(true);
                    if (read() != before) changed << name << " " << juce::String(before, 3) << " to " << juce::String(read(), 3) << "; ";
                };
                box(kDockFreq, 0, "frequency", [&] { return model_.raw(zlp::PFreq::kID, d); });
                box(kDockGain, 0, "gain", [&] { return model_.raw(zlp::PGain::kID, d); });
                box(kDockQ, 0, "Q", [&] { return model_.raw(zlp::PQ::kID, d); });
                box(kDockDyn, 0, "range", [&] { return model_.raw(zlp::PTargetGain::kID, d); });
                box(kOutGain, 0, "output", [&] { return model_.global(zlp::POutputGain::kID); });
                for (const auto p : {kParKnee, kParRmsLen, kParRmsMix, kParSmooth, kParSideFreq, kParSideQ, kParDensity})
                    box(kPar, parIndex(p, d), "row " + juce::String(static_cast<int>(p)), [&, p] { return parParam(parIndex(p, d))->getValue(); });
                for (const auto p : {kParLookahead, kParPan})
                    box(kPar, parIndex(p, kGlobalBand), "row " + juce::String(static_cast<int>(p)), [&, p] { return parParam(parIndex(p, kGlobalBand))->getValue(); });
                check(changed.isEmpty(), "every number box opened and left untouched keeps its value" + (changed.isEmpty() ? juce::String() : " (changed: " + changed + ")"));
                beginEdit(kPar, static_cast<size_t>(parIndex(kParSideFreq, d)), {100.f, 100.f, 80.f, 22.f});
                if (edit_ != nullptr) edit_->setText("1.5k", false);
                commitEdit(true);
                const auto typed = model_.raw(zlp::PSideFreq::kID, d);
                beginEdit(kPar, static_cast<size_t>(parIndex(kParPan, kGlobalBand)), {100.f, 100.f, 80.f, 22.f});
                if (edit_ != nullptr) edit_->setText("L 20", false);
                commitEdit(true);
                check(near(typed, 1500.f, .5f) && near(model_.global(zlp::POutputPan::kID), -20.f, .01f),
                      "typing still works: detector " + juce::String(typed, 0) + " Hz, pan " + parText(parIndex(kParPan, kGlobalBand)));
                model_.setGlobal(zlp::POutputPan::kID, 0.f);
                fine_open_ = false;
                model_.removeBand(d);
                model_.refresh();
                shoot();
            }
            // review 1: undo stays inside the snapshot you are in, and a preset load is a step of its own
            {
                p_.selectSnapshot(0);
                historyTick();
                const auto edit = [&](const float freq) { model_.addBand(freq, 3.f, 0); touched("Band added"); historyTick(); };
                edit(200.f);
                click(kAB, 1); // B starts as a copy of A
                edit(400.f);
                edit(800.f);   // B: 3 bands
                click(kAB, 0);
                edit(1600.f);  // A: 2 bands, its newest step
                click(kAB, 1);
                model_.refresh();
                const auto in_b = model_.bands.size();
                historyJump(history_at_ - 1);
                model_.refresh();
                const auto after_undo = model_.bands.size();
                click(kAB, 0);
                model_.refresh();
                const auto in_a = model_.bands.size();
                check(in_b == 3 && after_undo == 2 && in_a == 2, "Cmd-Z after switching to B undoes B's own last step (" + juce::String(static_cast<int>(in_b)) + " bands, then "
                      + juce::String(static_cast<int>(after_undo)) + "; A keeps " + juce::String(static_cast<int>(in_a)) + ")");
                const auto base = model_.bands.size();
                const auto file = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("ont-eq-uitest-preset.onteq");
                {
                    juce::MemoryBlock four;
                    edit(1600.f);
                    edit(3200.f);
                    edit(6400.f);
                    p_.getEQState(four);
                    file.replaceWithData(four.getData(), four.getSize());
                    for (int i = 0; i < 3; ++i) historyJump(history_at_ - 1);
                    historyTick();
                }
                loadPreset(file);
                historyTick();
                model_.refresh();
                const auto loaded = model_.bands.size();
                edit(12000.f);
                historyJump(history_at_ - 1);
                model_.refresh();
                const auto back_to_preset = model_.bands.size();
                historyJump(history_at_ - 1);
                model_.refresh();
                const auto before_preset = model_.bands.size();
                historyJump(history_at_ + 1);
                model_.refresh();
                check(loaded == base + 3 && back_to_preset == base + 3 && before_preset == base && model_.bands.size() == base + 3,
                      "a preset load is a step: undo after an edit gives the preset as loaded (" + juce::String(static_cast<int>(back_to_preset)) + " bands), undo again the state before ("
                      + juce::String(static_cast<int>(before_preset)) + "), redo the preset again");
                file.deleteFile();
                while (!model_.bands.empty()) { model_.removeBand(model_.bands.front().idx); model_.refresh(); }
                historyTick();
            }
        }
        probe("14 review fixes");
        check(!probe_bad, "the engine's output stayed a number through every part of this test");

        std::printf("uitest: %d check(s), %d failure(s)\n", checks, failures);
        return failures;
    }
}
