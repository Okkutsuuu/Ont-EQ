// Ont-EQ editor: one component that paints the whole interface in a 1180 x 720 design space and
// does its own hit-testing. Aurora (mixing) and Instrument (mastering) are two views of the same model.
// Written from scratch. Part of a derivative of ZLEqualizer (AGPLv3).
#pragma once

#include <juce_audio_processors/juce_audio_processors.h>

#include <random>

#include "core.hpp"

namespace ont {
    class Editor final : public juce::AudioProcessorEditor, private juce::Timer {
    public:
        static constexpr float kW = 1180.f, kH = 720.f;

        explicit Editor(PluginProcessor& p);

        ~Editor() override;

        void paint(juce::Graphics& g) override;

        void mouseMove(const juce::MouseEvent& e) override;

        void mouseExit(const juce::MouseEvent&) override {
            pointer_ = {-1.f, -1.f};
            setHover(nullptr);
            updatePreview(); // the band preview goes with the pointer
        }

        void mouseDown(const juce::MouseEvent& e) override;

        void mouseDrag(const juce::MouseEvent& e) override;

        void mouseUp(const juce::MouseEvent& e) override;

        void mouseDoubleClick(const juce::MouseEvent& e) override;

        void mouseWheelMove(const juce::MouseEvent& e, const juce::MouseWheelDetails& w) override;

        bool keyPressed(const juce::KeyPress& key) override;

        // 0 = Aurora, 1 = Instrument (used by tests and screenshots too)
        void setSkin(int skin);

        Model& model() { return model_; }

        // drives the interface the way the mouse does and checks the results; returns the failure count
        int uiTest();

        // screenshot mode: "instrument", "blind" or "help"
        void demo(const juce::String& what);

        // one animation step: `dt` seconds have passed since the last one. The timer (later the
        // screen's vertical blank) calls this; tests call it to move time forward by hand.
        void tick(double dt);

        // the pointer is at `pos` (design coordinates); what mouseMove does
        void pointerAt(juce::Point<float> pos);

        // benchmark: one frame as the screen would ask for it. Moves time on by `dt`, then paints only
        // what that invalidated into `image` (at twice the window's size). Returns the milliseconds
        // the tick and the paint took, and the share of the window that was painted.
        std::array<double, 3> benchFrame(double dt, juce::Image& image);

    private:
        // everything clickable registers a zone while it is painted
        enum Zone {
            kNone, kSkin, kUndo, kRedo, kAB, kCompare, kMode, kAnalyzer, kRange, kNode, kGraph,
            kDockFreq, kDockGain, kDockQ, kDockDyn, kDockType, kDockSlope, kDockChannel, kDockPrev, kDockNext,
            kDockSolo, kDockPower, kDockDelete,
            // Instrument
            kEdit, kTool, kModSelect, kModAdd, kModType, kModPower, kModFreq, kModGain, kModQ, kModChannel, kModDyn,
            kModRange, kModThresh, kModAttack, kModRelease, kModNote, kModPhase, kPhase,
            // shared extras
            kPresetPrev, kPresetNext, kPresetName, kTopSolo, kTopGear, kHelp, kDockGear, kBlind, kOutGain,
            // dynamics (dynamics.cpp)
            kRangeHandle, kThreshBar, kOpt, kBandOpt, kTrayAtt, kTrayRel, kView,
            // features (features.cpp)
            kHistory, kTools, kGhost, kClash,
            // gestures that are not a control (input.cpp): never registered as a zone
            kLasso, kPull, kSoloHold,
            // the rest of the engine (more.cpp)
            kPar, kListen, kPanMode, kSideType, kFineToggle, kPiano
        };

        struct Hit { juce::Rectangle<float> r; Zone zone; int index; };

        // LUMEN_FRAMELOG=1: records how evenly ticks arrive, how long each paint takes and how much
        // of the window it covers; the percentiles are printed when the window closes.
        struct FrameLog {
            const bool on = juce::SystemStats::getEnvironmentVariable("LUMEN_FRAMELOG", {}).isNotEmpty();
            std::vector<float> tick_ms, paint_ms, clip, analyse_ms, work_ms;
            double last_tick{0.0}, shown_at{0.0};
            juce::String shown;

            void report() const;
        } frame_log_;

