// Custom standalone application: the normal JUCE standalone window, plus a
// `--screenshot <file.png>` mode used by automated checks.
// This file is part of a derivative of ZLEqualizer (AGPLv3).

#include <juce_core/system/juce_TargetPlatform.h>

#if JucePlugin_Build_Standalone && JUCE_USE_CUSTOM_PLUGIN_STANDALONE_APP

#include <juce_audio_plugin_client/detail/juce_CheckSettingMacros.h>
#include <juce_audio_plugin_client/detail/juce_IncludeModuleHeaders.h>
#include <juce_audio_plugin_client/detail/juce_PluginUtilities.h>
#include <juce_audio_devices/juce_audio_devices.h>
#include <juce_gui_extra/juce_gui_extra.h>
#include <juce_audio_utils/juce_audio_utils.h>
#include <juce_audio_plugin_client/Standalone/juce_StandaloneFilterWindow.h>

#include <cstdio>
#include <functional>
#include <random>
#include <thread>

#include "dsp_test.hpp"

// Defined in ont/ui_test.cpp (kept separate to avoid mixing the plugin UI headers in here).
void lumenSelectBand(juce::AudioProcessorEditor* editor, size_t band);
void lumenDemo(juce::AudioProcessorEditor* editor, const juce::String& what);
void lumenPointer(juce::AudioProcessorEditor* editor, float x, float y);
std::array<double, 3> lumenBenchFrame(juce::AudioProcessorEditor* editor, double dt, juce::Image& image);
int lumenUiTest(juce::AudioProcessorEditor* editor);
// Defined in PluginProcessor.cpp: undo/redo and A/B checks, returns the number of failures.
int lumenStateSelfTest(juce::AudioProcessor& processor);

namespace {
    // Parses `--screenshot <path>` out of the raw command line.
    juce::File screenshotTarget(const juce::String& command_line) {
        auto args = juce::StringArray::fromTokens(command_line, true);
        for (int i = 0; i < args.size() - 1; ++i) {
            if (args[i] == "--screenshot") {
                return juce::File::getCurrentWorkingDirectory().getChildFile(args[i + 1].unquoted());
            }
        }
        return {};
    }

    // Runs the processor on generated audio (no audio device, so no microphone prompt),
    // shows the editor without taking focus, saves a PNG after ~120 frames and quits.
    class ScreenshotRunner final : private juce::Timer {
    public:
        explicit ScreenshotRunner(juce::File target) : target_(std::move(target)) {
            processor_ = juce::createPluginFilterOfType(juce::AudioProcessor::wrapperType_Standalone);
            processor_->setPlayConfigDetails(2, 2, kSampleRate, kBlock);
            processor_->prepareToPlay(kSampleRate, kBlock);
            loadDemoBands();
            editor_.reset(processor_->createEditorAndMakeActive());

            window_ = std::make_unique<juce::DocumentWindow>(
                JucePlugin_Name, juce::Colours::black, juce::DocumentWindow::closeButton, false);
            window_->setUsingNativeTitleBar(true);
            window_->setContentNonOwned(editor_.get(), true);
            window_->setTopLeftPosition(80, 80);
            // addToDesktop + setVisible orders the window in without making it key.
            // clicks and scrolling pass through, so the person's mouse can't change the picture
            window_->addToDesktop(window_->getDesktopWindowStyleFlags()
                | juce::ComponentPeer::windowIgnoresMouseClicks);
            window_->setVisible(true);
            startTimerHz(60);
        }

        ~ScreenshotRunner() override {
            stopTimer();
            if (window_ != nullptr) window_->clearContentComponent();
            if (processor_ != nullptr) processor_->editorBeingDeleted(editor_.get());
            editor_.reset();
            window_.reset();
            processor_.reset();
        }

    private:
        static constexpr double kSampleRate = 48000.0;
        static constexpr int kBlock = 800; // one 60 Hz frame of audio

