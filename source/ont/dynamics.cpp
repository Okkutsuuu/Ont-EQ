// Ont-EQ editor: everything that shows dynamics happening. The live position of each dynamic band,
// the range handle on the graph, the threshold bar, attack / release shapes, and the option
// buttons with their lights.
// Part of a derivative of ZLEqualizer (AGPLv3).

#include "editor.hpp"

namespace ont {
    namespace {
        const juce::Colour kLed = rgb(0x00E676);
        constexpr float kThreshFloor = -80.f; // left end of every threshold bar, in dB
    }

    // one slow breath a second; still in Instrument's Ear version
    float Editor::pulse() const {
        if (!visual()) return 1.f;
        return .62f + .38f * static_cast<float>(std::sin(clock_ / 1.2 * juce::MathConstants<double>::twoPi));
    }

    // with the automatic threshold the parameter is an offset from the level the plugin learned
    float Editor::thresholdAbs(const Band& b) const {
        const auto learn = model_.raw(zlp::PDynamicLearn::kID, b.idx) > .5f;
        if (learn && spectral(b)) return p_.getController().getSpectralStage().threshold(b.idx);
        // (the engine reads -40 on the parameter as "exactly the learned level")
        return learn ? b.threshold + 40.f + static_cast<float>(p_.getController().getLearnedThreshold(b.idx)) : b.threshold;
    }

    // 0 = resting at its own gain, 1 = pushed all the way to the end of its range
    float Editor::activity(const Band& b) const {
        const auto range = b.range();
        if (!b.dynamic || std::abs(range) < .05f) return 0.f;
        if (spectral(b)) return juce::jlimit(0.f, 1.f, p_.getController().getSpectralStage().depth(b.idx)); // its strongest frequency
        return juce::jlimit(0.f, 1.f, (live_gain_[b.idx] - b.gain) / range);
    }

    void Editor::liveTick(const double dt) {
        // time constants, not per-frame fractions: the same movement at 30, 60 or 120 frames a second
        const auto ease = static_cast<float>(1.0 - std::exp(-dt / .056));
        const auto side_up = static_cast<float>(1.0 - std::exp(-dt / .036)), side_down = static_cast<float>(1.0 - std::exp(-dt / .17));
        const auto scale = model_.global(zlp::PGainScale::kID) / 100.f;
        for (const auto& b : model_.bands) {
            auto now = b.gain;
            if (b.dynamic && b.hasGain() && b.on()) {
                // the engine reports the gain it is applying, after the global gain scale
                const auto applied = static_cast<float>(p_.getController().getCurrentGain(b.idx));
                now = std::abs(scale) > .01f ? applied / scale : b.gain;
                const auto lo = std::min(b.gain, b.target), hi = std::max(b.gain, b.target);
                now = std::isfinite(now) ? juce::jlimit(lo, hi, now) : b.gain;
            }
            // eased so the eye can follow it: quick to move, never jumpy
            live_gain_[b.idx] += (now - live_gain_[b.idx]) * ease;
            const auto side = !b.dynamic ? -120.f
                              : juce::jlimit(-120.f, 6.f, spectral(b) ? p_.getController().getSpectralStage().level(b.idx) : static_cast<float>(p_.getController().getSideLoudness(b.idx)));
            if (!std::isfinite(live_side_[b.idx])) live_side_[b.idx] = -120.f;
            live_side_[b.idx] += (side - live_side_[b.idx]) * (side > live_side_[b.idx] ? side_up : side_down);
        }
    }

    // ================================================================================ on the graph
    // the stem under a dynamic node: the range it may travel, where it is now, and a handle at the end
    void Editor::paintNodeDynamics(juce::Graphics& g, const Band& b, const float x, const float y, const bool selected) {
        if (!b.hasGain()) return;
        const auto rd = rangeDb();
        const auto k = b.type == 1 || b.type == 3 ? .5f : 1.f; // shelves sit at half their gain
        const auto bi = static_cast<int>(b.idx);
        const auto col = bandColour(b.idx, b.on() ? 1.f : .4f);
        if (!b.dynamic) {
            if (!selected) return; // a small grip under the selected node: pull it to make the band dynamic
            const auto hot = hovering(kRangeHandle, bi);
            g.setColour(col.withAlpha(hot ? .9f : .4f));
            g.fillRect(x - .5f, y + 9.f, 1.f, 7.f);
            g.drawEllipse(juce::Rectangle<float>(6.f, 6.f).withCentre({x, y + 19.f}), 1.2f);
            zone(juce::Rectangle<float>(16.f, 14.f).withCentre({x, y + 19.f}), kRangeHandle, bi);
            return;
        }
        const auto end = gy(juce::jlimit(-rd, rd, b.target * k));
        const auto dir = end >= y ? 1.f : -1.f;
        const auto handle_y = std::abs(end - y) < 16.f ? y + dir * 16.f : end; // never hides behind its node
        g.setColour(col.withAlpha(.3f));
        g.fillRect(x - .5f, std::min(y, handle_y), 1.f, std::abs(handle_y - y));
        if (visual()) {
            const auto now = y + (handle_y - y) * activity(b);
            g.setColour(col);
            g.fillRoundedRectangle(x - 1.5f, std::min(y, now), 3.f, std::abs(now - y), 1.5f);
            g.setColour(tint(col, .5f));
            g.fillEllipse(juce::Rectangle<float>(6.f, 6.f).withCentre({x, now}));
        }
        const auto hot = hovering(kRangeHandle, bi);
        g.setColour(rgb(0x090a0c));
        g.fillEllipse(juce::Rectangle<float>(10.f, 10.f).withCentre({x, handle_y}));
        g.setColour(hot ? tint(col, .4f) : col);
        g.drawEllipse(juce::Rectangle<float>(hot ? 9.f : 7.f, hot ? 9.f : 7.f).withCentre({x, handle_y}), 1.6f);
        zone(juce::Rectangle<float>(18.f, 16.f).withCentre({x, handle_y}), kRangeHandle, bi);
    }