        double clock_{0.0}; // seconds of interface time: the sum of every tick's dt
        double last_timer_ms_{0.0}, last_vblank_s_{0.0}, last_vblank_ms_{0.0};
        double analysis_wait_{0.0};
        static constexpr double kAnalysisRate = 60.0; // new spectra per second at most; the screen may refresh faster

        void onVBlank(double timestamp_s);

        PluginProcessor& p_;
        Look look_; // menus, the typing field and dialogs draw with the interface's own tokens
        std::unique_ptr<juce::AlertWindow> dialog_;
        Model model_;
        Analyzer analyzer_;
        Grid raw_pre_{};              // the newest analysis frame of the input, both channels: what Suggest and the target hear
        Grid raw_show_{}, raw_post_{}; // the newest frame of the input and of the output on the channel the analyser shows
        Spectrum pre_, post_;         // what is drawn: those frames, smoothed over time

        // the analyser listens to the selected band's channel: a Side band shows the side signal
        int analyzerChannel() const {
            const auto* b = model_.find(model_.selected);
            return b != nullptr ? b->channel : 0;
        }

        // the spectrum as a smooth line across the graph: 0 dB at `top` px under the screen's top edge
        juce::Path spectrumLine(const Grid& db, float top) const;
        // The window is painted in regions. A repaint that does not reach a region skips it, and the
        // region keeps the zones it registered the last time it was painted.
        enum Region { kRegTop, kRegStrip, kRegSide, kRegScreen, kRegRead, kRegMods, kRegOver, kRegCount };
        std::array<std::vector<Hit>, kRegCount> hits_;
        std::array<juce::Rectangle<float>, kRegCount> region_rect_{};
        std::array<bool, kRegCount> leds_{}; // a lit, breathing light was drawn in the region
        size_t region_{kRegTop};
        juce::Graphics* painting_{nullptr};             // the paint in progress: asked which regions it has to cover
        Hit hover_{{}, kNone, 0};                       // the control under the pointer
        Hit pressed_{{}, kNone, 0};                     // the button the mouse is held on: drawn pushed in

        // starts painting a region; false when nothing of it needs painting
        bool enter(Region r);

        // where the graph and the regions are, for the current skin
        void layout();

        // asks for a part of the window (design coordinates) to be painted again
        void invalidate(juce::Rectangle<float> r);

        void invalidateAll();

        std::vector<Hit> allHits() const;

        bool ledsOn() const { return std::ranges::any_of(leds_, [](const bool b) { return b; }); }

        // LUMEN_BENCH=frames: the benchmark drives the ticks and paints what each one invalidated
        bool bench_driven_{false};
        juce::RectangleList<int> bench_dirty_;

        // everything outside the graph that can change without a click here (the host switches the
        // mode, an automation moves the output gain): when this number changes, the window is repainted
        juce::int64 chromeStamp() const;

        juce::int64 chrome_stamp_{0};

        // LUMEN_FPS=1: frame interval and paint time, shown in the top bar
        const bool fps_on_ = juce::SystemStats::getEnvironmentVariable("LUMEN_FPS", {}).isNotEmpty();
        double fps_tick_ms_{0.0}, fps_paint_ms_{0.0}, fps_shown_at_{0.0};
        juce::String fps_text_;
        int skin_{0}, analyzer_mode_{1}, range_idx_{2};
        juce::Rectangle<float> screen_;
        std::array<float, 2> meter_{};

        // ---- selection and gestures (input.cpp) ---------------------------------------------------
        // model_.selected is the band the dock shows; selection_ holds every selected band, it included
        std::vector<size_t> selection_;

        bool isSelected(size_t idx) const { return std::ranges::find(selection_, idx) != selection_.end(); }

        void selectOnly(size_t idx);

        void toggleSelect(size_t idx);

        void selectRange(size_t from, size_t to);

        void pruneSelection();

        // the bands a gesture on `band` acts on: the whole selection when the band is part of it
        std::vector<size_t> targets(size_t band) const;