        juce::File target_;
        std::unique_ptr<juce::AudioProcessor> processor_;
        std::unique_ptr<juce::AudioProcessorEditor> editor_;
        std::unique_ptr<juce::DocumentWindow> window_;
        juce::AudioBuffer<float> buffer_{2, kBlock};
        juce::MidiBuffer midi_;
        std::minstd_rand rng_{12345};
        float pink_[3]{};
        double phase_{0.0};
        int frames_{0};
        // LUMEN_BENCH=1: sweep band 2 like a mouse drag and time full-window paints at 2x (Retina)
        const bool bench_ = juce::SystemStats::getEnvironmentVariable("LUMEN_BENCH", {}).isNotEmpty();
        const juce::String framelog_ = juce::SystemStats::getEnvironmentVariable("LUMEN_FRAMELOG", {});
        const juce::String bench_mode_ = juce::SystemStats::getEnvironmentVariable("LUMEN_BENCH", {});
        std::vector<double> sim_tick_, sim_paint_, sim_cover_;
        std::vector<double> paint_ms_;
        const bool dynamic_demo_ = juce::SystemStats::getEnvironmentVariable("LUMEN_DEMO_DYNAMIC", {}).isNotEmpty();
        juce::Image bench_image_;

        void setParam(const juce::String& id, const float value) {
            for (auto* p : processor_->getParameters()) {
                if (auto* pid = dynamic_cast<juce::RangedAudioParameter*>(p); pid != nullptr && pid->getParameterID() == id) {
                    pid->setValueNotifyingHost(pid->convertTo0to1(value));
                    return;
                }
            }
        }

        // A small example curve so the picture shows bands, like a typical session.
        void loadDemoBands() {
            struct Band { int type; float freq, gain, q; int order; };
            // type: 0 Bell, 3 High Shelf, 4 Low Cut; order index 1 = 12 dB/oct, 2 = 24 dB/oct
            // LUMEN_DEMO_SET=proq: an alternate three-band demo session
            const auto proq = juce::SystemStats::getEnvironmentVariable("LUMEN_DEMO_SET", {}) == "proq";
            const std::array<Band, 5> bands = proq
                ? std::array<Band, 5>{{{1, 43.f, -5.f, 1.f, 1}, {0, 455.f, 4.16f, 1.f, 1}, {3, 8400.f, 7.1f, 1.f, 1},
                                       {0, 1000.f, 0.f, 1.f, 1}, {0, 1000.f, 0.f, 1.f, 1}}}
                : std::array<Band, 5>{{{0, 85.f, -4.f, 1.f, 1}, {0, 300.f, 6.5f, 1.f, 1}, {0, 1900.f, 4.5f, 1.f, 1},
                                       {3, 11000.f, -4.5f, 1.f, 1}, {4, 25.f, 0.f, 1.f, 2}}};
            for (size_t i = 0; i < bands.size(); ++i) {
                const auto s = juce::String(static_cast<int>(i));
                setParam("filter_type" + s, static_cast<float>(bands[i].type));
                setParam("order" + s, static_cast<float>(bands[i].order));
                setParam("freq" + s, bands[i].freq);
                setParam("gain" + s, bands[i].gain);
                setParam("q" + s, bands[i].q);
                setParam("filter_status" + s, proq && i >= 3 ? 0.f : 2.f);
            }
            if (proq) {
                setParam("dynamic_on1", 1.f); setParam("target_gain1", -1.9f); setParam("side_link1", 1.f);
                setParam("dynamic_on2", 1.f); setParam("target_gain2", 3.6f); setParam("side_link2", 1.f);
            }
            // LUMEN_BENCH_BANDS=24: fill every band for the heavy benchmark
            const auto extra = juce::SystemStats::getEnvironmentVariable("LUMEN_BENCH_BANDS", "0").getIntValue();
            for (int i = static_cast<int>(bands.size()); i < extra; ++i) {
                const auto s = juce::String(i);
                setParam("freq" + s, 30.f * std::pow(600.f, static_cast<float>(i) / static_cast<float>(extra)));
                setParam("gain" + s, (i % 2 == 0 ? 2.f : -2.f));
                setParam("filter_status" + s, 2.f);
                if (i % 3 == 0) setParam("dynamic_on" + s, 1.f);
            }
            // optional: show the dynamics/spectral panel in the picture
            // LUMEN_BENCH_DYNAMIC=1: every band dynamic, the worst case for the live curves
            if (juce::SystemStats::getEnvironmentVariable("LUMEN_BENCH_DYNAMIC", {}).isNotEmpty()) {
                for (int i = 0; i < 24; ++i) {
                    setParam("dynamic_on" + juce::String(i), 1.f);
                    setParam("target_gain" + juce::String(i), i % 2 == 0 ? -3.f : 3.f);
                }
            }
            if (juce::SystemStats::getEnvironmentVariable("LUMEN_DEMO_DYNAMIC", {}).isNotEmpty()) {
                setParam("dynamic_on1", 1.f);
                setParam("target_gain1", 2.f);
                setParam("dynamic_learn1", juce::SystemStats::getEnvironmentVariable("LUMEN_DEMO_LEARN", {}).isNotEmpty() ? 1.f : 0.f);
                setParam("threshold1", -34.f);
            }
        }

