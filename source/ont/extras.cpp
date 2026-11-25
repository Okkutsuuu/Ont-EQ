// Ont-EQ editor, the parts around the two skins: typed values, solo, menus, presets, versions,
// recall sheet, reference target, blind test and the help tips.
// Part of a derivative of ZLEqualizer (AGPLv3).

#include <juce_audio_formats/juce_audio_formats.h>

#include "editor.hpp"

namespace ont {
    // ================================================================================ typed values
    namespace {
        // the typing field: Tab moves on to the next value instead of leaving
        struct ValueBox final : juce::TextEditor {
            std::function<void(int)> onTab;

            bool keyPressed(const juce::KeyPress& key) override {
                if (key.isKeyCode(juce::KeyPress::tabKey) && onTab) {
                    onTab(key.getModifiers().isShiftDown() ? -1 : 1);
                    return true;
                }
                return juce::TextEditor::keyPressed(key);
            }
        };
    }

    void Editor::beginEdit(const Zone kind, const size_t band, const juce::Rectangle<float> area) {
        const auto* b = model_.find(band);
        const auto out = kind == kOutGain || kind == kPar; // not a band's four values: the band is not needed
        if (!out && (b == nullptr || (kind == kDockGain && !b->hasGain()))) return;
        auto box_field = std::make_unique<ValueBox>();
        box_field->onTab = [this](const int direction) { editNext(direction); };
        edit_ = std::move(box_field);
        edit_kind_ = kind;
        edit_band_ = band;
        if (!out) model_.selected = band;
        const auto scale = static_cast<float>(getWidth()) / kW;
        const auto note = kind == kModNote;
        const auto accent = out ? rgb(0xd7d8dc) : bandColour(band);
        edit_->setFont((note ? uiFont(10.f) : numFont(13.f, "Bold")).withHeight((note ? 10.f : 13.f) * scale));
        edit_->setJustification(note ? juce::Justification::centredLeft : juce::Justification::centred);
        edit_->setColour(juce::TextEditor::backgroundColourId, rgb(0x0c0d0f));
        edit_->setColour(juce::TextEditor::textColourId, rgb(0xf2f2f4));
        edit_->setColour(juce::TextEditor::highlightColourId, accent.withAlpha(.45f));
        edit_->setColour(juce::TextEditor::highlightedTextColourId, rgb(0xffffff));
        edit_->setColour(juce::TextEditor::outlineColourId, accent.withAlpha(.6f));
        edit_->setColour(juce::TextEditor::focusedOutlineColourId, accent);
        edit_->setColour(juce::CaretComponent::caretColourId, accent);
        // the box starts with the value as it reads, units included ("1.00 kHz", "L 30"): every one of these reads
        // back to the same value. (It used to start with the text up to the first space: "1.00 kHz" became "1.00",
        // read as 1 Hz.)
        edit_seed_ = kind == kPar ? parText(static_cast<int>(band))
                     : out ? juce::String(model_.global(zlp::POutputGain::kID), 1)
                     : note ? p_.ont_extra_.getProperty("note" + juce::String(static_cast<int>(band)), "").toString()
                     : kind == kDockFreq ? juce::String(b->freq, b->freq < 100.f ? 1 : 0)
                     : juce::String(valueOf(kind, *b), kind == kDockQ || kind == kDockGain ? 2 : 1);
        edit_->setText(edit_seed_, false);
        const auto box = note ? area : area.withSizeKeepingCentre(std::max(64.f, std::min(area.getWidth(), 110.f)), std::max(22.f, std::min(area.getHeight(), 24.f)));
        edit_->setBounds((box * scale).toNearestInt());
        edit_->onReturnKey = [this] { commitEdit(true); };
        edit_->onEscapeKey = [this] { commitEdit(false); };
        edit_->onFocusLost = [this] { commitEdit(true); };
        addAndMakeVisible(*edit_);
        edit_->grabKeyboardFocus();
        edit_->selectAll();
    }

    // Tab: frequency, gain, Q, and round again (a band without a gain skips it)
    void Editor::editNext(const int direction) {
        const auto band = edit_band_;
        const Zone order[3] = {kDockFreq, kDockGain, kDockQ}, modules[3] = {kModFreq, kModGain, kModQ};
        int at = -1;
        for (int i = 0; i < 3; ++i) if (order[i] == edit_kind_) at = i;
        commitEdit(true);
        const auto* b = model_.find(band);
        if (at < 0 || b == nullptr) return;
        for (int step = 0; step < 3; ++step) {
            at = (at + direction + 3) % 3;
            if (order[at] == kDockGain && !b->hasGain()) continue;
            const auto r = skin_ == 0 ? rectOf(order[at]) : rectOf(modules[at], static_cast<int>(band));
            if (r.isEmpty()) continue;
            beginEdit(order[at], band, r);
            return;
        }
    }