        // every band a drag moves, as it was when the drag began
        struct Start { size_t idx; int type; float freq, gain, q, target; bool dynamic; };
        std::vector<Start> drag_start_;
        juce::ModifierKeys press_mods_;
        bool drag_q_{false}, press_was_selected_{false};
        int drag_axis_{0}; // Alt: 0 not decided yet, 1 frequency only, 2 gain or Q only
        juce::Point<float> lasso_to_;
        std::vector<size_t> lasso_base_;
        size_t born_band_{zlp::kBandNum}; // the band the last click made, so the second click of a double-click leaves it alone
        double born_at_{-10.0};
        bool solo_was_on_{false};

        void captureStarts(size_t band);

        void beginNodeDrag(juce::Point<float> pos, juce::ModifierKeys mods);

        void moveNodes(juce::Point<float> pos, juce::ModifierKeys mods);

        void endStarts(bool freq_gain_q);

        // what a click at `pos` on the graph makes: its shape follows the place
        Band bandAt(juce::Point<float> pos, bool from_curve) const;

        size_t createBand(juce::Point<float> pos, juce::ModifierKeys mods, bool from_curve);

        void backgroundClick(juce::Point<float> pos, juce::ModifierKeys mods);

        void cycleShape(size_t band);

        void cycleSlope(size_t band, int step);

        void deleteSelection();

        // bands as text on the clipboard, so they paste into any instance
        juce::String bandsAsText(const std::vector<size_t>& bands) const;

        std::vector<size_t> bandsFromText(const juce::String& text);

        void splitBand(size_t band, bool mid_side);

        void showDisplayMenu(juce::Point<float> pos);

        void nudge(float octaves, float db);

        bool clickCreates() const { return static_cast<bool>(p_.ont_extra_.getProperty("click_creates", true)); }

        // the band a click here would make, drawn faintly under the pointer
        std::vector<float> preview_db_;
        bool preview_on_{false};

        void updatePreview();

        // drag state
        Zone drag_zone_{kNone};
        size_t drag_band_{zlp::kBandNum};
        float drag_a_{0.f}, drag_b_{0.f};
        juce::Point<float> drag_from_;

        // Every band's response on the graph's 400 x positions, worked out when the band changes (in
        // the tick, not while painting), and the whole EQ as each channel gets it.
        std::vector<float> ws_, db_;
        struct Curve { Band band{}; float scale{-1.f}, live_gain{1e9f}; bool gain_q{false}, valid{false}; std::vector<float> db, target, live; };
        std::array<Curve, zlp::kBandNum> curves_;
        std::array<std::vector<float>, 5> sums_; // stereo bands only, then with the Left, Right, Mid and Side bands
        std::array<bool, 5> has_channel_{};      // some band is on that channel
        std::vector<Band> curve_bands_;
        double curve_sr_{0.0};
        bool curve_visual_{true};

        void updateCurves();

        // the channel whose curve is the thick white one: the selected band's, else Mid or Left when
        // bands are split that way, else the plain stereo sum
        int mainChannel() const;

        const std::vector<float>& sum() const { return sums_[static_cast<size_t>(mainChannel())]; }

        // the screen's still parts (ground, grid) are drawn once per skin, range and pixel scale
        juce::Image screen_cache_;
        int screen_cache_skin_{-1}, screen_cache_range_{-1};
        float screen_cache_scale_{0.f};

        void paintScreenGround(juce::Graphics& g);

        // the dock's body (soft shadow, gradients, coloured edge) is rendered once per colour and pixel scale
        juce::Image dock_cache_;
        juce::uint32 dock_cache_colour_{0};
        float dock_cache_scale_{0.f};
        bool dock_top_{false}; // the dock moves to the top while the selected node sits where it would be
        double live_sum_{0.0};

        // Instrument
        int edit_channel_{0}; // channel new bands are born on: 0 stereo, 3 mid, 4 side
        float peak_hold_{0.f};

        bool stepped() const { return static_cast<bool>(p_.ont_extra_.getProperty("stepped", false)); }

        // value drags: every draggable number is one of these kinds, whichever skin shows it
        static Zone kindOf(Zone z);

        static const char* idOf(Zone kind);

        static float valueOf(Zone kind, const Band& b);

        void beginValue(Zone kind, size_t band, juce::Point<float> pos);

        void applyValue(Zone kind, size_t band, float value);

        void showChannelMenu(size_t band);

        // phase per band (zlp::BandPhase). Applies to the selection the band belongs to; dynamic bands are left alone.
        void setPhase(size_t band, int phase);