        // Pinkish noise plus a 220 Hz tone so the analyzer has something to show.
        void renderAudio() {
            std::uniform_real_distribution<float> dist(-1.f, 1.f);
            for (int i = 0; i < kBlock; ++i) {
                const float w = dist(rng_);
                pink_[0] = 0.997f * pink_[0] + 0.029591f * w;
                pink_[1] = 0.985f * pink_[1] + 0.032534f * w;
                pink_[2] = 0.950f * pink_[2] + 0.048056f * w;
                const float tone = 0.08f * static_cast<float>(std::sin(phase_));
                phase_ += juce::MathConstants<double>::twoPi * 220.0 / kSampleRate;
                // about -18 dBFS, like programme material with headroom
                const float level = juce::SystemStats::getEnvironmentVariable("LUMEN_DEMO_SILENT", {}).isEmpty() ? 0.125f : 0.f;
                // LUMEN_DEMO_DYNAMIC: bursts, so the dynamic band has something to react to
                const float burst = dynamic_demo_ && (frames_ / 10) % 2 == 0 ? .2f : 1.f;
                const float s = burst * level * (0.6f * (pink_[0] + pink_[1] + pink_[2] + 0.05f * w) + tone);
                buffer_.setSample(0, i, s);
                buffer_.setSample(1, i, s);
            }
            processor_->processBlock(buffer_, midi_);
        }