    void Editor::commitEdit(const bool keep) {
        if (edit_ == nullptr) return;
        const auto typed = edit_->getText().trim();
        const auto kind = edit_kind_;
        const auto band = edit_band_;
        // the editor may be the caller (focus lost, return key): let it go after this call returns
        juce::MessageManager::callAsync([old = std::shared_ptr<juce::TextEditor>(std::move(edit_))] {});
        edit_kind_ = kNone;
        if (!keep || (kind != kOutGain && kind != kPar && model_.find(band) == nullptr)) return;
        if (typed == edit_seed_.trim()) return; // opened and left as it was (Return, a click elsewhere): nothing changes
        touched();
        if (kind == kPar) {
            auto* q = parParam(static_cast<int>(band));
            auto v = static_cast<int>(band) / 32 == kParSideFreq ? parseNote(typed) : std::numeric_limits<float>::quiet_NaN();
            if (!std::isfinite(v)) v = parseValue(typed);
            if (static_cast<int>(band) / 32 == kParPan) { // "L 30", "R 12", "M 5", "S 40", "C", or a signed number
                const auto t = typed.trim().toUpperCase();
                if (t == "C") v = 0.f;
                else if (std::isfinite(v) && (t.startsWith("L") || t.startsWith("M"))) v = -std::abs(v);
                else if (std::isfinite(v) && (t.startsWith("R") || t.startsWith("S"))) v = std::abs(v);
            }
            if (typed.endsWith("%") && static_cast<int>(band) / 32 != kParRmsMix && static_cast<int>(band) / 32 != kParSmooth && static_cast<int>(band) / 32 != kParDensity && q != nullptr && std::isfinite(v)) v = q->convertFrom0to1(juce::jlimit(0.f, 1.f, v / 100.f));
            if (q != nullptr && std::isfinite(v)) {
                q->beginChangeGesture();
                q->setValueNotifyingHost(q->convertTo0to1(q->getNormalisableRange().snapToLegalValue(v)));
                q->endChangeGesture();
            }
        } else if (kind == kModNote) {
            p_.ont_extra_.setProperty("note" + juce::String(static_cast<int>(band)), typed, nullptr);
        } else {
            // "2.5k" and "-3 dB" as before; a frequency may be a note ("A4", "C#3+13"); a level may be a ratio
            // ("2x" = +6 dB); any value may be a share of its range ("50%")
            const auto level = kind == kDockGain || kind == kDockDyn || kind == kOutGain;
            auto* q = kind == kOutGain ? model_.globalParam(zlp::POutputGain::kID) : model_.param(idOf(kind), band);
            auto v = kind == kDockFreq ? parseNote(typed) : std::numeric_limits<float>::quiet_NaN();
            if (!std::isfinite(v)) v = parseValue(typed);
            if (typed.endsWithIgnoreCase("x") && level && std::isfinite(v) && v > 0.f) v = 20.f * std::log10(v);
            else if (typed.endsWith("%") && std::isfinite(v) && q != nullptr) v = kind == kDockDyn ? -30.f + 60.f * v / 100.f : q->convertFrom0to1(juce::jlimit(0.f, 1.f, v / 100.f));
            if (std::isfinite(v)) {
                if (kind == kOutGain) {
                    model_.setGlobal(zlp::POutputGain::kID, juce::jlimit(-30.f, 30.f, v));
                } else if (const auto* id = idOf(kind)) {
                    model_.begin(id, band);
                    applyValue(kind, band, v);
                    model_.end(id, band);
                }
            }
        }
        model_.refresh();
        invalidateAll();
    }

    // ================================================================================ solo, menus
    void Editor::setSolo(const size_t band) {
        solo_side_ = false;
        solo_band_ = model_.find(band) != nullptr ? band : zlp::kBandNum;
        p_.getController().setSoloWholeIdx(solo_band_ < zlp::kBandNum ? solo_band_ : 2 * zlp::kBandNum);
    }