        // the chip on a module: follow the mode, then the other phase, then the mode's own phase held
        void cyclePhase(size_t band);

        // the band panel's PRE-RING and LATENCY readouts. Only linear-phase bands ring before a transient, so
        // PRE-RING is "none" without one although the Linear Phase mode keeps its latency.
        juce::String preRingText() const;

        juce::String latencyText() const;

        void paintResponses(juce::Graphics& g, bool fills);

        // ---- live dynamics (dynamics.cpp) ------------------------------------------------------------
        std::array<float, zlp::kBandNum> live_gain_{}, live_side_{};
        bool inst_visual_{true};
        juce::Rectangle<float> tray_rect_;

        // Aurora always animates; Instrument only in its Visual version
        bool visual() const { return skin_ == 0 || inst_visual_; }

        float pulse() const;

        // a spectral band is worked by its own stage: its level, threshold and reduction come from there
        bool spectral(const Band& b) const { return b.dynamic && model_.raw(zlp::PSpectralON::kID, b.idx) > .5f; }

        float thresholdAbs(const Band& b) const;

        float activity(const Band& b) const;

        void liveTick(double dt);

        void ledButton(juce::Graphics& g, juce::Rectangle<float> r, const juce::String& name, bool on, Zone z, int index, bool enabled = true);

        void paintOptions(juce::Graphics& g, float x, float y, float cell_w, int columns);

        void threshBar(juce::Graphics& g, juce::Rectangle<float> r, const Band& b);

        void envGlyph(juce::Graphics& g, juce::Rectangle<float> r, const Band& b, bool attack);

        void paintTray(juce::Graphics& g, const Band& b, float cx, float dock_y, float dock_h, float lift);

        void paintNodeDynamics(juce::Graphics& g, const Band& b, float x, float y, bool selected);

        void toggleOption(int index);

        void toggleBandOption(size_t band, int option);

        // ---- features (features.cpp) ---------------------------------------------------------------
        // history: every finished change is a step you can go back to, with a name
        // (kept in the processor: closing the window must not clear it)
        std::vector<PluginProcessor::OntStep>& history_{p_.ont_history_};
        int& history_at_{p_.ont_history_at_};
        std::vector<Band> prev_bands_;
        int prev_structure_{0};

        // only the user's own changes become steps: host automation moving a parameter must not
        bool history_dirty_{false};
        juce::String history_hint_;

        void touched(const juce::String& hint = {}) {
            history_dirty_ = true;
            if (hint.isNotEmpty()) history_hint_ = hint;
        }

        void historyTick();

        void historyJump(int index);

        void loadedAsStep(const juce::String& label);

        void showHistoryMenu();

        // hold a node still to hear only that band
        double press_clock_{0.0};
        bool press_moved_{false}, hold_solo_{false};

        void holdTick();

        // the wheel: one scroll, however many events it arrives in, is one gesture and one history step
        struct WheelGesture {
            Zone kind{kNone};   // kNone: no scroll going on
            bool trade{false};  // gain against dynamic range
            size_t band{zlp::kBandNum};
            struct Item { size_t band; float value, other; };
            std::vector<Item> items; // the running, unrounded value of every band it moves
            float steps{0.f};        // whole steps not yet taken (slopes)
            double until{0.0};
        } wheel_;

        void endWheel();

        // What Suggest and the reference target know about this track (before the EQ): gathered only
        // while there is sound, over tens of seconds, so a sung note is not mistaken for a resonance.
        struct Listener {
            Grid avg{};      // power average of the last 25 s of sound (a plain mean while it warms up)
            Grid now{};      // power average of the last 60 ms: what counts as a peak right now
            Grid presence{}; // how much of the last 10 s of sound each point was a peak (0 to 1)
            Grid stood{};    // how far above its octave it stood while it was one, in dB
            double heard_s{0.0};

            void reset() { *this = {}; }

            void feed(const Grid& raw, double dt);
        } listener_;