        void timerCallback() override {
            renderAudio();
            // LUMEN_FRAMELOG=audio|drag|hover: the editor paints itself, as it does in a host, and logs
            // its own frame times. drag = a band moved every frame; hover = the pointer crossing the graph.
            // LUMEN_BENCH=frames: the same three cases without a screen. Every frame is one tick of 1/120 s
            // and a paint of only what that tick invalidated, into a 2x image: what a 120 Hz display asks for.
            const auto sim = bench_mode_ == "frames";
            const auto act = sim ? juce::SystemStats::getEnvironmentVariable("LUMEN_BENCH_ACT", "audio") : framelog_;
            if (framelog_.isEmpty() && !sim) editor_->repaint();
            if (sim && frames_ >= 30) {
                if (act == "drag") {
                    const auto t = static_cast<double>(frames_ - 30) / 300.0;
                    setParam("freq1", static_cast<float>(100.0 * std::pow(50.0, 0.5 - 0.5 * std::cos(t * 6.283))));
                    setParam("gain1", static_cast<float>(9.0 * std::sin(t * 12.566)));
                }
                if (act == "hover") {
                    const auto t = static_cast<double>(frames_ - 30) / 120.0;
                    lumenPointer(editor_.get(), static_cast<float>(590.0 + 520.0 * std::sin(t * 6.283)), static_cast<float>(400.0 + 250.0 * std::sin(t * 2.7)));
                }
                if (bench_image_.isNull()) bench_image_ = juce::Image(juce::Image::ARGB, editor_->getWidth() * 2, editor_->getHeight() * 2, true);
                const auto r = lumenBenchFrame(editor_.get(), 1.0 / 120.0, bench_image_);
                sim_tick_.push_back(r[0]); sim_paint_.push_back(r[1]); sim_cover_.push_back(r[2]);
                if (++frames_ < 630) return;
                const auto line = [](const char* name, std::vector<double> v, const char* unit) {
                    std::sort(v.begin(), v.end());
                    double sum = 0.0;
                    for (const auto x : v) sum += x;
                    std::printf("frames %-6s mean %6.3f  p50 %6.3f  p95 %6.3f  p99 %6.3f  max %6.3f %s\n", name, sum / static_cast<double>(v.size()), v[v.size() / 2],
                                v[v.size() * 95 / 100], v[v.size() * 99 / 100], v.back(), unit);
                };
                std::vector<double> total(sim_tick_.size());
                for (size_t i = 0; i < total.size(); ++i) total[i] = sim_tick_[i] + sim_paint_[i];
                std::printf("frames: %zu frames of 1/120 s, %s, %dx%d @2x\n", total.size(), act.toRawUTF8(), editor_->getWidth(), editor_->getHeight());
                line("tick", sim_tick_, "ms");
                line("paint", sim_paint_, "ms");
                line("total", total, "ms per frame on the main thread");
                line("cover", sim_cover_, "of the window painted");
                std::fflush(stdout);
                stopTimer();
                juce::JUCEApplicationBase::quit();
                return;
            }
            if (framelog_ == "drag" && frames_ >= 30) {
                const auto t = static_cast<double>(frames_ - 30) / 300.0;
                setParam("freq1", static_cast<float>(100.0 * std::pow(50.0, 0.5 - 0.5 * std::cos(t * 6.283))));
                setParam("gain1", static_cast<float>(9.0 * std::sin(t * 12.566)));
            }
            if (framelog_ == "hover" && frames_ >= 30) {
                const auto t = static_cast<double>(frames_ - 30) / 120.0;
                lumenPointer(editor_.get(), static_cast<float>(590.0 + 520.0 * std::sin(t * 6.283)), static_cast<float>(400.0 + 250.0 * std::sin(t * 2.7)));
            }
            const auto demo = juce::SystemStats::getEnvironmentVariable("LUMEN_DEMO", {});
            if (frames_ == 40 && demo.isNotEmpty()) lumenDemo(editor_.get(), demo);
            if (frames_ == 10 && demo != "noband") {
                lumenSelectBand(editor_.get(), 1);
            }
            if (bench_ && !sim && frames_ >= 30) {
                // drag: frequency sweeps 100 Hz..5 kHz and back, gain swings -9..+9 dB
                const auto t = static_cast<double>(frames_ - 30) / 300.0;
                setParam("freq1", static_cast<float>(100.0 * std::pow(50.0, 0.5 - 0.5 * std::cos(t * 6.283))));
                setParam("gain1", static_cast<float>(9.0 * std::sin(t * 12.566)));
                if (bench_image_.isNull()) {
                    bench_image_ = juce::Image(juce::Image::ARGB, editor_->getWidth() * 2, editor_->getHeight() * 2, true);
                }
                juce::Graphics g(bench_image_);
                g.addTransform(juce::AffineTransform::scale(2.f));
                const auto start = juce::Time::getMillisecondCounterHiRes();
                editor_->paintEntireComponent(g, true);
                paint_ms_.push_back(juce::Time::getMillisecondCounterHiRes() - start);
                if (++frames_ < 330) return;
                auto sorted = paint_ms_;
                std::sort(sorted.begin(), sorted.end());
                double sum = 0.0;
                for (const auto v : sorted) sum += v;
                std::printf("bench: %zu frames at %dx%d @2x  mean %.2f ms  p50 %.2f  p95 %.2f  p99 %.2f  max %.2f\n",
                            sorted.size(), editor_->getWidth(), editor_->getHeight(), sum / static_cast<double>(sorted.size()),
                            sorted[sorted.size() / 2], sorted[sorted.size() * 95 / 100], sorted[sorted.size() * 99 / 100],
                            sorted.back());
            } else if (++frames_ < juce::jmax(120, juce::SystemStats::getEnvironmentVariable("LUMEN_SHOT_FRAMES", "120").getIntValue())) {
                return;
            }
            stopTimer();
            const auto image = editor_->createComponentSnapshot(editor_->getLocalBounds(), true, juce::SystemStats::getEnvironmentVariable("LUMEN_SHOT_SCALE", "1").getFloatValue());
            target_.getParentDirectory().createDirectory();
            target_.deleteFile();
            juce::FileOutputStream out(target_);
            const bool ok = out.openedOk() && juce::PNGImageFormat().writeImageToStream(image, out);
            out.flush();
            if (!ok) juce::Logger::writeToLog("screenshot: could not write " + target_.getFullPathName());
            juce::JUCEApplicationBase::getInstance()->setApplicationReturnValue(ok ? 0 : 1);
            juce::JUCEApplicationBase::quit();
        }
    };