    // ================================================================================ controls
    // live side-chain level against the threshold: the marker is the threshold, the fill is the music
    void Editor::threshBar(juce::Graphics& g, const juce::Rectangle<float> r, const Band& b) {
        const auto col = bandColour(b.idx);
        const auto at = [r](const float db) { return r.getX() + r.getWidth() * juce::jlimit(0.f, 1.f, (db - kThreshFloor) / -kThreshFloor); };
        g.setColour(juce::Colours::black.withAlpha(.45f));
        g.fillRoundedRectangle(r, r.getHeight() * .5f);
        const auto th = at(thresholdAbs(b));
        if (visual()) {
            const auto level = at(live_side_[b.idx]);
            if (level > r.getX() + 1.f) {
                g.setColour(kLed.withAlpha(.75f)); // green below the threshold: nothing happens yet
                g.fillRoundedRectangle(r.withRight(std::min(level, th)), r.getHeight() * .5f);
                if (level > th) { // amber to red above it: this is the part the band reacts to
                    g.setGradientFill(juce::ColourGradient(rgb(0xFFC400), th, 0.f, rgb(0xFF5252), std::max(th + 30.f, r.getRight()), 0.f, false));
                    g.fillRect(juce::Rectangle<float>(th, r.getY(), level - th, r.getHeight()));
                }
            }
        }
        const auto hot = hovering(kThreshBar, static_cast<int>(b.idx));
        juce::ignoreUnused(col); // the marker is a fader cap you grab
        g.setColour(juce::Colours::black.withAlpha(.5f));
        g.fillRoundedRectangle(th - 3.f, r.getY() - 3.f, 6.f, r.getHeight() + 8.f, 2.f);
        g.setColour(hot ? juce::Colours::white : rgb(0xd7d8dc));
        g.fillRoundedRectangle(th - 2.5f, r.getY() - 4.f, 5.f, r.getHeight() + 8.f, 2.f);
        g.setColour(rgb(0x1a1b1f));
        g.fillRect(th - .5f, r.getY() - 1.f, 1.f, r.getHeight() + 2.f);
    }