        // suggestions: ghost nodes for what the analysis would fix. A ghost is a tracked object: it needs
        // evidence to appear, moves slowly, fades, and holds still while the pointer is near.
        struct Ghost {
            int id{0};
            float freq{1000.f}, gain{0.f}, q{1.f};
            int type{0};
            float range{0.f}; // not 0: a dynamic band that rests at `gain` and moves by this much
            juce::String why;
            float to_freq{1000.f}, alpha{0.f};
            double seen_s{0.0}, missing_s{0.0};
        };
        enum Suggest { kSuggestOff, kSuggestListening, kSuggestHolding, kSuggestLive };
        static constexpr double kCaptureSeconds = 8.0;
        int suggest_mode_{kSuggestOff};
        bool suggest_{false}; // any mode but off
        double suggest_heard_{0.0}, ghost_clock_{0.0};
        std::vector<Ghost> ghosts_;
        int next_ghost_{1};
        Ghost ghost_press_{}; // the ghost under the pointer when the mouse went down
        bool mouse_down_{false};

        void setSuggest(int mode);

        // one analysis frame of the track with sound in it
        void hear(const Grid& raw, double dt);

        float suggestCap() const { return skin_ == 1 ? 1.5f : 3.f; } // the deepest cut Suggest proposes, in dB

        std::vector<Ghost> findSuggestions() const;

        void updateGhosts(double dt);

        bool nearGhost() const;

        void paintGhosts(juce::Graphics& g);

        void acceptGhost(const Ghost& ghost);

        // collision view: another Ont-EQ instance's spectrum over this one, and where the two fight.
        // A zone is a tracked object: it keeps its identity while the analysis moves under it, its
        // edges and its centre move slowly, and it fades in and out.
        static constexpr int kClashBands = 25; // third octaves from 40 Hz to 10 kHz
        struct Clash {
            int id{0};
            float lo{0.f}, hi{0.f}, centre{0.f};          // as drawn
            float to_lo{0.f}, to_hi{0.f}, to_centre{0.f}; // where the analysis has it now
            float alpha{0.f}, strength{0.f};
            bool alive{true};
            float cut{3.f};                 // what taking it adds, in dB
            size_t band{zlp::kBandNum};     // the band it would deepen; none: it adds one
            float both{0.f};                // how much of the time both tracks were busy here (0 to 1)
        };
        static constexpr float kTameBudget = 6.f; // the most a stretch may be cut in total, whatever the number of bands
        Grid clash_avg_{};                              // the other track's level, averaged longer than the hub's 2.5 s
        std::array<float, kClashBands> clash_both_{};   // per band: the share of the time both were busy
        double clash_heard_{0.0};
        bool clash_avg_set_{false}, clash_fed_{false};  // (clash_fed_: a test supplies the spectra instead of the hub)
        struct Quiet { float lo, hi; double left; };    // a stretch just tamed is left alone for this much more playback
        std::vector<Quiet> clash_quiet_;
        juce::String clash_note_;
        double clash_note_until_{0.0};
        std::vector<float> clash_eq_; // the EQ as it is when every dynamic band is at the end of its range

        std::array<float, kClashBands> clashBands(const Grid& db, bool with_eq) const;
        struct ClashBand { float score{0.f}; bool on{false}; double held{10.0}; };
        std::array<ClashBand, kClashBands> clash_bands_{};
        juce::uint32 clash_id_{0};
        juce::String clash_name_;
        std::unique_ptr<shared::Watch> clash_watch_, mine_watch_; // while these live, the hub analyses both tracks
        Grid clash_db_{}, mine_db_{}; // each track's 2.5 s power average, in dB
        Grid clash_fast_{};           // the other track as the hub last heard it
        Grid clash_line_{};           // the yellow line: moves toward clash_fast_ every frame
        bool has_clash_{false}, has_mine_{false}, clash_line_set_{false};
        std::vector<Clash> clashes_; // in the order they appeared
        int next_clash_{1};
        Clash clash_press_{};        // the zone under the pointer when the mouse went down

        void showClashMenu();

        void setClash(juce::uint32 id, const juce::String& name);

        void updateClash(double dt);

        void scoreClash();

        void paintClash(juce::Graphics& g);

        void duckClash(const Clash& zone);

        // reference target: the remaining difference, and bands that close it
        std::array<float, Analyzer::kPoints> gap_{};
        bool has_gap_{false}, matching_{false};

        void updateGap();

        float gapAt(float freq) const;

        void matchTarget(int bands);

        void paintTools(juce::Graphics& g, float x, float y);

        void featuresTick(double dt);