    // `--selftest`: runs the real engine headless and checks the Ont-EQ additions.
    class SelfTest {
    public:
        static int run() {
            int failures = 0;
            auto check = [&failures](const bool ok, const juce::String& what) {
                std::printf("%s %s\n", ok ? "PASS" : "FAIL", what.toRawUTF8());
                if (!ok) ++failures;
            };
            constexpr double sr = 48000.0;
            constexpr int block = 512;
            auto proc = juce::createPluginFilterOfType(juce::AudioProcessor::wrapperType_Standalone);
            proc->setPlayConfigDetails(2, 2, sr, block);
            proc->prepareToPlay(sr, block);
            const auto set = [&proc](const juce::String& id, const float v) {
                for (auto* p : proc->getParameters()) {
                    if (auto* r = dynamic_cast<juce::RangedAudioParameter*>(p); r != nullptr && r->getParameterID() == id) {
                        r->setValueNotifyingHost(r->convertTo0to1(v));
                    }
                }
            };
            juce::MidiBuffer midi;
            juce::AudioBuffer<float> buf(2, block);
            // feed a generator; returns output samples of channel 0
            const auto render = [&](const int total, const std::function<float(int)>& gen) {
                std::vector<float> out;
                for (int start = 0; start < total; start += block) {
                    for (int i = 0; i < block; ++i) {
                        const float x = gen(start + i);
                        buf.setSample(0, i, x);
                        buf.setSample(1, i, x);
                    }
                    proc->processBlock(buf, midi);
                    out.insert(out.end(), buf.getReadPointer(0), buf.getReadPointer(0) + block);
                }
                return out;
            };
            const auto rms_db = [](const std::vector<float>& v, const size_t from) {
                double e = 0.0;
                for (size_t i = from; i < v.size(); ++i) e += static_cast<double>(v[i]) * v[i];
                return 10.0 * std::log10(e / static_cast<double>(v.size() - from) + 1e-30);
            };
            const auto sine = [sr](const double f, const float a) {
                return [f, a, sr](const int n) { return a * static_cast<float>(std::sin(2.0 * 3.141592653589793 * f * n / sr)); };
            };

            // band 0: spectral bell at 1 kHz, no dynamic range yet
            set("filter_status0", 2.f); set("filter_type0", 0.f); set("freq0", 1000.f); set("q0", 1.f);
            set("gain0", 0.f); set("target_gain0", 0.f); set("dynamic_on0", 1.f); set("spectral_on0", 1.f);
            set("threshold0", -60.f); set("knee_width0", 8.f);
            render(block * 8, [](int) { return 0.f; });

            // 1) transparent reconstruction and a fixed 2048-sample latency
            {
                auto out = render(block * 16, [](const int n) { return n == 0 ? 1.f : 0.f; });
                size_t peak = 0;
                for (size_t i = 0; i < out.size(); ++i) if (std::abs(out[i]) > std::abs(out[peak])) peak = i;
                double rest = 0.0;
                for (size_t i = 0; i < out.size(); ++i) if (i != peak) rest += static_cast<double>(out[i]) * out[i];
                check(peak == 2048, "spectral latency is 2048 samples (got " + juce::String(static_cast<int>(peak)) + ")");
                check(std::abs(out[peak] - 1.f) < 0.01f && rest < 1e-4,
                      "spectral STFT reconstructs an impulse (peak " + juce::String(out[peak], 4) + ")");
            }
            // 2) -12 dB dynamic range: a loud 1 kHz tone is pulled down, a 100 Hz tone is left alone
            set("target_gain0", -12.f);
            {
                const auto out = render(static_cast<int>(sr * 2), sine(1000.0, 0.5f));
                const auto change = rms_db(out, static_cast<size_t>(sr * 1.5)) - 10.0 * std::log10(0.125);
                check(change < -9.0 && change > -14.0, "spectral band pulls 1 kHz down by ~12 dB (" + juce::String(change, 2) + " dB)");
            }
            {
                const auto out = render(static_cast<int>(sr * 2), sine(100.0, 0.5f));
                const auto change = rms_db(out, static_cast<size_t>(sr * 1.5)) - 10.0 * std::log10(0.125);
                check(std::abs(change) < 1.0, "spectral band leaves 100 Hz alone (" + juce::String(change, 2) + " dB)");
            }
            // 3) quiet input below threshold is untouched
            set("threshold0", -10.f);
            {
                const auto out = render(static_cast<int>(sr * 2), sine(1000.0, 0.05f));
                const auto change = rms_db(out, static_cast<size_t>(sr * 1.5)) - 10.0 * std::log10(0.05 * 0.05 / 2.0);
                check(std::abs(change) < 1.0, "below threshold no change (" + juce::String(change, 2) + " dB)");
            }
            // 3b) bypass keeps the reported 2048-sample delay and applies no spectral gain
            set("total_bypass", 1.f);
            {
                render(block * 8, [](int) { return 0.f; });
                auto out = render(block * 16, [](const int n) { return n == 0 ? 1.f : 0.f; });
                size_t peak = 0;
                for (size_t i = 0; i < out.size(); ++i) if (std::abs(out[i]) > std::abs(out[peak])) peak = i;
                check(peak == 2048 && std::abs(out[peak] - 1.f) < 0.01f,
                      "bypass keeps the spectral delay (peak at " + juce::String(static_cast<int>(peak)) + ")");
            }
            set("total_bypass", 0.f);
            // 4) Warm character keeps level and stays finite; full right pan silences the left channel
            set("spectral_on0", 0.f); set("dynamic_on0", 0.f); set("filter_status0", 0.f);
            set("total_character", 2.f);
            {
                const auto out = render(static_cast<int>(sr), sine(200.0, 0.5f));
                const auto change = rms_db(out, static_cast<size_t>(sr * 0.5)) - 10.0 * std::log10(0.125);
                bool finite = true;
                for (auto v : out) finite = finite && std::isfinite(v);
                check(finite && std::abs(change) < 2.0, "Warm character keeps level (" + juce::String(change, 2) + " dB)");
            }
            set("total_character", 0.f); set("total_output_pan", 100.f);
            {
                const auto out = render(static_cast<int>(sr), sine(200.0, 0.5f));
                check(rms_db(out, static_cast<size_t>(sr * 0.5)) < -80.0, "full right pan silences left");
            }
            failures += lumenStateSelfTest(*proc);
            proc->releaseResources();
            std::printf("selftest: %d failure(s)\n", failures);
            return failures == 0 ? 0 : 1;
        }
    };