    void Editor::showGearMenu() {
        juce::PopupMenu menu, size, phase, scale;
        for (int i = 0; i < zlp::PFilterStructure::kChoices.size(); ++i) phase.addItem(40 + i, zlp::PFilterStructure::kChoices[i], true, i == model_.structure);
        const auto scale_now = model_.global(zlp::PGainScale::kID);
        for (const auto v : {50, 100, 150, 200}) scale.addItem(60 + v / 50, juce::String(v) + "%", true, std::abs(scale_now - static_cast<float>(v)) < .5f);
        const int widths[] = {944, 1180, 1475, 1770};
        const char* names[] = {"80%", "100%", "125%", "150%"};
        for (int i = 0; i < 4; ++i) size.addItem(30 + i, names[i], true, std::abs(getWidth() - widths[i]) < 8);
        menu.addSubMenu("Phase and latency", phase);
        menu.addSubMenu("Scale all gains", scale);
        menu.addSeparator();
        menu.addItem(21, "Blind test: do I really hear this EQ?");
        menu.addSeparator();
        menu.addItem(24, "Hear a band alone while dragging it", true, autoListen());
        menu.addItem(25, "Grab peaks off the spectrum (rest the pointer on it)", true, grabOn());
        menu.addItem(26, "Piano scale", true, piano());
        menu.addItem(27, "A click on the empty graph adds a band", true, clickCreates());
        menu.addSeparator();
        menu.addSubMenu("Window size", size);
        menu.setLookAndFeel(&look_);
        menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(this).withMousePosition(), [safe = juce::Component::SafePointer(this)](const int r) {
            if (safe == nullptr || r <= 0) return;
            if (r >= 10 && r < 20) safe->model_.setGlobal(zlp::PCharacter::kID, static_cast<float>(r - 10));
            if (r == 20) safe->model_.setGlobal(zlp::PGainQInteraction::kID, safe->model_.global(zlp::PGainQInteraction::kID) > .5f ? 0.f : 1.f);
            safe->touched("Settings");
            if (r == 21) safe->startBlind();
            if (r == 24) safe->p_.ont_extra_.setProperty("auto_listen", !safe->autoListen(), nullptr);
            if (r == 25) safe->p_.ont_extra_.setProperty("spectrum_grab", !safe->grabOn(), nullptr);
            if (r == 26) safe->p_.ont_extra_.setProperty("piano", !safe->piano(), nullptr);
            if (r == 27) safe->p_.ont_extra_.setProperty("click_creates", !safe->clickCreates(), nullptr);
            if (r == 22) safe->model_.setGlobal(zlp::PAutoGain::kID, safe->model_.global(zlp::PAutoGain::kID) > .5f ? 0.f : 1.f);
            if (r == 23) safe->model_.setGlobal(zlp::PPhaseFlip::kID, safe->model_.global(zlp::PPhaseFlip::kID) > .5f ? 0.f : 1.f);
            if (r >= 40 && r < 46) safe->model_.setGlobal(zlp::PFilterStructure::kID, static_cast<float>(r - 40));
            if (r >= 61 && r <= 64) safe->model_.setGlobal(zlp::PGainScale::kID, static_cast<float>((r - 60) * 50));
            safe->model_.refresh();
            safe->invalidateAll();
            if (r >= 30 && r < 34) {
                const int w[] = {944, 1180, 1475, 1770};
                safe->setSize(w[r - 30], juce::roundToInt(static_cast<float>(w[r - 30]) * kH / kW));
            }
        });
    }

    // the band's menu (right-click a dot). What it does, it does to every selected band.
    void Editor::showBandMenu(const size_t band) {
        const auto* b = model_.find(band);
        if (b == nullptr) return;
        juce::PopupMenu menu, shape, slope, channel;
        for (const auto t : kTypeMenuOrder) shape.addItem(100 + t, kTypeNames[t], true, t == b->type);
        for (int i = 0; i < 7; ++i) slope.addItem(200 + i, zlp::POrder::kChoices[i], true, i == b->order);
        for (const auto c : {0, 3, 4, 1, 2}) channel.addItem(300 + c, kChannelNames[c], true, c == b->channel);
        menu.addSubMenu("Shape", shape);
        menu.addSubMenu("Slope", slope);
        menu.addSubMenu("Channel", channel);
        menu.addItem(20, "Split into Left and Right");
        menu.addItem(21, "Split into Mid and Side");
        menu.addSeparator();
        menu.addItem(22, b->dynamic ? "Make static" : "Make dynamic", b->hasGain());
        menu.addItem(1, "Set the threshold automatically", b->dynamic, model_.raw(zlp::PDynamicLearn::kID, band) > .5f);
        menu.addItem(6, zlp::spectralShape(b->type) ? "Spectral: react per frequency inside the band" : "Spectral: on bells and shelves only", b->dynamic && zlp::spectralShape(b->type),
                     zlp::spectralShape(b->type) && model_.raw(zlp::PSpectralON::kID, band) > .5f);
        menu.addItem(26, "Show the fine dynamics controls", b->dynamic, fine_open_);
        menu.addSeparator();
        menu.addItem(4, "Flip the gain", b->hasGain());
        menu.addItem(23, "Bypass", true, !b->on());
        {   // a dynamic band is always minimum phase
            juce::PopupMenu phase;
            const auto fixed = Model::isDynamic(*b);
            phase.addItem(400 + zlp::kPhaseFollow, "Auto (follows the mode)", !fixed, b->phase == zlp::kPhaseFollow);
            phase.addItem(400 + zlp::kPhaseLinear, "Linear", !fixed, b->phase == zlp::kPhaseLinear);
            phase.addItem(400 + zlp::kPhaseMinimum, "Minimum", !fixed, b->phase == zlp::kPhaseMinimum);
            menu.addSubMenu(fixed ? "Phase: minimum (dynamic band)" : "Phase", phase, !fixed);
        }
        menu.addSeparator();
        menu.addItem(24, selection_.size() > 1 ? "Copy bands" : "Copy band");
        menu.addItem(25, selection_.size() > 1 ? "Delete bands" : "Delete band");
        menu.addItem(5, "Reset this band");
        menu.setLookAndFeel(&look_);
        menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(this).withMousePosition(), [safe = juce::Component::SafePointer(this), band](const int r) {
            if (safe == nullptr || r <= 0) return;
            auto& e = *safe;
            auto& m = e.model_;
            e.touched();
            const auto* now = m.find(band);
            if (now == nullptr) return;
            const auto on = now->on(), dynamic = now->dynamic;
            const auto bands = e.targets(band);
            if (r == 20 || r == 21) e.splitBand(band, r == 21);
            if (r == 26) e.fine_open_ = !e.fine_open_;
            if (r == 24) juce::SystemClipboard::copyTextToClipboard(e.bandsAsText(bands));
            if (r == 25) { e.selection_ = bands; e.deleteSelection(); }
            for (const auto i : bands) {
                const auto* each = m.find(i);
                if (each == nullptr || r == 20 || r == 21 || r == 24 || r == 25 || r == 26) continue;
                if (r >= 100 && r < 110) m.setOnce(zlp::PFilterType::kID, i, static_cast<float>(r - 100));
                if (r >= 200 && r < 207) m.setOnce(zlp::POrder::kID, i, static_cast<float>(r - 200));
                if (r >= 300 && r < 305) m.setOnce(zlp::PLRMode::kID, i, static_cast<float>(r - 300));
                if (r == 1) m.setOnce(zlp::PDynamicLearn::kID, i, m.raw(zlp::PDynamicLearn::kID, i) > .5f ? 0.f : 1.f);
                if (r >= 400 && r < 403 && !Model::isDynamic(*each)) m.setOnce(zlp::PBandPhase::kID, i, static_cast<float>(r - 400));
                if (r == 6) m.setOnce(zlp::PSpectralON::kID, i, m.raw(zlp::PSpectralON::kID, i) > .5f ? 0.f : 1.f);
                if (r == 23) m.setOnce(zlp::PFilterStatus::kID, i, on ? 1.f : 2.f);
                if (r == 22 && each->hasGain()) {
                    m.begin(zlp::PTargetGain::kID, i);
                    m.setRange(i, dynamic ? 0.f : -3.f, true);
                    m.end(zlp::PTargetGain::kID, i);
                }
                if (r == 4 && each->hasGain()) {
                    const auto range = each->range();
                    m.setOnce(zlp::PGain::kID, i, -each->gain);
                    if (each->dynamic) {
                        m.begin(zlp::PTargetGain::kID, i);
                        m.setRange(i, -range);
                        m.end(zlp::PTargetGain::kID, i);
                    }
                }
                if (r == 5) {
                    m.begin(zlp::PTargetGain::kID, i);
                    m.setRange(i, 0.f, true);
                    m.end(zlp::PTargetGain::kID, i);
                    m.setOnce(zlp::PGain::kID, i, 0.f);
                    m.setOnce(zlp::PQ::kID, i, Model::defaultQ(each->type));
                    m.setOnce(zlp::PLRMode::kID, i, 0.f);
                }
            }
            m.refresh();
            e.pruneSelection();
            e.invalidateAll();
        });
    }

    // ================================================================================ presets
    juce::File Editor::presetFolder() {
#if JUCE_MAC // ~/Library/Audio/Presets/<company>/<plugin>, where Mac audio software keeps presets
        return juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory).getChildFile("Audio/Presets/Ontivum Audio/Ont-EQ");
#else
        return juce::File::getSpecialLocation(juce::File::userDocumentsDirectory).getChildFile("Ontivum Audio/Ont-EQ/Presets");
