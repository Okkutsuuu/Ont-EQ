// Ont-EQ editor: named history, hold-to-solo, band suggestions (ghost nodes), the collision view
// across instances, and matching a reference target.
// Part of a derivative of ZLEqualizer (AGPLv3).

#include "../chore/eq_match/eq_match_optimizer.hpp"
#include "editor.hpp"

namespace ont {
    namespace {
        const juce::Colour kAmber = rgb(0xFFC400);

        // what changed between two band lists, in words
        juce::String describe(const std::vector<Band>& was, const std::vector<Band>& now) {
            const auto name = [](const Band& b) { return "Band " + juce::String(static_cast<int>(b.idx) + 1); };
            const auto in = [](const std::vector<Band>& v, const size_t idx) -> const Band* {
                for (const auto& b : v) if (b.idx == idx) return &b;
                return nullptr;
            };
            for (const auto& b : now) if (in(was, b.idx) == nullptr) return name(b) + " added at " + freqNumber(b.freq) + " " + freqUnit(b.freq);
            for (const auto& b : was) if (in(now, b.idx) == nullptr) return name(b) + " removed";
            for (const auto& b : now) {
                const auto& a = *in(was, b.idx);
                if (a.type != b.type) return name(b) + " is now " + kTypeNames[b.type];
                if (a.dynamic != b.dynamic) return name(b) + (b.dynamic ? " made dynamic" : " made static");
                if (a.status != b.status) return name(b) + (b.on() ? " switched on" : " bypassed");
                if (a.channel != b.channel) return name(b) + " on " + kChannelNames[b.channel];
                if (a.order != b.order) return name(b) + " slope " + juce::String(b.slopeDb()) + " dB/oct";
                if (std::abs(a.freq - b.freq) > .05f) return name(b) + " frequency " + freqNumber(b.freq) + " " + freqUnit(b.freq);
                if (std::abs(a.gain - b.gain) > .005f) return name(b) + " gain " + signedDb(b.gain) + " dB";
                if (std::abs(a.q - b.q) > .005f) return name(b) + " Q " + juce::String(b.q, 2);
                if (std::abs(a.target - b.target) > .005f) return name(b) + " range " + signedDb(b.range(), 1) + " dB";
                if (std::abs(a.threshold - b.threshold) > .05f) return name(b) + " threshold " + signedDb(b.threshold, 1) + " dB";
                if (std::abs(a.attack - b.attack) > .05f) return name(b) + " attack " + juce::String(b.attack, 0) + " ms";
                if (std::abs(a.release - b.release) > .05f) return name(b) + " release " + juce::String(b.release, 0) + " ms";
                if (a.phase != b.phase) return name(b) + " phase " + juce::String(b.phase == zlp::kPhaseLinear ? "linear" : b.phase == zlp::kPhaseMinimum ? "minimum" : "follows the mode");
            }
            return {};
        }
    }

    // ================================================================================ history
    // called every tick: once a gesture is over, whatever it changed becomes one named step
    void Editor::historyTick() {
        if (drag_zone_ != kNone || edit_ != nullptr || wheel_.kind != kNone) return; // a gesture is still going
        model_.refresh();
        if (history_.empty()) {
            history_.push_back({"Start", {}});
            p_.getEQState(history_.back().state);
            history_at_ = 0;
            prev_bands_ = model_.bands;
            prev_structure_ = model_.structure;
            return;
        }
        if (p_.host_loaded_.exchange(false)) { // the host loaded a session: undo goes back to what was there before
            p_.recordStep("Session loaded by the host");
            history_dirty_ = false;
        }
        if (!history_dirty_) { // nothing the user did: follow the host silently
            prev_bands_ = model_.bands;
            prev_structure_ = model_.structure;
            return;
        }
        history_dirty_ = false;
        auto label = describe(prev_bands_, model_.bands);
        if (label.isEmpty() && prev_structure_ != model_.structure) label = zlp::PFilterStructure::kChoices[juce::jlimit(0, 5, model_.structure)];
        if (label.isEmpty()) label = history_hint_.isNotEmpty() ? history_hint_ : juce::String("Settings changed");
        history_hint_.clear();
        p_.recordStep(label); // nothing when the settings came back to the step the history is at
        prev_bands_ = model_.bands;
        prev_structure_ = model_.structure;
    }

    // after a load the user started (a preset, a version): the load is a step of its own, so undo after an edit
    // gives the settings as loaded, and undo again those from before the load
    void Editor::loadedAsStep(const juce::String& label) {
        p_.recordStep(label);
        model_.refresh();
        if (model_.find(model_.selected) == nullptr) model_.selected = zlp::kBandNum;
        prev_bands_ = model_.bands;
        prev_structure_ = model_.structure;
        history_dirty_ = false;
    }

    void Editor::historyJump(const int index) {
        historyTick(); // anything not yet recorded becomes a step first, so it is not lost
        if (index < 0 || index >= static_cast<int>(history_.size()) || index == history_at_) return;
        beginMorph();
        p_.jumpHistory(index);
        model_.refresh();
        if (model_.find(model_.selected) == nullptr) model_.selected = zlp::kBandNum;
        prev_bands_ = model_.bands;
        prev_structure_ = model_.structure;
        invalidateAll();
    }