    class StandaloneApp final : public juce::JUCEApplication {
    public:
        StandaloneApp() {
            juce::PropertiesFile::Options options;
            options.applicationName = juce::CharPointer_UTF8(JucePlugin_Name);
            options.filenameSuffix = ".settings";
            options.osxLibrarySubFolder = "Application Support";
            options.folderName = "";
            app_properties_.setStorageParameters(options);
        }

        const juce::String getApplicationName() override { return juce::CharPointer_UTF8(JucePlugin_Name); }
        const juce::String getApplicationVersion() override { return JucePlugin_VersionString; }
        bool moreThanOneInstanceAllowed() override { return true; }
        void anotherInstanceStarted(const juce::String&) override {}

        void initialise(const juce::String& command_line) override {
            if (command_line.contains("--uitest")) {
                auto proc = juce::createPluginFilterOfType(juce::AudioProcessor::wrapperType_Standalone);
                proc->setPlayConfigDetails(2, 2, 48000.0, 512);
                proc->prepareToPlay(48000.0, 512);
                std::unique_ptr<juce::AudioProcessorEditor> editor(proc->createEditorIfNeeded());
                const int failures = lumenUiTest(editor.get());
                proc->editorBeingDeleted(editor.get());
                editor.reset();
                proc->releaseResources();
                setApplicationReturnValue(failures == 0 ? 0 : 1);
                quit();
                return;
            }
            if (command_line.contains("--dsptest")) {
                // Runs off the message thread so latency updates (posted to it) are delivered.
                dsp_test_ = std::make_unique<std::thread>([this] {
                    const int result = ont_test::DspTest::run();
                    juce::MessageManager::callAsync([this, result] {
                        setApplicationReturnValue(result);
                        quit();
                    });
                });
                return;
            }
            if (command_line.contains("--selftest")) {
                setApplicationReturnValue(SelfTest::run());
                quit();
                return;
            }
            if (const auto target = screenshotTarget(command_line); target != juce::File()) {
                screenshot_ = std::make_unique<ScreenshotRunner>(target);
                return;
            }
            if (juce::Desktop::getInstance().getDisplays().displays.isEmpty()) return;
            main_window_ = std::make_unique<juce::StandaloneFilterWindow>(
                getApplicationName(),
                juce::LookAndFeel::getDefaultLookAndFeel().findColour(juce::ResizableWindow::backgroundColourId),
                std::make_unique<juce::StandalonePluginHolder>(app_properties_.getUserSettings(), false));
            main_window_->setVisible(true);
        }

        void shutdown() override {
            if (dsp_test_ != nullptr && dsp_test_->joinable()) dsp_test_->join();
            screenshot_.reset();
            main_window_.reset();
            app_properties_.saveIfNeeded();
        }

        void systemRequestedQuit() override {
            if (main_window_ != nullptr) main_window_->pluginHolder->savePluginState();
            quit();
        }

    private:
        juce::ApplicationProperties app_properties_;
        std::unique_ptr<juce::StandaloneFilterWindow> main_window_;
        std::unique_ptr<ScreenshotRunner> screenshot_;
        std::unique_ptr<std::thread> dsp_test_;
    };
}

juce::JUCEApplicationBase* juce_CreateApplication();
juce::JUCEApplicationBase* juce_CreateApplication() { return new StandaloneApp(); }

#endif