#endif
    }

    void Editor::loadPreset(const juce::File& file) {
        juce::MemoryBlock state;
        if (!file.loadFileAsData(state) || state.getSize() == 0) return;
        historyTick(); // an edit not yet recorded becomes its own step first
        beginMorph();
        p_.loadStateKeepingExtra(state);
        preset_name_ = file.getFileNameWithoutExtension();
        loadedAsStep("Preset " + preset_name_);
        invalidateAll();
    }

    void Editor::stepPreset(const int direction) {
        auto files = presetFolder().findChildFiles(juce::File::findFiles, false, "*.onteq");
        if (files.isEmpty()) {
            showPresetMenu();
            return;
        }
        files.sort();
        int at = -1;
        for (int i = 0; i < files.size(); ++i) if (files[i].getFileNameWithoutExtension() == preset_name_) at = i;
        loadPreset(files[at < 0 ? (direction > 0 ? 0 : files.size() - 1) : (at + direction + files.size()) % files.size()]);
    }

    void Editor::showPresetMenu() {
        juce::PopupMenu menu;
        auto files = presetFolder().findChildFiles(juce::File::findFiles, false, "*.onteq");
        files.sort();
        menu.addItem(1, "Save as preset...");
        menu.addItem(2, "Show the preset folder", presetFolder().isDirectory());
        if (!files.isEmpty()) menu.addSeparator();
        for (int i = 0; i < files.size(); ++i) menu.addItem(100 + i, files[i].getFileNameWithoutExtension(), true, files[i].getFileNameWithoutExtension() == preset_name_);
        menu.setLookAndFeel(&look_);
        menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(this).withMousePosition(), [safe = juce::Component::SafePointer(this), files](const int r) {
            if (safe == nullptr || r <= 0) return;
            if (r >= 100 && r - 100 < files.size()) safe->loadPreset(files[r - 100]);
            if (r == 2) presetFolder().revealToUser();
            if (r == 1) {
                presetFolder().createDirectory();
                safe->chooser_ = std::make_unique<juce::FileChooser>("Save preset", presetFolder().getChildFile("My preset.onteq"), "*.onteq");
                safe->chooser_->launchAsync(juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::warnAboutOverwriting, [safe](const juce::FileChooser& fc) {
                    if (safe == nullptr || fc.getResult() == juce::File()) return;
                    juce::MemoryBlock state;
                    safe->p_.getEQState(state);
                    const auto file = fc.getResult().withFileExtension("onteq");
                    if (file.replaceWithData(state.getData(), state.getSize())) safe->preset_name_ = file.getFileNameWithoutExtension();
                    safe->invalidateAll();
                });
            }
        });
    }

    // ================================================================================ Instrument tools
    void Editor::showToolMenu(const int tool) {
        juce::PopupMenu menu;
        if (tool == 1) { // Target: the same matching menu as Aurora's MATCH button
            showMatchMenu();
            return;
        }
        if (tool == 99) {
            menu.addItem(1, has_target_ ? "Choose another reference track..." : "Choose a reference track...");
            menu.addItem(2, "Remove the target" + (has_target_ ? " (" + target_name_ + ")" : juce::String()), has_target_);
            menu.addSeparator();
            for (const auto n : {4, 6, 8}) menu.addItem(10 + n, "Match it with " + juce::String(n) + " bands", has_gap_ && !matching_);
            menu.setLookAndFeel(&look_);
        menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(this).withMousePosition(), [safe = juce::Component::SafePointer(this)](const int r) {
                if (safe == nullptr) return;
                if (r == 1) safe->chooseTarget();
                if (r > 10) safe->matchTarget(r - 10);
                if (r == 2) {
                    safe->has_target_ = false;
                    safe->p_.ont_extra_.removeProperty("target_grid", nullptr);
                    safe->invalidateAll();
                }
            });
        } else if (tool == 2) { // Versions
            const juce::ScopedLock sl(p_.ont_extra_.lock()); // the host may save the session meanwhile, from another thread
            auto versions = p_.ont_extra_.getOrCreateChildWithName("Versions", nullptr);
            menu.addItem(1, "Save this version...");
            if (versions.getNumChildren() > 0) menu.addSeparator();
            for (int i = 0; i < versions.getNumChildren(); ++i) {
                const auto v = versions.getChild(i);
                juce::PopupMenu sub;
                sub.addItem(1000 + i * 10 + 1, "Load");
                sub.addItem(1000 + i * 10 + 2, "Put in the other A/B slot to compare");
                sub.addSeparator();
                sub.addItem(1000 + i * 10 + 3, "Delete");
                const auto note = v.getProperty("note").toString();
                menu.addSubMenu(v.getProperty("name").toString() + (note.isNotEmpty() ? "  -  " + note : juce::String()) + "  (" + v.getProperty("time").toString() + ")", sub);
            }
            menu.setLookAndFeel(&look_);
        menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(this).withMousePosition(), [safe = juce::Component::SafePointer(this)](const int r) {
                if (safe == nullptr || r <= 0) return;
                if (r == 1) {
                    safe->saveVersion();
                    return;
                }
                const auto i = (r - 1000) / 10, action = (r - 1000) % 10;
                juce::MemoryBlock state;
                juce::String name;
                { // what follows loads a state: not while holding the session's lock
                    const juce::ScopedLock sl(safe->p_.ont_extra_.lock());
                    auto list = safe->p_.ont_extra_.getOrCreateChildWithName("Versions", nullptr);
                    if (i < 0 || i >= list.getNumChildren()) return;
                    state.fromBase64Encoding(list.getChild(i).getProperty("state").toString());
                    name = list.getChild(i).getProperty("name").toString();
                    if (action == 3) list.removeChild(i, nullptr);
                }
                if (action == 1) {
                    safe->historyTick();
                    safe->beginMorph();
                    safe->p_.loadStateKeepingExtra(state);
                    safe->loadedAsStep("Version " + name + " loaded");
                }
                if (action == 2) safe->p_.setABOther(state);
                safe->model_.refresh();
                safe->invalidateAll();
            });
        } else if (tool == 3) { // Recall
            menu.addItem(1, "Copy the recall sheet");
            menu.addItem(2, "Save the recall sheet as text...");
            menu.setLookAndFeel(&look_);
        menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(this).withMousePosition(), [safe = juce::Component::SafePointer(this)](const int r) {
                if (safe == nullptr || r <= 0) return;
                const auto sheet = safe->recallSheet();
                juce::SystemClipboard::copyTextToClipboard(sheet);
                if (r != 2) return;
                const auto name = (safe->p_.getTrackName().isNotEmpty() ? safe->p_.getTrackName() : juce::String("Ont-EQ")) + " recall "
                                  + juce::Time::getCurrentTime().formatted("%Y-%m-%d") + ".txt";
                safe->chooser_ = std::make_unique<juce::FileChooser>("Save the recall sheet (it is also on the clipboard)",
                                                                     juce::File::getSpecialLocation(juce::File::userDocumentsDirectory).getChildFile(name), "*.txt");
                safe->chooser_->launchAsync(juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::warnAboutOverwriting, [sheet](const juce::FileChooser& fc) {
                    if (fc.getResult() != juce::File()) fc.getResult().replaceWithText(sheet);
                });
            });
        }
    }

    void Editor::saveVersion() {
        const auto count = [this] {
            const juce::ScopedLock sl(p_.ont_extra_.lock());
            return p_.ont_extra_.getChildWithName("Versions").getNumChildren();
        }();
        dialog_ = std::make_unique<juce::AlertWindow>("Save version", "Name this version of the master and add a note for later.", juce::MessageBoxIconType::NoIcon, this);
        auto* w = dialog_.get();
        w->setLookAndFeel(&look_);
        w->addTextEditor("name", "v" + juce::String(count + 1), "Name");
        w->addTextEditor("note", "", "Note (e.g. client wants it brighter)");
        w->addButton("Save", 1, juce::KeyPress(juce::KeyPress::returnKey));
        w->addButton("Cancel", 0, juce::KeyPress(juce::KeyPress::escapeKey));
        w->enterModalState(true, juce::ModalCallbackFunction::create([safe = juce::Component::SafePointer(this)](const int result) {
            if (safe == nullptr || safe->dialog_ == nullptr) return;
            auto* box = safe->dialog_.get();
            if (result == 1) {
                juce::MemoryBlock state;
                safe->p_.getEQState(state);
                juce::ValueTree v("V");
                v.setProperty("name", box->getTextEditorContents("name"), nullptr);
                v.setProperty("note", box->getTextEditorContents("note"), nullptr);
                v.setProperty("time", juce::Time::getCurrentTime().formatted("%Y-%m-%d %H:%M"), nullptr);
                v.setProperty("state", state.toBase64Encoding(), nullptr);
                const juce::ScopedLock sl(safe->p_.ont_extra_.lock());
                safe->p_.ont_extra_.getOrCreateChildWithName("Versions", nullptr).appendChild(v, nullptr);
            }
            box->setVisible(false);
            juce::MessageManager::callAsync([safe] { if (safe != nullptr) safe->dialog_.reset(); }); // not from inside its own callback
        }), false);
    }

    juce::String Editor::recallSheet() const {
        const juce::StringArray structures{"Zero Latency", "Zero Latency (SVF)", "Zero Latency (Parallel)", "Natural Phase", "Natural Phase (Mixed)", "Linear Phase"};
        const auto col = [](const juce::String& t, const int w) { return t.paddedRight(' ', w); };
        juce::String out;
        out << "Ont-EQ recall sheet  " << juce::Time::getCurrentTime().formatted("%Y-%m-%d %H:%M") << "\n";
        if (p_.getTrackName().isNotEmpty()) out << "Track: " << p_.getTrackName() << "\n";
        if (preset_name_.isNotEmpty()) out << "Preset: " << preset_name_ << "\n";
        out << "Structure: " << structures[juce::jlimit(0, 5, model_.structure)] << "   Sample rate: " << juce::String(model_.sample_rate, 0) << " Hz"
            << (stepped() ? "   Stepped mode" : "") << "\n\n";
        out << col("#", 4) << col("ON", 5) << col("SHAPE", 13) << col("FREQ", 12) << col("GAIN", 11) << col("Q", 7) << col("DYN RANGE", 11) << col("THRESH", 10)
            << col("CHANNEL", 9) << col("SLOPE", 11) << col("PHASE", 9) << "NOTE\n";
        for (const auto& b : model_.bands) {
            out << col(juce::String(static_cast<int>(b.idx) + 1), 4) << col(b.on() ? "on" : "byp", 5) << col(kTypeNames[b.type], 13)
                << col(juce::String(b.freq, 1) + " Hz", 12) << col(b.hasGain() ? signedDb(b.gain).replace(kMinus, "-") + " dB" : juce::String("-"), 11)
                << col(b.isCut() ? juce::String("-") : juce::String(b.q, 2), 7)
                << col(b.dynamic ? signedDb(b.range(), 1).replace(kMinus, "-") + " dB" : juce::String("-"), 11)
                << col(b.dynamic ? juce::String(b.threshold, 1) + " dB" : juce::String("-"), 10) << col(kChannelNames[b.channel], 9)
                << col(juce::String(b.slopeDb()) + " dB/oct", 11) << col(b.phase == zlp::kPhaseLinear ? "linear" : b.phase == zlp::kPhaseMinimum ? "minimum" : "auto", 9)
                << p_.ont_extra_.getProperty("note" + juce::String(static_cast<int>(b.idx)), "").toString() << "\n";
        }
        return out;
    }

    // ================================================================================ reference target
    void Editor::chooseTarget() {
        chooser_ = std::make_unique<juce::FileChooser>("Choose a reference track", juce::File(), "*.wav;*.aif;*.aiff;*.flac;*.mp3;*.m4a;*.ogg");
        chooser_->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles, [safe = juce::Component::SafePointer(this)](const juce::FileChooser& fc) {
            if (safe != nullptr && fc.getResult().existsAsFile()) safe->loadTarget(fc.getResult());
        });
    }

    void Editor::loadTarget(const juce::File& file) {
        ref_watch_.reset();
        loading_target_ = true;
        invalidateAll();
        jobs_.addJob([safe = juce::Component::SafePointer(this), file, stop = jobs_stop_] {
            // long-term average spectrum of the reference: Hann frames, 50 % overlap, up to 10 minutes,
            // then third-octave bands on the analyser's grid with the analyser's display tilt
            juce::AudioFormatManager formats;
            formats.registerBasicFormats();
            std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(file));
            std::array<float, Analyzer::kPoints> grid{};
            bool ok = false;
            if (reader != nullptr && reader->sampleRate > 1000.0) {
                constexpr int order = 13, n = 1 << order;
                zldsp::fft::RFFT<float> fft(order);
                std::vector<float> frame(n), re(n), im(n), window(n), power(n / 2 + 1, 0.f);
                for (int i = 0; i < n; ++i) window[static_cast<size_t>(i)] = .5f - .5f * std::cos(2.f * juce::MathConstants<float>::pi * static_cast<float>(i) / n);
                juce::AudioBuffer<float> buf(static_cast<int>(reader->numChannels), n);
                const auto total = std::min<juce::int64>(reader->lengthInSamples, static_cast<juce::int64>(reader->sampleRate * 600.0));
                int frames = 0;
                for (juce::int64 pos = 0; pos + n <= total && !stop->load(); pos += n / 2) {
                    reader->read(&buf, 0, n, pos, true, true);
                    for (int i = 0; i < n; ++i) {
                        float x = 0.f;
                        for (int c = 0; c < buf.getNumChannels(); ++c) x += buf.getSample(c, i);
                        frame[static_cast<size_t>(i)] = x / static_cast<float>(std::max(1, buf.getNumChannels())) * window[static_cast<size_t>(i)];
                    }
                    fft.forward(frame.data(), {re.data(), im.data()});
                    for (size_t k = 0; k < power.size(); ++k) power[k] += re[k] * re[k] + im[k] * im[k];
                    ++frames;
                }
                if (frames > 0 && !stop->load()) {
                    const auto bin_hz = static_cast<float>(reader->sampleRate) / n;
                    const auto sixth = std::exp2(1.f / 6.f);
                    for (int i = 0; i < Analyzer::kPoints; ++i) {
                        const auto f = Analyzer::frequencyAt(i);
                        const auto b0 = juce::jlimit(1, n / 2, static_cast<int>(std::floor(f / sixth / bin_hz)));
                        const auto b1 = juce::jlimit(b0, n / 2, static_cast<int>(std::ceil(f * sixth / bin_hz)));
                        double sum = 0.0;
                        for (int k = b0; k <= b1; ++k) sum += power[static_cast<size_t>(k)];
                        grid[static_cast<size_t>(i)] = 10.f * std::log10(static_cast<float>(sum / (b1 - b0 + 1)) / static_cast<float>(frames) + 1e-20f) + 4.5f * std::log2(f / 1000.f);
                    }
                    ok = true;
                }
            }
            juce::MessageManager::callAsync([safe, grid, ok, name = file.getFileNameWithoutExtension()] {
                if (safe == nullptr) return;
                safe->loading_target_ = false;
                if (ok) {
                    safe->target_db_ = grid;
                    safe->target_name_ = name;
                    safe->has_target_ = true;
                    juce::StringArray numbers;
                    for (const auto v : grid) numbers.add(juce::String(v, 2));
                    safe->p_.ont_extra_.setProperty("target_grid", numbers.joinIntoString(","), nullptr);
                    safe->p_.ont_extra_.setProperty("target_name", name, nullptr);
                }
                safe->invalidateAll();
            });
        });
    }

    void Editor::restoreTarget() {
        juce::StringArray numbers;
        numbers.addTokens(p_.ont_extra_.getProperty("target_grid", "").toString(), ",", {});
        if (numbers.size() != Analyzer::kPoints) return;
        for (int i = 0; i < Analyzer::kPoints; ++i) target_db_[static_cast<size_t>(i)] = numbers[i].getFloatValue();
        target_name_ = p_.ont_extra_.getProperty("target_name", "reference").toString();
        has_target_ = true;
    }

    void Editor::hear(const Grid& raw, const double dt) {
        listener_.feed(raw, dt);
        suggest_heard_ += dt;
        for (size_t i = 0; i < track_db_.size(); ++i) track_db_[i] = powerToDb(listener_.avg[i]);
        has_track_ = listener_.heard_s >= 1.0;
    }

    void Editor::extrasTick(const double dt) {
        // the track's own long-term spectrum (before the EQ), only while there is signal
        if (ref_watch_ != nullptr) { // the reference is another track in the session: follow its average spectrum
            Grid fast{}, slow{};
            if (ref_watch_->read(fast, slow)) {
                target_db_ = slow;
                has_target_ = true;
            }
        }
        if (dt > 0.0 && (has_target_ || suggest_ || ref_watch_ != nullptr || clash_id_ != 0) && audible(raw_pre_)) hear(raw_pre_, dt); // dt: time since the last new spectrum, 0 when there is none
        if (solo_band_ < zlp::kBandNum && model_.find(solo_band_) == nullptr) setSolo(zlp::kBandNum);
    }

    // the curve that would take this track to the reference's tonal balance: target minus track,
    // third-octave smoothed and level-aligned between 100 Hz and 8 kHz (only the shape matters)
    void Editor::paintTarget(juce::Graphics& g) {
        if (loading_target_ || (has_target_ && !has_track_)) {
            text(g, loading_target_ ? "Reading the reference..." : "Play the track to compare it with " + target_name_, screen_.getX() + 12.f, screen_.getBottom() - 24.f,
                 uiFont(10.f), rgb(0x8a8b90));
        }
        if (!has_gap_) return;
        const auto rd = rangeDb();
        juce::Path path; // what is still missing after the EQ you already have
        for (int i = 0; i < Analyzer::kPoints; ++i) {
            const auto f = Analyzer::frequencyAt(i);
            if (f < 30.f || f > 16000.f) continue;
            const auto y = gy(juce::jlimit(-rd * 1.1f, rd * 1.1f, gap_[static_cast<size_t>(i)]));
            path.isEmpty() ? path.startNewSubPath(fx(f), y) : path.lineTo(fx(f), y);
        }
        juce::Path dashed;
        const float dashes[] = {5.f, 4.f};
        juce::PathStrokeType(1.2f).createDashedStroke(dashed, path, dashes, 2);
        g.setColour(rgb(0xecebe7, .45f));
        g.fillPath(dashed);
        text(g, "TARGET  " + target_name_, screen_.getX() + 12.f, screen_.getBottom() - 24.f, uiFont(9.f, "Semibold").withExtraKerningFactor(.06f), rgb(0x8a8b90));
    }

    // ================================================================================ blind test
    void Editor::startBlind() {
        blind_ = true;
        blind_round_ = blind_picks_ = 0;
        blind_playing_ = -1;
        blind_eq_slot_ = static_cast<int>(rng_() & 1u);
        p_.getController().setCompare(false);
        invalidateAll();
    }

    void Editor::blindAction(const int action) {
        if (action == 0 || action == 1) { // listen to 1 or 2
            blind_playing_ = action;
            p_.getController().setCompare(action != blind_eq_slot_);
        } else if ((action == 2 || action == 3) && blind_round_ < kBlindRounds) { // prefer 1 or 2
            if (action - 2 == blind_eq_slot_) ++blind_picks_;
            ++blind_round_;
            blind_eq_slot_ = static_cast<int>(rng_() & 1u);
            blind_playing_ = -1;
            p_.getController().setCompare(false);
        } else if (action == 4) {
            startBlind();
        } else if (action == 5) {
            blind_ = false;
            p_.getController().setCompare(false);
        }
    }

    void Editor::paintBlind(juce::Graphics& g) {
        const auto centred = juce::Justification::horizontallyCentred;
        zone({0.f, 0.f, kW, kH}, kNone); // the test owns the whole window: nothing may reveal or change what is playing
        g.setColour(juce::Colours::black.withAlpha(.55f));
        g.fillRect(0.f, 0.f, kW, kH);
        const juce::Rectangle<float> card{kW * .5f - 210.f, 190.f, 420.f, 250.f};
        g.setColour(rgb(0x1d1f25));
        g.fillRoundedRectangle(card, 14.f);
        g.setColour(white(.07f));
        g.drawRoundedRectangle(card.reduced(.5f), 14.f, 1.f);
        const auto cx = card.getCentreX();
        const auto button = [&](const juce::Rectangle<float> r, const juce::String& s, const int action, const bool lit) {
            g.setColour(lit ? rgb(0xecebe7) : white(hovering(kBlind, action) ? .13f : .07f));
            g.fillRoundedRectangle(r, 8.f);
            text(g, s, r.getCentreX(), r.getCentreY() + 4.f, uiFont(12.f, "Semibold"), lit ? rgb(0x141518) : rgb(0xe6e7ea), centred);
            zone(r, kBlind, action);
        };
        {
            juce::Path cross;
            const auto ccx = card.getRight() - 22.f, ccy = card.getY() + 22.f;
            cross.addLineSegment({ccx - 4.f, ccy - 4.f, ccx + 4.f, ccy + 4.f}, 1.4f);
            cross.addLineSegment({ccx - 4.f, ccy + 4.f, ccx + 4.f, ccy - 4.f}, 1.4f);
            g.setColour(rgb(hovering(kBlind, 5) ? 0xffffff : 0x8b8d94));
            g.fillPath(cross);
        }
        zone({card.getRight() - 34.f, card.getY() + 10.f, 24.f, 24.f}, kBlind, 5);
        text(g, "Blind test", cx, card.getY() + 38.f, uiFont(15.f, "Semibold"), rgb(0xf2f2f4), centred);
        if (blind_round_ < kBlindRounds) {
            text(g, "Round " + juce::String(blind_round_ + 1) + " of " + juce::String(kBlindRounds), cx, card.getY() + 60.f, uiFont(11.f), rgb(0x8b8d94), centred);
            text(g, "One of these is your EQ, the other is the bypass at the same loudness.", cx, card.getY() + 88.f, uiFont(11.f), rgb(0xa3a5ac), centred);
            button({cx - 170.f, card.getY() + 110.f, 162.f, 44.f}, "Listen to 1", 0, blind_playing_ == 0);
            button({cx + 8.f, card.getY() + 110.f, 162.f, 44.f}, "Listen to 2", 1, blind_playing_ == 1);
            button({cx - 170.f, card.getY() + 170.f, 162.f, 36.f}, "I prefer 1", 2, false);
            button({cx + 8.f, card.getY() + 170.f, 162.f, 36.f}, "I prefer 2", 3, false);
        } else {
            const auto eq = blind_picks_, bypass = kBlindRounds - blind_picks_;
            // 7 or 8 of 8 the same way happens by chance about 7 % of the time
            const auto verdict = eq >= 7 ? "You hear it, and you prefer the EQ." : bypass >= 7 ? "You hear it, and you prefer it without the EQ."
                                 : "No consistent preference. The change may be too small to hear.";
            text(g, juce::String(eq) + " of " + juce::String(kBlindRounds), cx, card.getY() + 104.f, numFont(34.f), rgb(0xf2f2f4), centred);
            text(g, "times you picked the EQ", cx, card.getY() + 124.f, uiFont(11.f), rgb(0x8b8d94), centred);
            text(g, verdict, cx, card.getY() + 156.f, uiFont(12.f), rgb(0xd7d8dc), centred);
            button({cx - 81.f, card.getY() + 180.f, 162.f, 36.f}, "Start again", 4, false);
        }
    }

    // ================================================================================ help tips
    void Editor::paintHelp(juce::Graphics& g) {
        { // the gestures, in one place: what a tip on a single control cannot say
            static const char* const rows[][2] = {
                {"Click, Cmd-click, Shift-click a dot", "Select, add to the selection, select a range"},
                {"Drag the background", "Selection rectangle"},
                {"Click or double-click the graph", "Add a band (Alt: a dynamic one)"},
                {"Drag the white curve", "Pull a new band off it"},
                {"Drag a dot", "Frequency and gain. Shift: fine. Alt: one axis"},
                {"Cmd-drag a dot", "Q"},
                {"Wheel", "Q. With Cmd: gain. With Alt: dynamic range"},
                {"Alt-click a dot", "Bypass"},
                {"Cmd+Alt-click, Alt+Shift-click a dot", "Next shape, next slope"},
                {"Double-click a dot or a number", "Type it. Tab moves on. A4, 2x and 50% work"},
                {"Cmd-click a number", "Back to its default"},
                {"Rest the pointer on the spectrum", "It freezes: drag a peak"},
                {"Right-click a dot, or the graph", "Menu: shape, split, copy, paste"},
                {"Delete, Cmd-Z, Cmd-A, Cmd-C, Cmd-V, arrows", "Remove, undo, select all, copy, paste, nudge"}};
            const auto n = static_cast<int>(std::size(rows));
            const float w = 520.f, row_h = 17.f, h = 26.f + row_h * static_cast<float>(n);
            const juce::Rectangle<float> card{screen_.getRight() - w - 56.f, screen_.getY() + 14.f, w, h};
            g.setColour(juce::Colours::black.withAlpha(.35f));
            g.fillRoundedRectangle(card.translated(0.f, 3.f), 10.f);
            g.setColour(rgb(0x1d1f25, .97f));
            g.fillRoundedRectangle(card, 10.f);
            g.setColour(white(.08f));
            g.drawRoundedRectangle(card.reduced(.5f), 10.f, 1.f);
            for (int i = 0; i < n; ++i) {
                const auto y = card.getY() + 26.f + row_h * static_cast<float>(i);
                text(g, keys(rows[i][0]), card.getX() + 16.f, y, uiFont(10.5f, "Semibold"), rgb(0xe6e7ea));
                text(g, keys(rows[i][1]), card.getX() + 262.f, y, uiFont(10.5f), rgb(0xa3a5ac));
            }
        }
        if (hover_.zone == kNone) return;
        const auto hit = hover_;
        const char* tip = nullptr;
        switch (hit.zone) {
        case kSkin: tip = "Two views of the same EQ"; break;
        case kAB: tip = "Four snapshots to switch between"; break;
        case kCompare: tip = "Bypass at matched loudness"; break;
        case kMode: tip = hit.index == 0 ? "No latency, natural phase" : hit.index == 1 ? "No phase shift, adds latency" : "New bands react to level"; break;
        case kAnalyzer: tip = "Spectrum before or after the EQ"; break;
        case kRange: tip = "Vertical scale of the graph"; break;
        case kGraph: tip = "Click to add a band, drag for a selection, pull the curve"; break;
        case kNode: tip = "Drag to move, wheel for Q, double-click to type"; break;
        case kDockFreq: case kDockGain: case kDockQ: case kModFreq: case kModGain: case kModQ:
            tip = "Drag, Shift for fine, Cmd-click resets, double-click to type"; break;
        case kDockDyn: case kModRange: tip = "How far the gain moves when loud"; break;
        case kModDyn: tip = "Make this band react to level"; break;
        case kModPhase: tip = "Phase of this band: click for linear, minimum, or the mode's"; break;
        case kPhase: tip = hit.index < 0 ? "A dynamic band is always minimum phase" : hit.index == 0 ? "Follows the mode" : hit.index == 1 ? "No phase shift; rings before a transient, adds latency"
                           : "No ringing before a transient; shifts phase"; break;
        case kModThresh: tip = "Level where the band starts to move"; break;
        case kDockChannel: case kModChannel: tip = "Which channel this band works on"; break;
        case kDockSolo: case kTopSolo: tip = "Click to hear only this band; hold and drag to sweep"; break;
        case kEdit: tip = "Channel new bands are created on"; break;
        case kTool: tip = hit.index == 0 ? "Snap to repeatable positions" : hit.index == 1 ? "Compare with a reference track" : hit.index == 2 ? "Saved versions with notes" : "Export every setting as text"; break;
        case kPresetName: tip = "Save and load presets"; break;
        case kTopGear: tip = "Phase, gain scale, window size"; break;
        case kHistory: tip = "Every change, by name: click one to go back"; break;
        case kTools: tip = hit.index == 0 ? "Listens, then proposes bands" : hit.index == 1 ? "Shows where another track masks this one" : hit.index == 2 ? "Do I really hear this EQ?" : hit.index == 3 ? "Listen for another 8 seconds"
                           : hit.index == 5 ? "Match this track to a reference" : "Keep proposals still, or let them follow"; break;
        case kGhost: tip = "Click to add this band"; break;
        case kClash: tip = "Adds a cut that works while this track is loud here"; break;
        case kRangeHandle: tip = "Pull to set how far the band moves"; break;
        case kThreshBar: tip = "Drag the marker into the moving level"; break;
        case kTrayAtt: case kModAttack: tip = "How fast the band reacts"; break;
        case kTrayRel: case kModRelease: tip = "How slowly it lets go"; break;
        case kView: tip = hit.index == 0 ? "Still picture, for mastering by ear" : "Shows the dynamics moving"; break;
        case kOpt: tip = hit.index == 0 ? "Keeps loudness steady as you EQ" : hit.index == 1 ? "Gain changes Q, like an analog EQ" : hit.index == 2 ? "Flips polarity" : "Analog-style saturation: click to change"; break;
        case kBandOpt: tip = hit.index % 8 == 0 ? "Sets the threshold from the music"
                             : hit.index % 8 == 2 ? (model_.find(static_cast<size_t>(hit.index / 8)) != nullptr && !zlp::spectralShape(model_.find(static_cast<size_t>(hit.index / 8))->type)
                                                         ? "Spectral works on bells and shelves" : "Reduces only the frequencies in the band that stand out") : hit.index % 8 == 1 ? "For every dynamic band: detectors hear the side-chain input" : hit.index % 8 == 2 ? "React per frequency inside the band"
                             : hit.index % 8 == 3 ? "The detector hears the band's own range" : hit.index % 8 == 4 ? "The detector hears the other channel" : "Hear what the detector hears"; break;
        case kPar: tip = hit.index / 32 == kParPan ? "Pan: drag, Cmd-click for the centre" : hit.index / 32 == kParLookahead ? "The detector hears this far ahead (adds latency)" : "Drag, Shift for fine, Cmd-click resets, double-click to type"; break;
        case kListen: tip = "Which channel you hear"; break;
        case kPanMode: tip = "Pan left / right, or between mid and side"; break;
        case kSideType: tip = "The filter in front of the detector"; break;
        case kFineToggle: tip = "The rest of the dynamics controls"; break;
        case kPiano: tip = "Click to put the band on the note"; break;
        case kOutGain: tip = "Output gain: drag, Cmd-click for 0 dB"; break;
        case kModNote: tip = "Double-click to write a note"; break;
        default: break;
        }
        if (tip == nullptr) return;
        const auto f = uiFont(10.5f);
        const auto words = keys(tip);
        const auto w = textWidth(f, words) + 20.f;
        const auto x = juce::jlimit(6.f, kW - w - 6.f, hit.r.getCentreX() - w * .5f);
        const auto y = hit.zone == kGraph ? hit.r.getY() + 10.f : hit.r.getY() > 120.f ? hit.r.getY() - 28.f : hit.r.getBottom() + 6.f;
        g.setColour(juce::Colours::black.withAlpha(.4f));
        g.fillRoundedRectangle(x, y + 2.f, w, 22.f, 6.f);
        g.setColour(rgb(0xecebe7));
        g.fillRoundedRectangle(x, y, w, 22.f, 6.f);
        text(g, words, x + 10.f, y + 15.f, f, rgb(0x141518));
    }
}