    void Editor::showHistoryMenu() {
        historyTick();
        juce::PopupMenu menu;
        menu.addSectionHeader("History: newest first");
        for (int i = static_cast<int>(history_.size()) - 1; i >= 0; --i) menu.addItem(i + 1, history_[static_cast<size_t>(i)].label, true, i == history_at_);
        menu.setLookAndFeel(&look_);
        menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(this).withMousePosition(), [safe = juce::Component::SafePointer(this)](const int r) {
            if (safe != nullptr && r > 0) safe->historyJump(r - 1);
        });
    }

    // ================================================================================ hold to solo
    void Editor::holdTick() {
        if (drag_zone_ != kNode || press_moved_ || hold_solo_ || clock_ - press_clock_ < .5 || press_mods_.isAnyModifierKeyDown()) return;
        hold_solo_ = true;
        setSolo(drag_band_);
        invalidateAll();
    }

    void Editor::featuresTick(const double dt) {
        holdTick();
        historyTick();
        updateGap();
        updateGhosts(dt);
        updateClash(dt);
    }

    // ================================================================================ tools row
    void Editor::paintTools(juce::Graphics& g, const float x, const float y) {
        const auto f = uiFont(8.5f, "Semibold").withExtraKerningFactor(.07f);
        const juce::String names[3] = {"SUGGEST", clash_id_ != 0 ? "CLASH: " + clash_name_.toUpperCase().substring(0, 14) : juce::String("CLASH"), "BLIND TEST"};
        const bool on[3] = {suggest_, clash_id_ != 0, blind_};
        float cx = x;
        for (int i = 0; i < 3; ++i) {
            const auto w = std::ceil(textWidth(f, names[i])) + 30.f;
            g.setColour(rgb(0x090a0c, .7f)); // sits on the graph: needs its own ground
            g.fillRoundedRectangle(cx, y, w, 20.f, 6.f);
            ledButton(g, {cx, y, w, 20.f}, names[i], on[i], kTools, i);
            cx += w + 6.f;
        }
        if (skin_ == 0) {
            const auto name = has_target_ ? "MATCH: " + target_name_.toUpperCase().substring(0, 14) : juce::String("MATCH");
            const auto w = std::ceil(textWidth(f, name)) + 30.f;
            g.setColour(rgb(0x090a0c, .7f));
            g.fillRoundedRectangle(cx, y, w, 20.f, 6.f);
            ledButton(g, {cx, y, w, 20.f}, name, has_target_ || ref_watch_ != nullptr, kTools, 5);
            cx += w + 6.f;
        }
        if (!suggest_) return;
        // what Suggest is doing, and the two things you can ask of it
        const auto tf = uiFont(9.5f);
        const auto say = [&](const juce::String& s, const int action) {
            const auto w = textWidth(tf, s);
            const auto hot = action > 0 && hovering(kTools, action);
            text(g, s, cx + 6.f, y + 13.5f, tf, rgb(action > 0 ? (hot ? 0xe6e7ea : 0x9a9ca3) : 0x6b6e76));
            if (action > 0) {
                g.setColour(rgb(hot ? 0xe6e7ea : 0x9a9ca3, .35f));
                g.fillRect(cx + 6.f, y + 15.5f, w, 1.f);
                zone({cx + 2.f, y, w + 8.f, 20.f}, kTools, action);
            }
            cx += w + 12.f;
        };
        int shown = 0;
        for (const auto& gh : ghosts_) shown += gh.alpha > 0.f ? 1 : 0;
        if (suggest_mode_ == kSuggestListening) {
            const auto left = juce::jmax(0, juce::roundToInt(std::ceil(kCaptureSeconds - suggest_heard_)));
            say(suggest_heard_ <= 0.0 ? juce::String("Play the track: it listens for 8 seconds") : "Listening, " + juce::String(left) + " s to go", 0);
        } else if (suggest_mode_ == kSuggestHolding) {
            say(shown == 0 ? juce::String("Nothing to suggest") : juce::String(shown) + (shown == 1 ? " proposal" : " proposals"), 0);
            say("Listen again", 3);
            say("Follow live", 4);
        } else {
            say(has_track_ ? (shown == 0 ? juce::String("Live: nothing to suggest right now") : juce::String("Live")) : juce::String("Live: play the track"), 0);
            say("Hold", 4);
        }
    }

    // ================================================================================ reference target
    // target minus this track, third-octave smoothed, level-aligned between 100 Hz and 8 kHz, minus the
    // EQ already applied: what is still missing
    void Editor::updateGap() {
        has_gap_ = has_target_ && has_track_;
        if (!has_gap_) return;
        double mean = 0.0;
        int count = 0;
        for (int i = 0; i < Analyzer::kPoints; ++i) {
            float track = 0.f;
            int n = 0;
            for (int k = std::max(0, i - 4); k <= std::min(Analyzer::kPoints - 1, i + 4); ++k, ++n) track += track_db_[static_cast<size_t>(k)];
            gap_[static_cast<size_t>(i)] = target_db_[static_cast<size_t>(i)] - track / static_cast<float>(n);
            const auto f = Analyzer::frequencyAt(i);
            if (f >= 100.f && f <= 8000.f) {
                mean += gap_[static_cast<size_t>(i)];
                ++count;
            }
        }
        const auto offset = static_cast<float>(mean / std::max(1, count));
        for (int i = 0; i < Analyzer::kPoints; ++i) {
            // sum() is the current EQ on the curve grid (same 20 Hz to 20 kHz log axis, more points)
            const auto& eq = sum();
            const auto j = static_cast<size_t>(std::lround(static_cast<double>(i) * static_cast<double>(eq.size() - 1) / (Analyzer::kPoints - 1)));
            gap_[static_cast<size_t>(i)] -= offset + (j < eq.size() ? eq[j] : 0.f);
        }
    }

    float Editor::gapAt(const float freq) const {
        const auto i = juce::jlimit(0, Analyzer::kPoints - 1, juce::roundToInt(std::log(freq / 20.f) / std::log(1000.f) * (Analyzer::kPoints - 1)));
        return gap_[static_cast<size_t>(i)];
    }

    // fits up to `bands` filters to what is missing and adds them (the same optimiser as EQ match)
    void Editor::matchTarget(const int bands) {
        if (!has_gap_ || matching_) return;
        std::vector<float> freqs, target;
        for (int i = 0; i < Analyzer::kPoints; ++i) {
            const auto f = Analyzer::frequencyAt(i);
            if (f < 30.f || f > 16000.f) continue;
            freqs.push_back(f);
            target.push_back(juce::jlimit(-12.f, 12.f, gap_[static_cast<size_t>(i)]));
        }
        matching_ = true;
        jobs_.addJob([safe = juce::Component::SafePointer(this), freqs, target, bands, sr = model_.sample_rate, stop = jobs_stop_] {
            const auto fit = zlchore::eq_match::fit(sr, freqs, target, static_cast<size_t>(bands), [stop] { return stop->load(); });
            const auto n = std::min(static_cast<size_t>(bands), fit.by_band_count.size() - 1);
            juce::MessageManager::callAsync([safe, result = fit.by_band_count[n]] {
                if (safe == nullptr) return;
                safe->touched("Matched to target");
                safe->matching_ = false;
                for (const auto& fp : result) {
                    if (std::abs(fp.gain) < .2 && fp.filter_type != zldsp::filter::kLowPass && fp.filter_type != zldsp::filter::kHighPass) continue;
                    // the fitted filter as a band: its own slope, and the Q parameter that makes it run at the fitted Q
                    const auto type = juce::jlimit(0, 9, static_cast<int>(fp.filter_type));
                    const auto band = safe->model_.addBand(static_cast<float>(fp.freq), static_cast<float>(fp.gain), type, zlp::orderIndex(fp.order));
                    if (band >= zlp::kBandNum) break;
                    safe->model_.setOnce(zlp::PQ::kID, band, static_cast<float>(zlp::parameterQ(type, fp.q, fp.gain, safe->model_.global(zlp::PGainQInteraction::kID) > .5f)));
                }
                safe->model_.refresh();
                safe->invalidateAll();
            });
        });
    }

    // ================================================================================ suggestions
    namespace {
        // each point's level against the octave around it, in dB
        Grid aboveOctave(const Grid& power) {
            Grid db{}, out{};
            for (size_t i = 0; i < db.size(); ++i) db[i] = powerToDb(power[i]);
            const auto n = static_cast<int>(db.size());
            for (int i = 0; i < n; ++i) {
                float sum = 0.f;
                int count = 0;
                for (int k = std::max(0, i - 12); k <= std::min(n - 1, i + 12); ++k, ++count) sum += db[static_cast<size_t>(k)];
                out[static_cast<size_t>(i)] = db[static_cast<size_t>(i)] - sum / static_cast<float>(count);
            }
            return out;
        }
    }

    void Editor::Listener::feed(const Grid& raw, const double dt) {
        heard_s += dt;
        const auto warm = dt / std::max(dt, heard_s); // while young, every average is a plain mean
        const auto k_avg = static_cast<float>(std::max(1.0 - std::exp(-dt / 25.0), warm));
        const auto k_now = static_cast<float>(std::max(1.0 - std::exp(-dt / .06), warm));
        const auto k_seen = static_cast<float>(std::max(1.0 - std::exp(-dt / 10.0), warm));
        for (size_t i = 0; i < avg.size(); ++i) {
            avg[i] += k_avg * (raw[i] - avg[i]);
            now[i] += k_now * (raw[i] - now[i]);
        }
        // a peak: 3 dB or more above its octave and the highest point around. A resonance is a peak
        // that stays at one frequency while the notes change, so what counts is how often it is there.
        const auto above = aboveOctave(now);
        const auto n = static_cast<int>(above.size());
        Grid peak{};
        for (int i = 2; i < n - 2; ++i) {
            const auto e = above[static_cast<size_t>(i)];
            if (e >= 3.f && e >= above[static_cast<size_t>(i - 1)] && e >= above[static_cast<size_t>(i + 1)] && e >= above[static_cast<size_t>(i - 2)] && e >= above[static_cast<size_t>(i + 2)]) {
                for (int k = i - 1; k <= i + 1; ++k) peak[static_cast<size_t>(k)] = std::max(peak[static_cast<size_t>(k)], e); // a point's width of wobble is the same place
            }
        }
        for (size_t i = 0; i < presence.size(); ++i) {
            const auto there = peak[i] > 0.f;
            presence[i] += k_seen * ((there ? 1.f : 0.f) - presence[i]);
            if (there) stood[i] += std::max(k_seen, .05f) * (peak[i] - stood[i]);
        }
    }

    void Editor::setSuggest(const int mode) {
        suggest_mode_ = mode;
        suggest_ = mode != kSuggestOff;
        if (mode == kSuggestListening || mode == kSuggestOff) ghosts_.clear();
        if (mode == kSuggestListening) {
            suggest_heard_ = 0.0;
            if (!has_target_) { listener_.reset(); has_track_ = false; } // a fresh listen; with a target loaded it has been listening all along
        }
        ghost_clock_ = 0.0;
    }

    // reads the track's long-term picture and proposes a few moves. Never changes anything by itself.
    std::vector<Editor::Ghost> Editor::findSuggestions() const {
        std::vector<Ghost> out;
        if (!has_track_) return out;
        const auto n = Analyzer::kPoints;
        const auto cap = suggestCap();
        const auto taken = [this, &out](const float f) { // not where a band already is, or another suggestion
            for (const auto& b : model_.bands) if (std::abs(std::log2(b.freq / f)) < .35f) return true;
            for (const auto& gh : out) if (std::abs(std::log2(gh.freq / f)) < .5f) return true;
            return false;
        };
        // 1. resonances: peaks that were there most of the time
        const auto above = aboveOctave(listener_.avg);
        for (int pass = 0; pass < 3; ++pass) {
            int best = -1;
            float best_score = 0.f;
            for (int i = 3; i < n - 3; ++i) {
                const auto f = Analyzer::frequencyAt(i);
                const auto seen = listener_.presence[static_cast<size_t>(i)];
                if (f < 80.f || f > 10000.f || seen < .4f || taken(f)) continue;
                const auto steady = seen >= .6f;
                const auto excess = steady ? above[static_cast<size_t>(i)] : listener_.stood[static_cast<size_t>(i)];
                if (excess < (steady ? 2.5f : 6.f)) continue;
                const auto score = excess * seen;
                if (score > best_score) { best_score = score; best = i; }
            }
            if (best < 0) break;
            // settle on the top of the long-term peak near it
            for (int k = std::max(3, best - 2); k <= std::min(n - 4, best + 2); ++k) if (above[static_cast<size_t>(k)] > above[static_cast<size_t>(best)]) best = k;
            const auto seen = listener_.presence[static_cast<size_t>(best)];
            const auto steady = seen >= .6f;
            Ghost gh;
            gh.freq = gh.to_freq = Analyzer::frequencyAt(best);
            { // Q from how wide the peak really is: the -3 dB points of the long-term spectrum
                const auto top = powerToDb(listener_.avg[static_cast<size_t>(best)]);
                const auto edge = [&](const int dir) {
                    for (int k = best + dir; k > 0 && k < n - 1 && std::abs(k - best) <= 12; k += dir) {
                        const auto here = powerToDb(listener_.avg[static_cast<size_t>(k)]), before = powerToDb(listener_.avg[static_cast<size_t>(k - dir)]);
                        if (here <= top - 3.f) return static_cast<float>(k) - static_cast<float>(dir) * (top - 3.f - here) / std::max(.01f, before - here);
                    }
                    return static_cast<float>(best + dir * 12);
                };
                const auto lo = 20.f * std::pow(1000.f, edge(-1) / (n - 1)), hi = 20.f * std::pow(1000.f, edge(1) / (n - 1));
                gh.q = juce::jlimit(1.5f, 8.f, gh.freq / std::max(1.f, hi - lo));
            }
            const auto percent = juce::String(juce::roundToInt(seen * 20.f) * 5) + "%";
            if (steady) { // a third of the excess, in half-dB steps, from 1 dB to the cap
                gh.gain = -juce::jlimit(1.f, cap, std::round(above[static_cast<size_t>(best)] * .35f * 2.f) / 2.f);
                gh.why = "there " + percent + " of the time";
            } else { // it comes and goes: a band that only dips while it is there
                gh.range = -cap;
                gh.why = "comes and goes, there " + percent + " of the time";
            }
            out.push_back(gh);
        }
        // 2. rumble: energy under 35 Hz close to the level of the body of the track
        float low = 0.f, body = 0.f;
        int low_n = 0, body_n = 0;
        for (int i = 0; i < n; ++i) {
            const auto f = Analyzer::frequencyAt(i);
            // undo the analyser's display tilt (+4.5 dB per octave around 1 kHz) to compare real levels
            const auto level = track_db_[static_cast<size_t>(i)] - 4.5f * std::log2(f / 1000.f);
            if (f < 35.f) { low += level; ++low_n; }
            if (f > 100.f && f < 1000.f) { body += level; ++body_n; }
        }
        if (low_n > 0 && body_n > 0 && low / static_cast<float>(low_n) > body / static_cast<float>(body_n) - 6.f && !taken(30.f)) {
            Ghost gh;
            gh.freq = gh.to_freq = 30.f; gh.q = Model::defaultQ(4); gh.type = 4; gh.why = "rumble";
            out.push_back(gh);
        }
        // 3. with a reference loaded: the two widest differences still open
        if (has_gap_) {
            for (int pass = 0; pass < 2; ++pass) {
                int best = -1;
                for (int i = 0; i < n; ++i) {
                    const auto f = Analyzer::frequencyAt(i);
                    if (f < 60.f || f > 12000.f || std::abs(gap_[static_cast<size_t>(i)]) < 2.f || taken(f)) continue;
                    if (best < 0 || std::abs(gap_[static_cast<size_t>(i)]) > std::abs(gap_[static_cast<size_t>(best)])) best = i;
                }
                if (best < 0) break;
                Ghost gh;
                gh.freq = gh.to_freq = Analyzer::frequencyAt(best);
                gh.gain = std::round(juce::jlimit(-cap, cap, gap_[static_cast<size_t>(best)] * .5f) * 2.f) / 2.f;
                gh.q = .8f;
                gh.why = "toward the target";
                out.push_back(gh);
            }
        }
        return out;
    }

    bool Editor::nearGhost() const {
        for (const auto& gh : ghosts_) {
            if (gh.alpha > 0.f && pointer_.getDistanceFrom({fx(gh.freq), gy(juce::jlimit(-rangeDb(), rangeDb(), gh.gain))}) < 40.f) return true;
        }
        return false;
    }

    void Editor::updateGhosts(const double dt) {
        if (!suggest_) return;
        // Listen first: play about eight seconds, then the proposals appear and stay where they are
        if (suggest_mode_ == kSuggestListening && suggest_heard_ >= kCaptureSeconds) {
            ghosts_ = findSuggestions();
            for (auto& gh : ghosts_) { gh.id = next_ghost_++; gh.seen_s = 2.0; }
            suggest_mode_ = kSuggestHolding;
        }
        // nothing moves while the pointer is near a ghost, or while the mouse is down
        if (mouse_down_ || nearGhost()) return;
        if (suggest_mode_ == kSuggestLive) {
            ghost_clock_ += dt;
            if (ghost_clock_ >= .5) {
                const auto found = findSuggestions();
                for (auto& gh : ghosts_) gh.missing_s += ghost_clock_;
                for (const auto& f : found) {
                    Ghost* match = nullptr; // the same proposal as before if it is within a sixth of an octave
                    for (auto& gh : ghosts_) if (gh.type == f.type && (gh.range != 0.f) == (f.range != 0.f) && std::abs(std::log2(gh.freq / f.freq)) < 1.f / 6.f) match = &gh;
                    if (match == nullptr) {
                        ghosts_.push_back(f);
                        ghosts_.back().id = next_ghost_++;
                        continue;
                    }
                    match->to_freq = f.freq; match->gain = f.gain; match->range = f.range; match->q = f.q; match->why = f.why;
                    match->seen_s += ghost_clock_;
                    match->missing_s = 0.0;
                }
                ghost_clock_ = 0.0;
            }
            const auto k = static_cast<float>(1.0 - std::exp(-dt / 3.0));
            for (auto& gh : ghosts_) gh.freq *= std::exp2(std::log2(gh.to_freq / gh.freq) * k);
        }
        // two seconds of evidence to appear, three without it to go; both as fades
        for (auto& gh : ghosts_) {
            const auto show = gh.seen_s >= 2.0 && gh.missing_s < 3.0;
            gh.alpha = juce::jlimit(0.f, 1.f, gh.alpha + static_cast<float>(dt / (show ? .2 : .3)) * (show ? 1.f : -1.f));
        }
        std::erase_if(ghosts_, [](const Ghost& gh) { return gh.alpha <= 0.f && gh.missing_s >= (gh.seen_s >= 2.0 ? 3.0 : 1.0); });
    }

    void Editor::paintGhosts(juce::Graphics& g) {
        if (!suggest_) return;
        const auto rd = rangeDb();
        for (const auto& gh : ghosts_) {
            if (gh.alpha <= 0.f) continue;
            const auto x = fx(gh.freq), y = gy(juce::jlimit(-rd, rd, gh.gain));
            const auto hot = hovering(kGhost, gh.id);
            if (hot) { // what taking it would add to the curve
                Band b;
                b.type = gh.type; b.freq = gh.freq; b.q = gh.q; b.gain = gh.range != 0.f ? gh.gain + gh.range : gh.gain; b.order = Model::defaultOrder(gh.type);
                model_.response(b, ws_, db_);
                g.setColour(white(.07f));
                auto fill = curvePath(db_);
                fill.lineTo(screen_.getRight(), gy(0.f));
                fill.lineTo(screen_.getX(), gy(0.f));
                fill.closeSubPath();
                g.fillPath(fill);
                juce::Path dashed;
                const float dashes[] = {4.f, 3.f};
                juce::PathStrokeType(1.2f).createDashedStroke(dashed, curvePath(db_), dashes, 2);
                g.setColour(white(.7f));
                g.fillPath(dashed);
            }
            const auto col = white((hot ? .95f : .55f) * gh.alpha);
            juce::Path ring, dashed;
            ring.addEllipse(juce::Rectangle<float>(13.f, 13.f).withCentre({x, y}));
            const float dashes[] = {2.5f, 2.5f};
            juce::PathStrokeType(1.3f).createDashedStroke(dashed, ring, dashes, 2);
            g.setColour(rgb(0x090a0c, .8f * gh.alpha));
            g.fillEllipse(juce::Rectangle<float>(13.f, 13.f).withCentre({x, y}));
            g.setColour(col);
            g.fillPath(dashed);
            g.fillRect(x - 2.5f, y - .6f, 5.f, 1.2f);
            g.fillRect(x - .6f, y - 2.5f, 1.2f, 5.f);
            if (gh.range != 0.f) g.fillRect(x - .5f, y + 8.f, 1.f, std::abs(gy(gh.gain + gh.range) - gy(gh.gain)) - 8.f); // how far it would dip
            const auto place = gh.freq >= 1000.f ? juce::String(gh.freq / 1000.f, 1) + " kHz" : juce::String(juce::roundToInt(gh.freq / 5.f) * 5) + " Hz";
            const auto what = gh.type == 4 ? juce::String("low cut")
                              : gh.range != 0.f ? "dynamic " + signedDb(gh.range, 1) + " dB" : signedDb(gh.gain, 1) + " dB";
            const auto f = uiFont(9.f, "Semibold");
            text(g, what, x + 11.f, y + 3.5f, f, white((hot ? .95f : .6f) * gh.alpha));
            text(g, place + ", " + gh.why, x + 17.f + textWidth(f, what), y + 3.5f, uiFont(9.f), white((hot ? .7f : .38f) * gh.alpha));
            zone(juce::Rectangle<float>(30.f, 30.f).withCentre({x, y}), kGhost, gh.id);
        }
    }

    void Editor::acceptGhost(const Ghost& gh) {
        if (gh.id == 0) return;
        const auto band = model_.addBand(gh.freq, gh.gain, gh.type);
        if (band >= zlp::kBandNum) return;
        model_.setOnce(zlp::PQ::kID, band, gh.q);
        if (gh.range != 0.f) {
            model_.begin(zlp::PTargetGain::kID, band);
            model_.setRange(band, gh.range);
            model_.end(zlp::PTargetGain::kID, band);
        }
        std::erase_if(ghosts_, [&gh](const Ghost& o) { return o.id == gh.id; });
    }

    // ================================================================================ collision view
    void Editor::showClashMenu() {
        const auto others = shared::others(p_.shared_id_);
        juce::PopupMenu menu;
        menu.addSectionHeader("Show where this track collides with");
        for (size_t i = 0; i < others.size(); ++i) menu.addItem(static_cast<int>(i) + 10, others[i].name, true, others[i].id == clash_id_);
        if (others.empty()) menu.addItem(1, "Put Ont-EQ on another track first", false);
        menu.addSeparator();
        menu.addItem(2, "Off", clash_id_ != 0);
        menu.setLookAndFeel(&look_);
        menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(this).withMousePosition(), [safe = juce::Component::SafePointer(this), others](const int r) {
            if (safe == nullptr || r <= 0) return;
            if (r == 2) safe->setClash(0, {});
            if (r >= 10 && static_cast<size_t>(r - 10) < others.size()) safe->setClash(others[static_cast<size_t>(r - 10)].id, others[static_cast<size_t>(r - 10)].name);
            safe->invalidateAll();
        });
    }

    // choosing a track starts the hub listening to it and to this one; choosing none lets both go
    void Editor::setClash(const juce::uint32 id, const juce::String& name) {
        clash_id_ = id;
        clash_name_ = name;
        clash_watch_ = id != 0 ? shared::watch(id) : nullptr;
        mine_watch_ = clash_watch_ != nullptr ? shared::watch(p_.shared_id_) : nullptr;
        has_clash_ = has_mine_ = clash_line_set_ = clash_avg_set_ = false;
        clashes_.clear();
        clash_bands_ = {};
        clash_both_ = {};
        clash_quiet_.clear();
        clash_heard_ = 0.0;
        clash_note_until_ = 0.0;
        if (id != 0 && !has_target_ && !suggest_) { listener_.reset(); has_track_ = false; } // a fresh picture of this track
    }

    namespace {
        // A Tame band's threshold sits 14 dB above the level its detector usually reports (PluginProcessor::tameTick).
        // The detector follows peaks, which on noise-like material stand about 8 dB above that reported (block RMS)
        // level, and it starts to act one knee below the threshold: 8 + 4 dB, plus 2 dB of room, keeps the band at
        // rest on steady material.
        constexpr float kTameKnee = 4.f;

        float clashCentre(const int k) { return 40.f * std::exp2(static_cast<float>(k) / 3.f); }
    }

    // third-octave levels (dB of the mean power) of a spectrum on the analyser grid; `with_eq` adds the
    // EQ as it is when every dynamic band is fully engaged
    std::array<float, Editor::kClashBands> Editor::clashBands(const Grid& db, const bool with_eq) const {
        std::array<float, kClashBands> out{};
        for (int k = 0; k < kClashBands; ++k) {
            const auto i0 = Analyzer::pointAt(clashCentre(k) * std::exp2(-1.f / 6.f)), i1 = Analyzer::pointAt(clashCentre(k) * std::exp2(1.f / 6.f));
            double sum = 0.0;
            for (int i = i0; i <= i1; ++i) {
                auto v = db[static_cast<size_t>(i)];
                if (with_eq && !clash_eq_.empty()) v += clash_eq_[static_cast<size_t>(i) * (clash_eq_.size() - 1) / (Analyzer::kPoints - 1)];
                sum += std::pow(10.0, v * .1);
            }
            out[static_cast<size_t>(k)] = powerToDb(static_cast<float>(sum / (i1 - i0 + 1)));
        }
        return out;
    }

    // A clash is a stretch where both tracks are strong. It is judged on what this track will be with its
    // EQ: its spectrum before the EQ plus the EQ curve, every dynamic band at the end of its range. So a
    // cut that is already there counts, and a stretch that has been tamed stops being proposed. (Before,
    // the score came from this track's output and ignored the EQ in place: a zone never counted as done.)
    void Editor::scoreClash() {
        clash_eq_.assign(ws_.size(), 0.f);
        for (const auto& b : model_.bands) {
            const auto& c = curves_[b.idx];
            if (!b.on() || !c.valid || c.db.size() != clash_eq_.size()) continue;
            const auto& src = b.dynamic && b.hasGain() && c.target.size() == clash_eq_.size() ? c.target : c.db;
            for (size_t i = 0; i < clash_eq_.size(); ++i) clash_eq_[i] += src[i];
        }
        const auto before = clashBands(track_db_, false), mine = clashBands(track_db_, true), other = clashBands(clash_avg_, false);
        // "its own level" is its third strongest band: one ringing note must not make the rest look quiet
        const auto reference = [](std::array<float, kClashBands> v) {
            std::ranges::nth_element(v, v.begin() + 2, std::greater{});
            return v[2];
        };
        const auto ref_m = reference(before), ref_o = reference(other); // this track's level is taken before the EQ: cutting must not move the yardstick
        const auto sat = [](const float v) { return juce::jlimit(0.f, 1.f, v); };
        for (int k = 0; k < kClashBands; ++k) {
            auto score = sat((mine[static_cast<size_t>(k)] - ref_m + 6.f) / 6.f) * sat((other[static_cast<size_t>(k)] - ref_o + 8.f) / 6.f);
            for (const auto& q : clash_quiet_) if (clashCentre(k) >= q.lo && clashCentre(k) <= q.hi) score = 0.f; // just tamed: let the change settle
            clash_bands_[static_cast<size_t>(k)].score = score;
        }
    }

    void Editor::updateClash(const double dt) {
        // (a new Tame band's threshold is measured by the plugin, not here: PluginProcessor::tameTick)
        if (clash_id_ == 0) return;
        Grid fast{};
        if (!clash_fed_) {
            has_clash_ = clash_watch_ != nullptr && clash_watch_->read(clash_fast_, clash_db_);
            if (mine_watch_ != nullptr) mine_watch_->read(fast, mine_db_);
        }
        has_mine_ = has_track_; // this track: its long-term spectrum before the EQ (the listener keeps it while Clash is on)
        if (!has_clash_) clash_line_set_ = false;
        else if (!clash_line_set_) { clash_line_ = clash_fast_; clash_line_set_ = true; }
        else { // the line glides to the newest analysis every frame
            const auto k = static_cast<float>(1.0 - std::exp(-dt / .06));
            for (size_t i = 0; i < clash_line_.size(); ++i) clash_line_[i] += (clash_fast_[i] - clash_line_[i]) * k;
        }
        const auto listening = has_clash_ && has_mine_;
        const auto playing = audible(raw_pre_);
        if (listening) {
            if (!clash_avg_set_) { clash_avg_ = clash_db_; clash_avg_set_ = true; }
            const auto k = static_cast<float>(1.0 - std::exp(-dt / 6.0));
            for (size_t i = 0; i < clash_avg_.size(); ++i) clash_avg_[i] += (clash_db_[i] - clash_avg_[i]) * k;
        }
        if (listening && playing) { // the evidence: how much of the time both tracks are busy in a band at the same moment
            clash_heard_ += dt;
            Grid now{};
            for (size_t i = 0; i < now.size(); ++i) now[i] = powerToDb(listener_.now[i]);
            const auto m = clashBands(now, false), o = clashBands(clash_fast_, false), mref = clashBands(track_db_, false), oref = clashBands(clash_avg_, false);
            auto rm = mref, ro = oref;
            std::ranges::nth_element(rm, rm.begin() + 2, std::greater{});
            std::ranges::nth_element(ro, ro.begin() + 2, std::greater{});
            const auto kq = static_cast<float>(std::max(1.0 - std::exp(-dt / 10.0), dt / std::max(dt, clash_heard_)));
            for (size_t b = 0; b < clash_both_.size(); ++b) clash_both_[b] += kq * ((m[b] > rm[2] - 6.f && o[b] > ro[2] - 8.f ? 1.f : 0.f) - clash_both_[b]);
            for (auto& q : clash_quiet_) q.left -= dt;
            std::erase_if(clash_quiet_, [](const Quiet& q) { return q.left <= 0.0; });
        }
        // nothing moves under the pointer: a zone you are about to click stays where it is
        if (drag_zone_ == kClash || hover_.zone == kClash) return;

        if (listening) scoreClash();
        for (auto& b : clash_bands_) {
            if (!listening) b.score = 0.f;
            b.held += dt;
            // two thresholds and a minimum hold of a second: a band on the edge does not flicker. Below .6 nothing is worth showing.
            const auto want = b.on ? b.score >= .45f : b.score >= .6f;
            if (want != b.on && (b.held >= 1.0 || b.score <= 0.f)) { b.on = want; b.held = 0.0; }
        }
        // runs of neighbouring bands are the zones the analysis wants
        struct Want { float lo, hi, centre, strength, both; bool used; };
        std::vector<Want> wants;
        for (int k = 0; k < kClashBands; ++k) {
            if (!clash_bands_[static_cast<size_t>(k)].on) continue;
            int end = k;
            float weight = 0.f, centre = 0.f, both = 0.f;
            for (; end < kClashBands && clash_bands_[static_cast<size_t>(end)].on; ++end) {
                const auto w = std::max(.05f, clash_bands_[static_cast<size_t>(end)].score);
                weight += w;
                centre += w * static_cast<float>(end);
                both += clash_both_[static_cast<size_t>(end)];
            }
            wants.push_back({40.f * std::exp2((static_cast<float>(k) - .5f) / 3.f), 40.f * std::exp2((static_cast<float>(end) - .5f) / 3.f),
                             40.f * std::exp2(centre / weight / 3.f), weight, both / static_cast<float>(end - k), false}); // strength = score x width
            k = end;
        }
        // what taking a zone would do: deepen the band that is already there, or add one. Never a second band
        // within a third of an octave, never more than 6 dB in total; a zone that can take no more is not offered.
        const auto offer = [this](Clash& z) {
            const auto at = static_cast<size_t>(juce::jlimit(0, static_cast<int>(clash_eq_.size()) - 1, juce::roundToInt(std::log(z.to_centre / 20.f) / std::log(1000.f) * static_cast<float>(clash_eq_.size() - 1))));
            const auto cut_now = clash_eq_.empty() ? 0.f : std::max(0.f, -clash_eq_[at]);
            z.cut = std::min(3.f, kTameBudget - cut_now);
            z.band = zlp::kBandNum;
            float nearest = 1.f / 3.f;
            const Band* near_band = nullptr;
            for (const auto& b : model_.bands) if (std::abs(std::log2(b.freq / z.to_centre)) < nearest) { nearest = std::abs(std::log2(b.freq / z.to_centre)); near_band = &b; }
            if (near_band != nullptr) {
                if (near_band->type != 0) return false; // a cut or a shelf of the user's own sits here: leave it to them
                if (near_band->dynamic && near_band->range() > 0.f) return false; // an upward band of theirs: not to be turned into a cut
                z.band = near_band->idx;
            }
            return z.cut >= .5f;
        };
        for (auto& z : clashes_) { // a zone follows the run that overlaps it
            const auto was = z.alive;
            z.alive = false;
            for (auto& w : wants) {
                if (w.used || w.hi < z.to_lo || w.lo > z.to_hi) continue;
                w.used = true;
                z.to_lo = w.lo; z.to_hi = w.hi; z.to_centre = w.centre; z.strength = w.strength + 1.f; z.both = w.both; // one already shown keeps its place
                z.alive = offer(z);
                break;
            }
            if (was && !z.alive && listening) { // it went because of the EQ now in place: say so
                clash_note_ = "No clash left around " + (z.centre >= 1000.f ? juce::String(z.centre / 1000.f, 1) + " kHz" : juce::String(juce::roundToInt(z.centre / 10.f) * 10) + " Hz");
                clash_note_until_ = clock_ + 4.0;
            }
        }
        for (const auto& w : wants) {
            if (w.used) continue;
            Clash z{next_clash_, w.lo, w.hi, w.centre, w.lo, w.hi, w.centre, 0.f, w.strength, true};
            z.both = w.both;
            if (!offer(z)) continue;
            ++next_clash_;
            clashes_.push_back(z);
        }
        // the three strongest stay; the rest fade
        auto ranked = clashes_;
        std::ranges::sort(ranked, [](const Clash& a, const Clash& b) { return a.alive != b.alive ? a.alive : a.strength > b.strength; });
        for (size_t i = 3; i < ranked.size(); ++i) for (auto& z : clashes_) if (z.id == ranked[i].id) z.alive = false;
        const auto edge = static_cast<float>(1.0 - std::exp(-dt / .25)), slow = static_cast<float>(1.0 - std::exp(-dt / 1.0));
        const auto glide = [](float& v, const float to, const float k) { v *= std::exp2(std::log2(to / v) * k); };
        for (auto& z : clashes_) {
            glide(z.lo, z.to_lo, edge);
            glide(z.hi, z.to_hi, edge);
            glide(z.centre, z.to_centre, slow);
            z.alpha = juce::jlimit(0.f, 1.f, z.alpha + static_cast<float>(dt / .2) * (z.alive ? 1.f : -1.f));
        }
        std::erase_if(clashes_, [](const Clash& z) { return !z.alive && z.alpha <= 0.f; });
    }

    void Editor::paintClash(juce::Graphics& g) {
        if (clash_id_ == 0) return;
        const auto say = [&](const juce::String& s) {
            text(g, s, screen_.getCentreX(), screen_.getY() + 52.f, uiFont(10.f), kAmber.withAlpha(.7f), juce::Justification::horizontallyCentred);
        };
        if (!has_clash_) {
            say("Waiting for audio on " + clash_name_);
            return;
        }
        g.setColour(kAmber.withAlpha(.55f));
        g.strokePath(spectrumLine(clash_line_, skin_ == 0 ? 40.f : 30.f), juce::PathStrokeType(1.2f));
        auto shown = 0;
        for (const auto& c : clashes_) shown += c.alpha > 0.f ? 1 : 0;
        if (shown == 0) { // nothing to propose: say why
            if (clock_ < clash_note_until_) say(clash_note_);
            else if (!has_mine_) say("Play this track: Clash is listening");
            else if (!clash_quiet_.empty()) say("Tamed. Listening again before proposing more");
            else if (clash_heard_ > 3.0) say("No clashes worth fixing");
        }
        for (const auto& c : clashes_) {
            if (c.alpha <= 0.f) continue;
            // settled edges sit on whole pixels; moving ones glide
            const auto settle = [](const float now, const float to, const float x) { return std::abs(std::log2(to / now)) < .004f ? std::round(x) : x; };
            const auto x0 = settle(c.lo, c.to_lo, fx(c.lo)), x1 = settle(c.hi, c.to_hi, fx(c.hi));
            g.setColour(kAmber.withAlpha(.07f * c.alpha));
            g.fillRect(x0, screen_.getY(), x1 - x0, screen_.getHeight());
            g.setColour(kAmber.withAlpha(.35f * c.alpha));
            g.fillRect(x0, screen_.getY(), 1.f, screen_.getHeight());
            g.fillRect(x1, screen_.getY(), 1.f, screen_.getHeight());
            // one click: a cut that only works while this track is busy in this stretch. The label
            // follows the zone's slow centre, in round numbers, so it holds still enough to press.
            const auto f = uiFont(9.5f, "Semibold");
            const auto round_hz = c.centre >= 1000.f ? std::round(c.centre / 100.f) * 100.f : std::round(c.centre / 10.f) * 10.f;
            const auto s = "Tame " + (round_hz >= 1000.f ? juce::String(round_hz / 1000.f, 1) + " kHz" : juce::String(juce::roundToInt(round_hz)) + " Hz")
                           + (c.band < zlp::kBandNum ? " more" : "");
            const auto w = textWidth(f, s) + 18.f;
            const juce::Rectangle<float> pill{juce::jlimit(screen_.getX() + 4.f, screen_.getRight() - w - 4.f, fx(c.centre) - w * .5f), screen_.getY() + 44.f, w, 20.f};
            const auto hot = hovering(kClash, c.id);
            g.setColour(kAmber.withAlpha((hot ? 1.f : .85f) * c.alpha));
            g.fillRoundedRectangle(pill, 10.f);
            text(g, s, pill.getCentreX(), pill.getCentreY() + 3.5f, f, rgb(0x1a1400, c.alpha), juce::Justification::horizontallyCentred);
            // the evidence, under the button
            text(g, "both loud here " + juce::String(juce::roundToInt(c.both * 20.f) * 5) + "% of the time", pill.getCentreX(), pill.getBottom() + 13.f, uiFont(9.f),
                 kAmber.withAlpha(.75f * c.alpha), juce::Justification::horizontallyCentred);
            if (c.alive) zone(pill.expanded(3.f, 5.f), kClash, c.id);
        }
    }

    // Takes a zone: 3 dB of dynamic cut (less if the stretch's 6 dB are nearly used). A bell that is already
    // there is deepened; otherwise one is added. The band is keyed by this track's own level in the stretch
    // (the engine cannot hear the other track without the host's side-chain): it tames, it does not duck.
    void Editor::duckClash(const Clash& c) {
        if (c.id == 0 || c.cut < .5f) return;
        touched("Clash tamed");
        const auto* existing = model_.find(c.band);
        if (existing != nullptr && existing->dynamic && existing->range() > 0.f) return; // never deepen an upward band (it was not offered)
        if (existing != nullptr && existing->type == 0) {
            const auto was_dynamic = existing->dynamic;
            const auto band = existing->idx;
            model_.begin(zlp::PTargetGain::kID, band);
            model_.setRange(band, juce::jlimit(-kTameBudget, 0.f, (was_dynamic ? existing->range() : 0.f) - c.cut));
            model_.end(zlp::PTargetGain::kID, band);
            if (!was_dynamic) { // it was a plain band: it gets a measured threshold like a new one
                model_.setOnce(zlp::PDynamicLearn::kID, band, 0.f);
                model_.setOnce(zlp::PThreshold::kID, band, 0.f);
                p_.addTameCalibration(band);
            }
        } else {
            const auto band = model_.addBand(c.centre, 0.f, 0);
            if (band >= zlp::kBandNum) return;
            model_.setOnce(zlp::PQ::kID, band, juce::jlimit(.7f, 6.f, c.centre / std::max(1.f, c.hi - c.lo)));
            model_.begin(zlp::PTargetGain::kID, band);
            model_.setRange(band, -c.cut); // sits flat, dips when this stretch gets busy
            model_.end(zlp::PTargetGain::kID, band);
            model_.setOnce(zlp::PDynamicLearn::kID, band, 0.f); // not the automatic threshold: see updateClash
            model_.setOnce(zlp::PThreshold::kID, band, 0.f);    // at rest until its level has been measured
            model_.setOnce(zlp::PKneeW::kID, band, kTameKnee);
            p_.addTameCalibration(band);
        }
        clash_quiet_.push_back({c.to_lo, c.to_hi, 10.0}); // ten seconds of playback before this stretch is judged again
        for (int k = 0; k < kClashBands; ++k) if (clashCentre(k) >= c.to_lo && clashCentre(k) <= c.to_hi) clash_bands_[static_cast<size_t>(k)] = {};
        std::erase_if(clashes_, [&c](const Clash& z) { return z.id == c.id; });
        model_.refresh();
    }
}