        // ---- extras (extras.cpp) ------------------------------------------------------------------
        std::unique_ptr<juce::TextEditor> edit_;
        Zone edit_kind_{kNone};
        size_t edit_band_{zlp::kBandNum};
        std::unique_ptr<juce::FileChooser> chooser_;

        // Background work (reading a reference file, fitting Match): run on this window's own thread and stopped and
        // waited for when the window closes, so no thread can still run the plugin's code after the host unloads it.
        std::shared_ptr<std::atomic<bool>> jobs_stop_{std::make_shared<std::atomic<bool>>(false)};
        juce::ThreadPool jobs_{1};
        bool help_{false};
        size_t solo_band_{zlp::kBandNum};
        juce::String preset_name_;

        // reference target: both spectra on the analyser's frequency grid, in dB
        std::array<float, Analyzer::kPoints> target_db_{}, track_db_{};
        bool has_target_{false}, has_track_{false}, loading_target_{false};
        juce::String target_name_;

        // blind test: 1 and 2 hide which is the EQ and which is the loudness-matched bypass
        static constexpr int kBlindRounds = 8;
        bool blind_{false};
        int blind_round_{0}, blind_eq_slot_{0}, blind_picks_{0}, blind_playing_{-1};
        std::mt19937 rng_{std::random_device{}()};

        void beginEdit(Zone kind, size_t band, juce::Rectangle<float> area);

        void commitEdit(bool keep);

        juce::String edit_seed_; // what the open number box started with

        void setSolo(size_t band);

        void showGearMenu();

        void showBandMenu(size_t band);

        void showToolMenu(int tool);

        void saveVersion();

        juce::String recallSheet() const;

        void chooseTarget();

        void loadTarget(const juce::File& file);

        void restoreTarget();

        void paintTarget(juce::Graphics& g);

        static juce::File presetFolder();

        void showPresetMenu();

        void stepPreset(int direction);

        void loadPreset(const juce::File& file);

        void startBlind();

        void blindAction(int action);

        void paintBlind(juce::Graphics& g);

        void paintHelp(juce::Graphics& g);

        void extrasTick(double dt);

        float rangeDb() const { return std::array{3.f, 6.f, 12.f, 24.f}[static_cast<size_t>(range_idx_)]; }
        float fx(float f) const { return screen_.getX() + screen_.getWidth() * std::log(f / 20.f) / std::log(1000.f); }
        float xf(float x) const { return 20.f * std::pow(1000.f, juce::jlimit(0.f, 1.f, (x - screen_.getX()) / screen_.getWidth())); }
        float gy(float db) const { return screen_.getCentreY() - db / rangeDb() * screen_.getHeight() * .44f; }
        float yg(float y) const { return (screen_.getCentreY() - y) / (screen_.getHeight() * .44f) * rangeDb(); }

        juce::Point<float> design(const juce::MouseEvent& e) const { return e.position * (kW / static_cast<float>(getWidth())); }

        void zone(juce::Rectangle<float> r, Zone z, int index = 0) { hits_[region_].push_back({r, z, index}); }

        const Hit* hitAt(juce::Point<float> p) const;

        void setHover(const Hit* hit);

        bool hovering(Zone z, int index = 0) const;

        void timerCallback() override;

        juce::VBlankAttachment vblank_; // last member: its callback must stop before anything else goes

        // the mouse handlers forward here, in design coordinates
        void press(juce::Point<float> pos, juce::ModifierKeys mods);

        void dragTo(juce::Point<float> pos, juce::ModifierKeys mods);

        void release();

        juce::Point<float> pointer_{-1.f, -1.f}; // where the pointer last was, in design coordinates

        void doubleClick(juce::Point<float> pos, juce::ModifierKeys mods = {});

        // the rectangle of a registered zone, empty when it is not on screen
        juce::Rectangle<float> rectOf(Zone z, int index = 0) const;

        void editNext(int direction);

        // `notches`: 1 = one click of a mouse wheel; a trackpad sends small fractions
        void wheel(juce::Point<float> pos, float notches, juce::ModifierKeys mods);

        void paintTopBar(juce::Graphics& g);

        void paintAurora(juce::Graphics& g);

        void paintDock(juce::Graphics& g, const Band& b);

        void paintInstrument(juce::Graphics& g);