    // attack and release drawn as what they are: how fast the band gets there, how slowly it lets go
    void Editor::envGlyph(juce::Graphics& g, const juce::Rectangle<float> r, const Band& b, const bool attack) {
        const auto ms = attack ? b.attack : b.release;
        const auto reach = juce::jlimit(.06f, 1.f, std::log(1.f + ms) / std::log(attack ? 1001.f : 5001.f));
        const auto knee = r.getX() + r.getWidth() * reach;
        juce::Path line;
        if (attack) {
            line.startNewSubPath(r.getX(), r.getBottom());
            line.quadraticTo(r.getX() + (knee - r.getX()) * .55f, r.getY(), knee, r.getY());
            line.lineTo(r.getRight(), r.getY());
        } else {
            line.startNewSubPath(r.getX(), r.getY());
            line.quadraticTo(r.getX() + (knee - r.getX()) * .35f, r.getBottom(), knee, r.getBottom());
            line.lineTo(r.getRight(), r.getBottom());
        }
        auto fill = line;
        fill.lineTo(r.getRight(), r.getBottom());
        fill.lineTo(r.getX(), r.getBottom());
        fill.closeSubPath();
        const auto col = bandColour(b.idx);
        g.setColour(col.withAlpha(.10f + .35f * activity(b)));
        g.fillPath(fill);
        g.setColour(col.withAlpha(.85f));
        g.strokePath(line, juce::PathStrokeType(1.2f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
    }

    // a real button with a light in it: dark when off, green and breathing when on
    // `enabled` false: the option does nothing here (it stays hoverable, for its tip), drawn quieter and never lit
    void Editor::ledButton(juce::Graphics& g, const juce::Rectangle<float> r, const juce::String& name, const bool on, const Zone z, const int index, const bool enabled) {
        const auto hot = enabled && hovering(z, index);
        g.setColour(on ? kLed.withAlpha(hot ? .20f : .13f) : white(hot ? .09f : .045f));
        g.fillRoundedRectangle(r, 6.f);
        if (on) {
            g.setColour(kLed.withAlpha(.45f));
            g.drawRoundedRectangle(r.reduced(.5f), 6.f, 1.f);
        }
        const auto lx = r.getX() + 10.f, ly = r.getCentreY();
        if (on) {
            const auto p = pulse();
            g.setColour(kLed.withAlpha(.25f * p));
            g.fillEllipse(juce::Rectangle<float>(13.f, 13.f).withCentre({lx, ly}));
            g.setColour(kLed.interpolatedWith(juce::Colours::white, .35f * p));
            g.fillEllipse(juce::Rectangle<float>(6.f, 6.f).withCentre({lx, ly}));
            leds_[region_] = true;
        } else {
            g.setColour(juce::Colours::black.withAlpha(.5f));
            g.fillEllipse(juce::Rectangle<float>(6.f, 6.f).withCentre({lx, ly}));
            g.setColour(white(.12f));
            g.drawEllipse(juce::Rectangle<float>(6.f, 6.f).withCentre({lx, ly}), 1.f);
        }
        text(g, name, r.getX() + 20.f, r.getCentreY() + 3.f, uiFont(8.5f, "Semibold").withExtraKerningFactor(.07f), on ? rgb(0xeafff3) : rgb(!enabled ? 0x4b4d54 : hot ? 0xb9bbc1 : 0x7b7e86));
        zone(r, z, index);
    }

    // the four whole-plugin switches. cell_w = 0 sizes each button to its label (Aurora's strip)
    void Editor::paintOptions(juce::Graphics& g, const float x, const float y, const float cell_w, const int columns) {
        const auto character = static_cast<int>(std::round(model_.global(zlp::PCharacter::kID)));
        const juce::String names[4] = {"AUTO GAIN", "GAIN-Q", "INVERT", character == 1 ? "SUBTLE" : character == 2 ? "WARM" : "CLEAN"};
        const bool on[4] = {model_.global(zlp::PAutoGain::kID) > .5f, model_.global(zlp::PGainQInteraction::kID) > .5f,
                            model_.global(zlp::PPhaseFlip::kID) > .5f, character != 0};
        const auto f = uiFont(8.5f, "Semibold").withExtraKerningFactor(.07f);
        float cx = x;
        for (int i = 0; i < 4; ++i) {
            const auto w = cell_w > 0.f ? cell_w : std::ceil(textWidth(f, names[i])) + 30.f;
            const juce::Rectangle<float> r{cell_w > 0.f ? x + static_cast<float>(i % columns) * (cell_w + 6.f) : cx, y + static_cast<float>(i / columns) * 26.f, w, 20.f};
            ledButton(g, r, names[i], on[i], kOpt, i);
            cx += w + 6.f;
        }
    }

    void Editor::toggleOption(const int index) {
        const auto flip = [this](const char* id) { model_.setGlobal(id, model_.global(id) > .5f ? 0.f : 1.f); };
        if (index == 0) flip(zlp::PAutoGain::kID);
        if (index == 1) flip(zlp::PGainQInteraction::kID);
        if (index == 2) flip(zlp::PPhaseFlip::kID);
        if (index == 3) model_.setGlobal(zlp::PCharacter::kID, static_cast<float>((static_cast<int>(std::round(model_.global(zlp::PCharacter::kID))) + 1) % 3));
    }

    // 0 automatic threshold, 1 listen to the external side-chain input (one switch for the whole plugin), 2 spectral
    void Editor::toggleBandOption(const size_t band, const int option) {
        if (model_.find(band) == nullptr) return;
        if (option == 2 && !zlp::spectralShape(model_.find(band)->type)) return; // SPECTRAL has no weight for this shape
        if (option == 1) model_.setGlobal(zlp::PExtSide::kID, model_.global(zlp::PExtSide::kID) > .5f ? 0.f : 1.f);
        if (option == 5) { // hear what the band listens to
            if (solo_side_ && solo_band_ == band) setSolo(zlp::kBandNum);
            else setSoloSide(band);
        }
        const auto* id = option == 0 ? zlp::PDynamicLearn::kID : option == 2 ? zlp::PSpectralON::kID : option == 3 ? zlp::PSideLink::kID : option == 4 ? zlp::PSideSwap::kID : nullptr;
        if (id != nullptr) model_.setOnce(id, band, model_.raw(id, band) > .5f ? 0.f : 1.f);
    }

    // Aurora: when the selected band is dynamic, a slim tray rides on the dock with everything dynamics
    void Editor::paintTray(juce::Graphics& g, const Band& b, const float cx, const float dock_y, const float dock_h, const float lift) {
        const float w = 724.f, h = 32.f;
        const float x = cx - w * .5f, y = dock_top_ ? dock_y + dock_h + 6.f : dock_y - lift - h - 6.f;
        const auto col = bandColour(b.idx);
        const auto bi = static_cast<int>(b.idx);
        tray_rect_ = {x - 2.f, y - 2.f, w + 4.f, h + 6.f};
        g.setColour(juce::Colours::black.withAlpha(.35f));
        g.fillRoundedRectangle(x, y + 3.f, w, h, 16.f);
        g.setGradientFill(juce::ColourGradient(rgb(0x272a31), 0.f, y, rgb(0x191a1e), 0.f, y + h, false));
        g.fillRoundedRectangle(x, y, w, h, 16.f);
        g.setGradientFill(juce::ColourGradient(col.withAlpha(.45f), 0.f, y, juce::Colours::black.withAlpha(.4f), 0.f, y + h, false));
        g.drawRoundedRectangle(x + .5f, y + .5f, w - 1.f, h - 1.f, 16.f, 1.f);
        zone({x, y, w, h}, kNone);

        float tx = x + 12.f;
        const auto f = uiFont(8.5f, "Semibold").withExtraKerningFactor(.07f);
        const juce::String names[3] = {"AUTO", "EXT SC", "SPECTRAL"};
        const auto spectral_here = zlp::spectralShape(b.type); // bells and shelves; on other shapes SPECTRAL does nothing
        const bool on[3] = {model_.raw(zlp::PDynamicLearn::kID, b.idx) > .5f, model_.global(zlp::PExtSide::kID) > .5f,
                            spectral_here && model_.raw(zlp::PSpectralON::kID, b.idx) > .5f};
        for (int i = 0; i < 3; ++i) {
            const auto bw = std::ceil(textWidth(f, names[i])) + 30.f;
            ledButton(g, {tx, y + 6.f, bw, 20.f}, names[i], on[i], kBandOpt, bi * 8 + i, i != 2 || spectral_here);
            tx += bw + 6.f;
        }
        tx += 10.f;
        const auto my = y + h * .5f;
        label(g, "THRESH", tx, my + 3.f, rgb(0x6b6e76), juce::Justification::left, 7.5f);
        const juce::Rectangle<float> bar{tx + 42.f, my - 3.f, 150.f, 6.f};
        threshBar(g, bar, b);
        zone(bar.expanded(2.f, 9.f), kThreshBar, bi);
        text(g, signedDb(thresholdAbs(b), 1), bar.getRight() + 44.f, my + 4.f, numFont(11.f, "Bold"), rgb(0xc3c5ca), juce::Justification::right);
        text(g, "dB", bar.getRight() + 46.f, my + 4.f, uiFont(8.f, "Semibold"), rgb(0x5d6068));
        tx = bar.getRight() + 68.f;
        const struct { const char* name; bool attack; Zone z; float value; } env[2] = {{"ATT", true, kTrayAtt, b.attack}, {"REL", false, kTrayRel, b.release}};
        for (const auto& e : env) {
            label(g, e.name, tx, my + 3.f, rgb(0x6b6e76), juce::Justification::left, 7.5f);
            envGlyph(g, {tx + 22.f, my - 5.f, 26.f, 10.f}, b, e.attack);
            text(g, juce::String(e.value, e.value < 10.f ? 1 : 0), tx + 54.f, my + 4.f, numFont(11.f, "Bold"), rgb(hovering(e.z, bi) ? 0xffffff : 0xc3c5ca));
            const auto vw = textWidth(numFont(11.f, "Bold"), juce::String(e.value, e.value < 10.f ? 1 : 0));
            text(g, "ms", tx + 56.f + vw, my + 4.f, uiFont(8.f, "Semibold"), rgb(0x5d6068));
            zone({tx - 2.f, y + 4.f, 96.f, h - 8.f}, e.z, bi);
            tx += 100.f;
        }
        // the rest of the dynamics (detector filter, knee, RMS, look-ahead) opens as two more rows
        icon(g, fine_open_ ? Icon::chevDown : Icon::chevRight, x + w - 20.f, my, 3.f, rgb(hovering(kFineToggle) ? 0xffffff : fine_open_ ? 0xc3c5ca : 0x6f7178));
        zone({x + w - 34.f, y + 3.f, 30.f, h - 6.f}, kFineToggle);
        if (fine_open_) paintFine(g, b, cx, y + (dock_top_ ? 38.f : -38.f), dock_top_ ? 38.f : -38.f);
    }
}