        void paintChannelCurves(juce::Graphics& g, float main_width);

        // ---- eased transitions: nothing pops ------------------------------------------------------
        // A switch of snapshot, an undo or a preset changes many bands at once: the picture glides from
        // what was on screen to the new state in a sixth of a second.
        struct Morph {
            double t{1.0}; // 0 = the old picture, 1 = the new one
            std::vector<Band> bands;
            std::array<std::vector<float>, zlp::kBandNum> db;
            std::array<std::vector<float>, 5> sums;
        } morph_;
        mutable std::vector<float> morph_tmp_;

        void beginMorph(); // call before the change: it keeps what is on screen now

        float morphEase() const {
            const auto u = 1.f - static_cast<float>(std::min(1.0, morph_.t));
            return 1.f - u * u * u;
        }

        // `now` as it should be drawn: part of the way from `was` while a morph runs
        const std::vector<float>& shown(const std::vector<float>& now, const std::vector<float>& was) const;

        Band shownBand(const Band& b) const;

        float dock_y_{-1.f}; // where the dock is drawn; it glides when it changes sides
        float dock_x_{-1.f}, dock_from_x_{-1.f}; // and sideways to a newly selected band
        double ring_t_{1.0}; // the selection ring closing in on a newly selected dot
        size_t ring_band_{zlp::kBandNum};

        float dockTarget(const Band& b);

        // ---- controls for the rest of the engine (more.cpp) ----------------------------------------
        // a number that is one plain parameter: a band's, or the plugin's own when the band part is kGlobalBand
        enum Par { kParKnee, kParRmsLen, kParRmsMix, kParSmooth, kParSideFreq, kParSideQ, kParDensity, kParLookahead, kParPan, kParCount };
        static constexpr int kGlobalBand = 31;

        static int parIndex(const Par p, const size_t band) { return static_cast<int>(p) * 32 + static_cast<int>(std::min<size_t>(band, kGlobalBand)); }

        juce::RangedAudioParameter* parParam(int index) const;

        juce::String parText(int index) const;

        float parValue(juce::Graphics& g, float x, float baseline, const juce::String& name, int index, bool dim);

        juce::RangedAudioParameter* par_drag_{nullptr};
        bool fine_open_{false}, solo_side_{false};

        void paintFine(juce::Graphics& g, const Band& b, float cx, float y0, float step);

        void setSoloSide(size_t band);

        void showSideTypeMenu(size_t band);

        void paintOutput(juce::Graphics& g, float cx, float top);

        void showListenMenu();

        // the reference may be another Ont-EQ in the session: its average spectrum, kept up to date
        std::unique_ptr<shared::Watch> ref_watch_;

        void setReference(juce::uint32 id, const juce::String& name);

        void showMatchMenu();

        // spectrum grab
        enum Grab { kGrabOff, kGrabAuto, kGrabHeld };
        int grab_{kGrabOff};
        bool grab_taken_{false};
        double rest_s_{0.0}, grab_away_s_{0.0};
        juce::Point<float> rest_at_;
        Grid grab_db_{};
        Grid grab_env_ = [] { Grid g{}; g.fill(-140.f); return g; }(); // the spectrum's recent peaks
        std::vector<int> grab_peaks_;

        bool grabOn() const { return static_cast<bool>(p_.ont_extra_.getProperty("spectrum_grab", true)); }

        float spectrumY(const Grid& db, float x) const;

        bool overSpectrum(juce::Point<float> pos) const;

        void grabTick(double dt);

        bool grabPress(juce::Point<float> pos, juce::ModifierKeys mods);

        void paintGrab(juce::Graphics& g);

        bool piano() const { return static_cast<bool>(p_.ont_extra_.getProperty("piano", false)); }

        void paintPiano(juce::Graphics& g);

        // an option: hear the band you are dragging, alone, while you drag it
        bool autoListen() const { return static_cast<bool>(p_.ont_extra_.getProperty("auto_listen", false)); }

        bool auto_solo_{false};

        void paintPreview(juce::Graphics& g);

        void paintLasso(juce::Graphics& g);

        juce::Path curvePath(const std::vector<float>& db) const;

        void showTypeMenu(size_t band);

        void showSlopeMenu(size_t band);

        void applyMode(int mode);

        int currentMode() const;
    };
}
