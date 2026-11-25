// Ont-EQ interface core: design tokens, drawing helpers, the band model and the spectrum analyser
// shared by the Aurora and Instrument skins. Written from scratch; no ZL Equalizer interface code.
// Part of a derivative of ZLEqualizer (AGPLv3).
#pragma once

#include <cstring>
#include <map>
#include <unordered_map>

#include <juce_gui_basics/juce_gui_basics.h>

#include "BinaryData.h"

#include "../PluginProcessor.hpp"
#include "../dsp/filter/ideal_filter/ideal.hpp"
#include "../dsp/fft/zldsp_fft_include.hpp"

namespace ont {
    // ---- tokens (app/design/DESIGN.md) -----------------------------------------------------------
    inline juce::Colour rgb(const juce::uint32 hex, const float alpha = 1.f) { return juce::Colour(0xff000000u | hex).withAlpha(alpha); }

    inline constexpr std::array<juce::uint32, 24> kBandHex{
        0x00E5FF, 0x2979FF, 0xD500F9, 0xFF00AA, 0xFF6E40, 0xFFC400, 0xC6FF00, 0x00E676, 0x1DE9B6, 0x40C4FF, 0x7C4DFF, 0xE040FB,
        0xFF4081, 0xFF5252, 0xFF9100, 0xFFD740, 0xB2FF59, 0x69F0AE, 0x18FFFF, 0x82B1FF, 0xB388FF, 0xEA80FC, 0xFF80AB, 0xFFAB91};

    inline juce::Colour bandColour(const size_t band, const float alpha = 1.f) { return rgb(kBandHex[band % 24], alpha); }

    inline juce::Colour tint(const juce::Colour c, const float t) { return c.interpolatedWith(juce::Colours::white, t); }

    inline juce::Colour white(const float alpha) { return juce::Colours::white.withAlpha(alpha); }

    // UI face = the system sans; numerals = the same family, heavy and tightly tracked
    // On macOS the faces are the system's own variable fonts, read from the machine at run time (never bundled):
    // the UI face for labels, its compact cut for numerals. Where they are missing (Windows, Linux) the interface
    // uses Inter, embedded in five weights (SIL Open Font License, licenses/inter_OFL.md). ONT_FALLBACK_FONT=1
    // forces the fallback, to see it on a Mac.
    struct Faces final : juce::DeletedAtShutdown {
        juce::Typeface::Ptr base[2];
        std::map<int, juce::Typeface::Ptr> cache;

        Faces() {
            if (juce::SystemStats::getEnvironmentVariable("ONT_FALLBACK_FONT", {}) == "1") return;
            const char* paths[2] = {"/System/Library/Fonts/SFNS.ttf", "/System/Library/Fonts/SFCompact.ttf"};
            for (int i = 0; i < 2; ++i) {
                juce::MemoryBlock data;
                if (juce::File(paths[i]).loadFileAsData(data)) base[i] = juce::Typeface::createSystemTypefaceFor(data.getData(), data.getSize());
            }
        }

        // the embedded Inter weight nearest to `weight`
        static juce::Typeface::Ptr inter(const int weight) {
            switch (juce::jlimit(4, 8, (weight + 50) / 100)) {
            case 4: return juce::Typeface::createSystemTypefaceFor(BinaryData::Inter400_ttf, static_cast<size_t>(BinaryData::Inter400_ttfSize));
            case 5: return juce::Typeface::createSystemTypefaceFor(BinaryData::Inter500_ttf, static_cast<size_t>(BinaryData::Inter500_ttfSize));
            case 6: return juce::Typeface::createSystemTypefaceFor(BinaryData::Inter600_ttf, static_cast<size_t>(BinaryData::Inter600_ttfSize));
            case 7: return juce::Typeface::createSystemTypefaceFor(BinaryData::Inter700_ttf, static_cast<size_t>(BinaryData::Inter700_ttfSize));
            default: return juce::Typeface::createSystemTypefaceFor(BinaryData::Inter800_ttf, static_cast<size_t>(BinaryData::Inter800_ttfSize));
            }
        }

        ~Faces() override { instance() = nullptr; }

        static Faces*& instance() {
            static Faces* f = nullptr;
            return f;
        }

        static juce::Typeface::Ptr get(const bool compact, const int weight) {
            if (instance() == nullptr) instance() = new Faces();
            auto& self = *instance();
            const auto key = weight * 2 + (compact ? 1 : 0);
            if (const auto it = self.cache.find(key); it != self.cache.end()) return it->second;
            juce::Typeface::Ptr out = self.base[compact ? 1 : 0];
            if (out != nullptr) {
                const juce::FontVariableSetting settings[] = {{juce::FontFeatureTag("wght"), static_cast<float>(weight)}};
                if (auto clone = out->cloneWithVariableSettings(settings)) out = clone;
            } else {
                out = inter(weight);
            }
            return self.cache[key] = out;
        }
    };

    inline juce::Font makeFont(const bool compact, const float size, const char* style) {
        const juce::String name(style);
        const auto weight = name == "Heavy" ? 800 : name == "Bold" ? 700 : name == "Semibold" ? 600 : name == "Medium" ? 500 : 400;
        if (const auto tf = Faces::get(compact, weight)) return juce::Font(juce::FontOptions(tf).withPointHeight(size)); // sizes are em sizes, as in the design
        return juce::Font(juce::FontOptions(size, name == "Medium" ? juce::Font::plain : juce::Font::bold));
    }

    inline juce::Font uiFont(const float size, const char* style = "Medium") { return makeFont(false, size, style); }

    inline juce::Font numFont(const float size, const char* style = "Heavy") {
        return makeFont(true, size, style).withExtraKerningFactor(-.035f);
    }

    // Laying a string out (shaping, kerning) costs far more than drawing it, and the interface draws
    // the same few hundred strings over and over. Each one is laid out once and kept.
    struct TextCache final : juce::DeletedAtShutdown {
        struct Entry { juce::GlyphArrangement glyphs; float width{0.f}; };
        std::unordered_map<juce::String, Entry> entries;

        ~TextCache() override { instance() = nullptr; }

        static TextCache*& instance() {
            static TextCache* c = nullptr;
            return c;
        }

        static const Entry& get(const juce::Font& f, const juce::String& s) {
            if (instance() == nullptr) instance() = new TextCache();
            auto& self = *instance();
            // the key is the string plus everything about the font that changes its shape
            juce::String key;
            key << s << juce::String::charToString(juce::juce_wchar(1)) << juce::String::toHexString(static_cast<juce::pointer_sized_int>(reinterpret_cast<std::uintptr_t>(f.getTypefacePtr().get())))
                << ':' << juce::roundToInt(f.getHeight() * 64.f) << ':' << juce::roundToInt(f.getExtraKerningFactor() * 4096.f);
            if (const auto it = self.entries.find(key); it != self.entries.end()) return it->second;
            if (self.entries.size() > 6000) self.entries.clear(); // values being dragged make new strings all the time
            auto& e = self.entries[key];
            e.glyphs.addLineOfText(f, s, 0.f, 0.f);
            e.width = juce::GlyphArrangement::getStringWidth(f, s);
            return e;
        }
    };

    // Numerals keep the design's own figures (a 1 is narrower than a 0), so a value that changes would
    // shift everything laid out around it. Their width for layout is therefore the width with every
    // digit read as 0: the number starts at the same place whatever its digits are.
    inline float textWidth(const juce::Font& f, const juce::String& s) {
        if (f.getExtraKerningFactor() > -.03f) return TextCache::get(f, s).width; // not the numerals face
        auto steady = s;
        for (const auto d : {'1', '2', '3', '4', '5', '6', '7', '8', '9'}) steady = steady.replaceCharacter(static_cast<juce::juce_wchar>(d), '0');
        return TextCache::get(f, steady).width;
    }

    inline void text(juce::Graphics& g, const juce::String& s, const float x, const float baseline, const juce::Font& f,
                     const juce::Colour c, const juce::Justification j = juce::Justification::left) {
        if (s.isEmpty()) return;
        const auto width = textWidth(f, s); // first: this look-up may empty the cache, and the entry below must outlive the draw
        const auto& e = TextCache::get(f, s);
        g.setColour(c);
        const auto left = j.testFlags(juce::Justification::horizontallyCentred) ? x - width * .5f : j.testFlags(juce::Justification::right) ? x - width : x;
        e.glyphs.draw(g, juce::AffineTransform::translation(static_cast<float>(juce::roundToInt(left)), static_cast<float>(juce::roundToInt(baseline))));
    }

    // a smooth line through `n` points (Catmull-Rom, drawn as cubic curves): no corners at any zoom
    inline void smoothLine(juce::Path& path, const float* xs, const float* ys, const int n) {
        if (n < 2) return;
        path.startNewSubPath(xs[0], ys[0]);
        for (int i = 0; i + 1 < n; ++i) {
            const auto a = std::max(0, i - 1), d = std::min(n - 1, i + 2);
            path.cubicTo(xs[i] + (xs[i + 1] - xs[a]) / 6.f, ys[i] + (ys[i + 1] - ys[a]) / 6.f,
                         xs[i + 1] - (xs[d] - xs[i]) / 6.f, ys[i + 1] - (ys[d] - ys[i]) / 6.f, xs[i + 1], ys[i + 1]);
        }
    }

    // small caps label with wide tracking
    inline void label(juce::Graphics& g, const juce::String& s, const float x, const float baseline, const juce::Colour c,
                      const juce::Justification j = juce::Justification::left, const float size = 8.5f) {
        text(g, s, x, baseline, uiFont(size, "Semibold").withExtraKerningFactor(.09f), c, j);
    }

    // ---- segmented control: draws itself and reports the segment rectangles for hit-testing -----
    struct SegStyle {
        float h = 22.f, pad = 10.f, font = 10.5f;
        juce::Colour track = white(.04f), selected = white(.11f), on = rgb(0xd9dade), off = rgb(0x6f7178);
        const char* weight = "Medium";
    };

    inline std::vector<juce::Rectangle<float>> segmented(juce::Graphics* g, const float x, const float y, const juce::StringArray& items,
                                                         const int current, const SegStyle& st = {}, const int hover = -1) {
        const auto f = uiFont(st.font, st.weight);
        std::vector<juce::Rectangle<float>> rects;
        float cx = x;
        for (const auto& s : items) {
            const auto w = std::ceil(textWidth(f, s)) + st.pad * 2.f;
            rects.emplace_back(cx, y, w, st.h);
            cx += w;
        }
        if (g == nullptr) return rects;
        g->setColour(st.track);
        g->fillRoundedRectangle(x, y, cx - x, st.h, 7.f);
        for (int i = 0; i < items.size(); ++i) {
            const auto r = rects[static_cast<size_t>(i)];
            if (i == current) {
                g->setColour(st.selected);
                g->fillRoundedRectangle(r.reduced(2.f), 5.f);
            }
            text(*g, items[i], r.getCentreX(), r.getCentreY() + st.font * .36f, f,
                 i == current ? st.on : (i == hover ? st.off.brighter(.5f) : st.off), juce::Justification::horizontallyCentred);
        }
        return rects;
    }

    // ---- icons: one stroke weight, drawn ---------------------------------------------------------
    enum class Icon { chevDown, chevLeft, chevRight, power, phones, gear, undo, redo, trash, plus };

    inline void icon(juce::Graphics& g, const Icon i, const float x, const float y, const float s, const juce::Colour c, const float w = 1.4f) {
        juce::Path p;
        constexpr auto pi = juce::MathConstants<float>::pi;
        switch (i) {
        case Icon::chevDown: p.startNewSubPath(x - s, y - s * .5f); p.lineTo(x, y + s * .5f); p.lineTo(x + s, y - s * .5f); break;
        case Icon::chevLeft: p.startNewSubPath(x + s * .5f, y - s); p.lineTo(x - s * .5f, y); p.lineTo(x + s * .5f, y + s); break;
        case Icon::chevRight: p.startNewSubPath(x - s * .5f, y - s); p.lineTo(x + s * .5f, y); p.lineTo(x - s * .5f, y + s); break;
        case Icon::power: p.addCentredArc(x, y + 1.f, s, s, 0.f, .7f, 2.f * pi - .7f, true); p.startNewSubPath(x, y - s - 1.f); p.lineTo(x, y); break;
        case Icon::phones:
            p.addCentredArc(x, y, s, s, 0.f, -pi * .5f, pi * .5f, true);
            g.setColour(c);
            g.fillRoundedRectangle(x - s - 1.5f, y, 3.4f, s * .9f, 1.4f);
            g.fillRoundedRectangle(x + s - 1.9f, y, 3.4f, s * .9f, 1.4f);
            break;
        case Icon::gear:
            for (int k = 0; k < 8; ++k) {
                const auto a = static_cast<float>(k) * pi / 4.f;
                p.startNewSubPath(x + std::cos(a) * s * .72f, y + std::sin(a) * s * .72f);
                p.lineTo(x + std::cos(a) * s * 1.15f, y + std::sin(a) * s * 1.15f);
            }
            p.addEllipse(x - s * .62f, y - s * .62f, s * 1.24f, s * 1.24f);
            break;
        case Icon::undo: case Icon::redo: {
            const auto d = i == Icon::undo ? 1.f : -1.f;
            p.startNewSubPath(x - d * s, y - s * .2f); p.lineTo(x - d * s * .2f, y - s);
            p.startNewSubPath(x - d * s, y - s * .2f); p.lineTo(x - d * s * .2f, y + s * .6f);
            p.startNewSubPath(x - d * s, y - s * .2f); p.quadraticTo(x + d * s * 1.1f, y - s * .4f, x + d * s, y + s);
            break;
        }
        case Icon::trash:
            p.startNewSubPath(x - s, y - s * .6f); p.lineTo(x + s, y - s * .6f);
            p.startNewSubPath(x - s * .7f, y - s * .6f); p.lineTo(x - s * .55f, y + s); p.lineTo(x + s * .55f, y + s); p.lineTo(x + s * .7f, y - s * .6f);
            p.startNewSubPath(x - s * .3f, y - s * .6f); p.lineTo(x - s * .3f, y - s); p.lineTo(x + s * .3f, y - s); p.lineTo(x + s * .3f, y - s * .6f);
            break;
        case Icon::plus: p.startNewSubPath(x - s, y); p.lineTo(x + s, y); p.startNewSubPath(x, y - s); p.lineTo(x, y + s); break;
        }
        g.setColour(c);
        g.strokePath(p, juce::PathStrokeType(w, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
    }

    // ---- menus, text boxes and dialogs in the interface's own style (app/design/DESIGN.md) --------
    class Look final : public juce::LookAndFeel_V4 {
    public:
        Look() {
            setColour(juce::PopupMenu::backgroundColourId, rgb(0x1b1d22));
            setColour(juce::AlertWindow::backgroundColourId, rgb(0x1d1f25));
            setColour(juce::AlertWindow::textColourId, rgb(0xd7d8dc));
            setColour(juce::AlertWindow::outlineColourId, white(.08f));
            setColour(juce::TextEditor::backgroundColourId, rgb(0x0c0d0f));
            setColour(juce::TextEditor::textColourId, rgb(0xf2f2f4));
            setColour(juce::TextEditor::outlineColourId, white(.12f));
            setColour(juce::TextEditor::focusedOutlineColourId, white(.4f));
            setColour(juce::TextEditor::highlightColourId, white(.2f));
            setColour(juce::TextEditor::highlightedTextColourId, rgb(0xffffff));
            setColour(juce::CaretComponent::caretColourId, rgb(0xf2f2f4));
            setColour(juce::Label::textColourId, rgb(0x8b8d94));
        }

        juce::Font getPopupMenuFont() override { return uiFont(12.f); }

        int getPopupMenuBorderSizeWithOptions(const juce::PopupMenu::Options&) override { return 5; }

        void drawPopupMenuBackgroundWithOptions(juce::Graphics& g, const int width, const int height, const juce::PopupMenu::Options&) override {
            g.fillAll(rgb(0x1b1d22));
            g.setColour(white(.09f));
            g.drawRect(0, 0, width, height, 1);
        }

        void getIdealPopupMenuItemSizeWithOptions(const juce::String& item_text, const bool is_separator, int, int& ideal_width, int& ideal_height,
                                                  const juce::PopupMenu::Options&) override {
            ideal_height = is_separator ? 9 : 26;
            ideal_width = is_separator ? 50 : static_cast<int>(std::ceil(textWidth(getPopupMenuFont(), item_text))) + 62;
        }

        void drawPopupMenuSectionHeaderWithOptions(juce::Graphics& g, const juce::Rectangle<int>& area, const juce::String& name, const juce::PopupMenu::Options&) override {
            label(g, name.toUpperCase(), static_cast<float>(area.getX()) + 14.f, static_cast<float>(area.getCentreY()) + 3.f, rgb(0x6b6e76));
        }

        void drawPopupMenuItemWithOptions(juce::Graphics& g, const juce::Rectangle<int>& area, const bool highlighted, const juce::PopupMenu::Item& item,
                                          const juce::PopupMenu::Options&) override {
            const auto r = area.toFloat();
            if (item.isSeparator) {
                g.setColour(white(.07f));
                g.fillRect(r.getX() + 10.f, std::round(r.getCentreY()), r.getWidth() - 20.f, 1.f);
                return;
            }
            const auto active = item.isEnabled;
            if (highlighted && active) { // the row under the pointer: a soft capsule, as on the segmented controls
                g.setColour(white(.09f));
                g.fillRoundedRectangle(r.reduced(4.f, 1.f), 5.f);
            }
            auto x = r.getX() + 14.f;
            if (item.image != nullptr) {
                item.image->drawWithin(g, {x - 2.f, r.getCentreY() - 7.f, 20.f, 14.f}, juce::RectanglePlacement::centred, active ? 1.f : .4f);
                x += 14.f;
            } else if (item.isTicked) { // a small dot marks the current choice
                g.setColour(rgb(0xf2f2f4));
                g.fillEllipse(x - 1.f, r.getCentreY() - 2.5f, 5.f, 5.f);
            }
            text(g, item.text, x + 12.f, r.getCentreY() + 4.3f, getPopupMenuFont(), rgb(!active ? 0x5d6068 : item.isTicked || highlighted ? 0xf2f2f4 : 0xc9cacf));
            if (item.subMenu != nullptr) icon(g, Icon::chevRight, r.getRight() - 14.f, r.getCentreY(), 3.f, rgb(0x6f7178));
            else if (item.shortcutKeyDescription.isNotEmpty()) text(g, item.shortcutKeyDescription, r.getRight() - 14.f, r.getCentreY() + 4.3f, uiFont(11.f), rgb(0x6f7178), juce::Justification::right);
        }

        juce::Font getAlertWindowTitleFont() override { return uiFont(15.f, "Semibold"); }

        juce::Font getAlertWindowMessageFont() override { return uiFont(11.5f); }

        juce::Font getAlertWindowFont() override { return uiFont(12.f); }

        juce::Font getTextButtonFont(juce::TextButton&, int) override { return uiFont(12.f, "Semibold"); }

        juce::Font getLabelFont(juce::Label&) override { return uiFont(11.f); }

        void drawAlertBox(juce::Graphics& g, juce::AlertWindow& w, const juce::Rectangle<int>& text_area, juce::TextLayout& layout) override {
            g.fillAll(rgb(0x1d1f25));
            g.setColour(white(.08f));
            g.drawRect(w.getLocalBounds(), 1);
            layout.draw(g, text_area.toFloat());
        }

        void drawButtonBackground(juce::Graphics& g, juce::Button& b, const juce::Colour&, const bool over, const bool down) override {
            g.setColour(white(down ? .18f : over ? .13f : .08f));
            g.fillRoundedRectangle(b.getLocalBounds().toFloat().reduced(.5f), 7.f);
        }

        void drawButtonText(juce::Graphics& g, juce::TextButton& b, bool, bool) override {
            text(g, b.getButtonText(), static_cast<float>(b.getWidth()) * .5f, static_cast<float>(b.getHeight()) * .5f + 4.f, uiFont(12.f, "Semibold"), rgb(0xe6e7ea),
                 juce::Justification::horizontallyCentred);
        }
    };

    // the help and the tips say Cmd; on Windows and Linux the same key is Ctrl
    inline juce::String keys(const juce::String& s) {
#if JUCE_MAC
        return s;
#else
        return s.replace("Cmd", "Ctrl");
#endif
    }

    // ---- value formatting ------------------------------------------------------------------------
    inline const juce::String kMinus = juce::String::fromUTF8("\xe2\x88\x92");

    // a value that rounds to zero is shown as zero, without a sign (not "-0.00")
    inline juce::String signedDb(const float v, const int decimals = 2) {
        const auto unit = std::pow(10.f, static_cast<float>(decimals));
        const auto r = std::round(v * unit) / unit;
        return (r > 0.f ? "+" : r < 0.f ? kMinus : juce::String()) + juce::String(std::abs(r), decimals);
    }

    // the two views. The mixing view was called Aurora until 2026-11-24; sessions store its number (0), so they open in Prism.
    inline const juce::StringArray kSkinNames{"Prism", "Instrument"};

    inline int skinFromProperty(const juce::var& v) {
        if (v.isString()) return v.toString().equalsIgnoreCase("instrument") ? 1 : 0; // "aurora", "prism" or anything else: the mixing view
        return juce::jlimit(0, 1, static_cast<int>(v));
    }

    inline juce::String freqNumber(const float f) { return f >= 1000.f ? juce::String(f / 1000.f, 2) : juce::String(f, f < 100.f ? 1 : 0); }

    inline juce::String freqUnit(const float f) { return f >= 1000.f ? "kHz" : "Hz"; }

    // "440", "1.2k", "-3 dB", "2,5" -> number; NaN when there is nothing to read
    inline float parseValue(const juce::String& s) {
        const auto t = s.trim().replaceCharacter(',', '.').replace(kMinus, "-").toLowerCase();
        const auto number = t.retainCharacters("+-0123456789.");
        if (number.isEmpty()) return std::numeric_limits<float>::quiet_NaN();
        return number.getFloatValue() * (t.containsChar('k') ? 1000.f : 1.f);
    }

    // "A4", "c#3+13", "Bb2": a note name (C4 is middle C), with an optional offset in cents -> Hz; NaN when it is not one
    inline float parseNote(const juce::String& s) {
        const auto nan = std::numeric_limits<float>::quiet_NaN();
        const auto t = s.removeCharacters(" ");
        if (t.isEmpty()) return nan;
        const auto letter = juce::CharacterFunctions::toUpperCase(t[0]);
        if (letter < 'A' || letter > 'G') return nan;
        constexpr int semis[7] = {9, 11, 0, 2, 4, 5, 7};
        auto semi = semis[letter - 'A'];
        const auto digitAt = [&t](const int i) { return i < t.length() && (juce::CharacterFunctions::isDigit(t[i]) || (t[i] == '-' && i + 1 < t.length() && juce::CharacterFunctions::isDigit(t[i + 1]))); };
        int i = 1;
        if (i < t.length() && t[i] == '#') { ++semi; ++i; }
        else if (i < t.length() && t[i] == 'b' && digitAt(i + 1)) { --semi; ++i; }
        if (!digitAt(i)) return nan;
        auto j = i + 1;
        while (j < t.length() && juce::CharacterFunctions::isDigit(t[j])) ++j;
        const auto midi = (t.substring(i, j).getIntValue() + 1) * 12 + semi;
        const auto cents = j < t.length() ? t.substring(j).getFloatValue() : 0.f;
        return 440.f * std::exp2((static_cast<float>(midi - 69) + cents / 100.f) / 12.f);
    }

    // 440 -> "A4", 446 -> "A4 +23"
    inline juce::String noteName(const float freq) {
        static const char* const names[12] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
        const auto exact = 69.f + 12.f * std::log2(std::max(1.f, freq) / 440.f);
        const auto midi = juce::roundToInt(exact);
        const auto cents = juce::roundToInt((exact - static_cast<float>(midi)) * 100.f);
        return juce::String(names[((midi % 12) + 12) % 12]) + juce::String(midi / 12 - 1) + (cents == 0 ? juce::String() : (cents > 0 ? " +" : " ") + juce::String(cents).replace("-", kMinus));
    }

    // ---- band model: a snapshot of the parameters plus setters that use host gestures -----------
    inline const juce::StringArray kTypeNames{"Bell", "Low Shelf", "High Cut", "High Shelf", "Low Cut", "Notch", "Band Pass", "Tilt Shelf", "Flat Tilt", "All Pass"};
    inline constexpr int kTypeMenuOrder[] = {0, 1, 3, 4, 2, 5, 6, 7, 8, 9};
    inline const juce::StringArray kChannelNames{"Stereo", "Left", "Right", "Mid", "Side"};
    inline const juce::StringArray kChannelShort{"ST", "L", "R", "M", "S"};

    struct Band {
        size_t idx{0};
        int status{0}, type{0}, order{1}, channel{0};
        float freq{1000.f}, gain{0.f}, q{1.f}, target{0.f}, threshold{-40.f}, attack{50.f}, release{500.f};
        bool dynamic{false};
        int phase{0}; // what was asked: zlp::kPhaseFollow, kPhaseMinimum, kPhaseLinear

        bool operator==(const Band&) const = default;

        bool on() const { return status == 2; }
        bool hasGain() const { return type == 0 || type == 1 || type == 3 || type == 7 || type == 8; }
        bool isCut() const { return type == 2 || type == 4; }
        float range() const { return dynamic ? target - gain : 0.f; }
        int slopeDb() const { return static_cast<int>(zlp::POrder::kOrderArray[static_cast<size_t>(juce::jlimit(0, 6, order))]) * 6; }
        // where the node sits on the dB axis
        float nodeDb() const { return !hasGain() ? 0.f : (type == 1 || type == 3) ? gain * .5f : gain; }
    };

    class Model {
    public:
        explicit Model(PluginProcessor& p) : p_(p) {}

        PluginProcessor& processor() { return p_; }

        std::vector<Band> bands; // active bands, in band-number order
        size_t selected{zlp::kBandNum};
        double sample_rate{48000.0};
        int structure{0};

        juce::RangedAudioParameter* param(const char* id, const size_t band) const { return row(id).bands[band].param; }

        float raw(const char* id, const size_t band) const {
            const auto* v = row(id).bands[band].value;
            return v != nullptr ? v->load(std::memory_order_relaxed) : 0.f;
        }

        juce::RangedAudioParameter* globalParam(const char* id) const { return row(id).global.param; }

        float global(const char* id) const {
            const auto* v = row(id).global.value;
            return v != nullptr ? v->load(std::memory_order_relaxed) : 0.f;
        }

        // re-reads everything; returns true when something that is drawn changed (every field is
        // compared: a sum of fields can come out equal for two different settings)
        bool refresh() {
            next_.clear();
            for (size_t i = 0; i < zlp::kBandNum; ++i) {
                const auto status = static_cast<int>(std::round(raw(zlp::PFilterStatus::kID, i)));
                if (status == 0) continue;
                Band b;
                b.idx = i; b.status = status;
                b.type = static_cast<int>(std::round(raw(zlp::PFilterType::kID, i)));
                b.order = static_cast<int>(std::round(raw(zlp::POrder::kID, i)));
                b.channel = static_cast<int>(std::round(raw(zlp::PLRMode::kID, i)));
                b.freq = raw(zlp::PFreq::kID, i); b.gain = raw(zlp::PGain::kID, i); b.q = raw(zlp::PQ::kID, i);
                b.target = raw(zlp::PTargetGain::kID, i); b.threshold = raw(zlp::PThreshold::kID, i);
                b.attack = raw(zlp::PAttack::kID, i); b.release = raw(zlp::PRelease::kID, i);
                b.dynamic = raw(zlp::PDynamicON::kID, i) > .5f; b.phase = juce::jlimit(0, 2, static_cast<int>(std::round(raw(zlp::PBandPhase::kID, i))));
                next_.push_back(b);
            }
            const auto sr = p_.getAtomicSampleRate();
            const auto rate = sr > 1000.0 ? sr : sample_rate;
            const auto mode = static_cast<int>(std::round(global(zlp::PFilterStructure::kID)));
            const auto same = next_ == bands && rate == sample_rate && mode == structure && selected == seen_selected_;
            bands.swap(next_);
            sample_rate = rate;
            structure = mode;
            seen_selected_ = selected;
            return !same;
        }

        // What the engine does with a band's phase, whatever was asked (the rule of zlp::Controller::wantedStructure
        // and prepareCorrectionIndices): a dynamic band is minimum phase, Linear needs a structure that can correct.
        enum Phase { kMinimumPhase, kLinearPhase, kNaturalPhase };

        // a band's dynamics switch only counts for the shapes that can be dynamic
        static bool isDynamic(const Band& b) { return b.dynamic && (b.hasGain() || b.type == 10); }

        Phase phaseOf(const Band& b) const {
            if (isDynamic(b) || b.phase == zlp::kPhaseMinimum || structure == 1 || structure == 2) return kMinimumPhase;
            if (structure == 0) return b.phase == zlp::kPhaseLinear ? kLinearPhase : kMinimumPhase;
            return structure == 5 ? kLinearPhase : kNaturalPhase;
        }

        // is anything linear phase (so: is there pre-ringing)
        bool anyLinear() const {
            return std::ranges::any_of(bands, [this](const Band& b) { return b.on() && phaseOf(b) == kLinearPhase; });
        }

        const Band* find(const size_t idx) const {
            for (const auto& b : bands) if (b.idx == idx) return &b;
            return nullptr;
        }

        int rowOf(const size_t idx) const {
            for (size_t i = 0; i < bands.size(); ++i) if (bands[i].idx == idx) return static_cast<int>(i);
            return -1;
        }

        // ---- editing: every change is a host gesture, so automation and the range link see it ---
        // a gesture the interface holds on a target gain is one the range link moves the target inside (no nesting)
        void begin(const char* id, const size_t band) {
            if (auto* q = param(id, band)) {
                if (std::strcmp(id, zlp::PTargetGain::kID) == 0) p_.rangeLink().hold(band, true);
                q->beginChangeGesture();
            }
        }

        void end(const char* id, const size_t band) {
            if (auto* q = param(id, band)) {
                q->endChangeGesture();
                if (std::strcmp(id, zlp::PTargetGain::kID) == 0) p_.rangeLink().hold(band, false);
            }
        }

        void set(const char* id, const size_t band, const float plain) {
            if (auto* q = param(id, band)) q->setValueNotifyingHost(q->convertTo0to1(q->getNormalisableRange().snapToLegalValue(plain)));
        }

        void setOnce(const char* id, const size_t band, const float plain) {
            begin(id, band);
            set(id, band, plain);
            end(id, band);
        }

        void setGlobal(const char* id, const float plain) {
            if (auto* q = globalParam(id)) {
                q->beginChangeGesture();
                q->setValueNotifyingHost(q->convertTo0to1(plain));
                q->endChangeGesture();
            }
        }

        // Dynamic range in dB relative to the gain. A static band becomes dynamic when the range leaves 0 (with the
        // automatic threshold and its own range as the detector's). A dynamic band stays dynamic at 0: a drag, a
        // wheel or a typed value that passes 0 must not reset its threshold and detector (nor, on a Linear band,
        // switch its latency off and on). `switch_off` (the DYN switch, Reset, Cmd-click) makes it static at 0.
        void setRange(const size_t band, const float range_db, const bool switch_off = false) {
            const bool was = raw(zlp::PDynamicON::kID, band) > .5f, leaves_zero = std::abs(range_db) >= .05f;
            const bool dynamic = leaves_zero || (was && !switch_off);
            if (dynamic != was) {
                setOnce(zlp::PDynamicON::kID, band, dynamic ? 1.f : 0.f);
                setOnce(zlp::PDynamicBypass::kID, band, 0.f);
                setOnce(zlp::PDynamicLearn::kID, band, dynamic ? 1.f : 0.f);
                if (dynamic) setOnce(zlp::PSideLink::kID, band, 1.f);
            }
            set(zlp::PTargetGain::kID, band, juce::jlimit(-30.f, 30.f, raw(zlp::PGain::kID, band) + (dynamic ? range_db : 0.f)));
        }

        // Q a new band starts with: 1 for bells, notches and cuts (a cut's Q is scaled so that 1 is the flat,
        // Butterworth one: zlp::effectiveQ), 0.707 for the other shapes
        static float defaultQ(const int type) { return type == 0 || type == 2 || type == 4 || type == 5 ? 1.f : .707f; }

        // slope a new band starts with: 24 dB/oct for cuts, the parameter's default for the rest
        static int defaultOrder(const int type) { return type == 2 || type == 4 ? 2 : zlp::POrder::kDefaultI; }

        // `order` < 0: the shape's default slope
        size_t addBand(const float freq, const float gain, const int type = 0, const int order = -1) {
            for (size_t i = 0; i < zlp::kBandNum; ++i) {
                if (raw(zlp::PFilterStatus::kID, i) > .5f) continue;
                // a slot that was used before must not hand anything on: every setting of the band goes back to
                // its default (slope, timing, detector and the rest), then the new band's own values go in. A
                // leftover threshold of -19 dB, for one, made the next band's automatic threshold sit 21 dB too high.
                setOnce(zlp::PDynamicON::kID, i, 0.f);
                for (const auto* id : kBandResetIds) {
                    if (auto* q = param(id, i)) {
                        q->beginChangeGesture();
                        q->setValueNotifyingHost(q->getDefaultValue());
                        q->endChangeGesture();
                    }
                }
                setOnce(zlp::PFilterType::kID, i, static_cast<float>(type));
                setOnce(zlp::POrder::kID, i, static_cast<float>(order >= 0 ? order : defaultOrder(type)));
                setOnce(zlp::PFreq::kID, i, freq);
                setOnce(zlp::PGain::kID, i, gain);
                setOnce(zlp::PTargetGain::kID, i, gain);
                setOnce(zlp::PQ::kID, i, defaultQ(type));
                setOnce(zlp::PFilterStatus::kID, i, 2.f);
                selected = i;
                return i;
            }
            return zlp::kBandNum;
        }

        void removeBand(const size_t band) {
            setOnce(zlp::PDynamicON::kID, band, 0.f);
            setOnce(zlp::PFilterStatus::kID, band, 0.f);
            if (selected == band) selected = zlp::kBandNum;
        }

        // dB of one band (with its target gain when `at_target`) at the angular frequencies `ws`
        void response(const Band& b, std::span<float> ws, std::span<float> out_db, const bool at_target = false) {
            const auto nyquist = static_cast<float>(sample_rate * .5);
            const auto scale = global(zlp::PGainScale::kID) / 100.f;
            const auto gain = juce::jlimit(-30.f, 30.f, (at_target ? b.target : b.gain) * scale);
            const zldsp::filter::FilterParameters para{
                static_cast<zldsp::filter::FilterType>(b.type), zlp::POrder::kOrderArray[static_cast<size_t>(juce::jlimit(0, 6, b.order))],
                static_cast<double>(std::min(b.freq, nyquist * .999f)), static_cast<double>(gain),
                zlp::effectiveQ(b.type, b.q, gain, global(zlp::PGainQInteraction::kID) > .5f)};
            ideal_.prepare(sample_rate);
            ideal_.forceUpdate(para);
            ideal_.updateMagnitudeSquare(ws, out_db);
            for (auto& v : out_db) v = 10.f * std::log10(std::max(v, 1e-12f));
        }

    private:
        // what a new band resets (zlp::getParameterLayout's per-band list, minus status and dynamic on, which
        // addBand sets itself in order)
        static constexpr std::array<const char*, 28> kBandResetIds{
            zlp::PFilterType::kID, zlp::POrder::kID, zlp::PLRMode::kID, zlp::PFreq::kID, zlp::PGain::kID, zlp::PTargetGain::kID, zlp::PQ::kID,
            zlp::PDynamicLearn::kID, zlp::PDynamicBypass::kID, zlp::PDynamicRelative::kID, zlp::PSideSwap::kID, zlp::PSideLink::kID,
            zlp::PThreshold::kID, zlp::PKneeW::kID, zlp::PAttack::kID, zlp::PRelease::kID, zlp::PDynamicRMSLength::kID, zlp::PDynamicRMSMix::kID,
            zlp::PDynamicSmooth::kID, zlp::PSideFilterType::kID, zlp::PSideOrder::kID, zlp::PSideFreq::kID, zlp::PSideQ::kID,
            zlp::PSpectralON::kID, zlp::PSpectralDensity::kID, zlp::PBandPhase::kID, zlp::PPassScaleON::kID, zlp::PPassScaleV::kID};

        PluginProcessor& p_;
        std::vector<Band> next_;
        size_t seen_selected_{zlp::kBandNum};
        zldsp::filter::Ideal<float, 16> ideal_;

        // Every parameter is looked up by name once and then kept: the interface reads some three
        // hundred values a frame, and building a name string for each was most of that cost.
        struct Slot { juce::RangedAudioParameter* param{nullptr}; std::atomic<float>* value{nullptr}; };
        struct Row { const char* id{nullptr}; std::array<Slot, zlp::kBandNum> bands{}; Slot global{}; };
        mutable std::vector<std::unique_ptr<Row>> rows_;

        const Row& row(const char* id) const {
            for (const auto& r : rows_) if (r->id == id || std::strcmp(r->id, id) == 0) return *r;
            auto r = std::make_unique<Row>();
            r->id = id;
            r->global = {p_.parameters_.getParameter(id), p_.parameters_.getRawParameterValue(id)};
            for (size_t i = 0; i < zlp::kBandNum; ++i) {
                const auto name = juce::String(id) + juce::String(static_cast<int>(i));
                r->bands[i] = {p_.parameters_.getParameter(name), p_.parameters_.getRawParameterValue(name)};
            }
            rows_.push_back(std::move(r));
            return *rows_.back();
        }
    };

    // ---- spectrum analyser -------------------------------------------------------------------------
    // dB (or power) at 240 log-spaced frequencies from 20 Hz to 20 kHz
    using Grid = std::array<float, 240>;

    inline float powerToDb(const float power) { return 10.f * std::log10(power + 1e-14f); }

    // The newest audio of a tap, read out as the power around each grid frequency. Two FFTs: a long
    // one (16384 points, 2.9 Hz bins at 48 kHz) for the low end, where a short one puts neighbouring
    // points of the display into the same bin, and a short one (4096 points) above, where the long
    // window would smear every hit. It keeps no memory of earlier frames: whoever listens owns its
    // own smoothing (see Spectrum), so one Analyzer can serve any number of sources.
    class Analyzer {
    public:
        static constexpr int kLongOrder = 14, kLong = 1 << kLongOrder, kShortOrder = 12, kShort = 1 << kShortOrder, kPoints = 240;
        static constexpr float kLongBelow = 300.f, kShortAbove = 600.f; // the two are cross-faded in between

        Analyzer() : long_fft_(kLongOrder), short_fft_(kShortOrder), long_window_(kLong), short_window_(kShort), frame_(kLong), re_(kLong), im_(kLong),
                     long_power_(kLong / 2 + 1), short_power_(kShort / 2 + 1) {
            const auto hann = [](std::vector<float>& w) {
                for (size_t i = 0; i < w.size(); ++i) w[i] = .5f - .5f * std::cos(2.f * juce::MathConstants<float>::pi * static_cast<float>(i) / static_cast<float>(w.size()));
            };
            hann(long_window_);
            hann(short_window_);
            // +4.5 dB per octave around 1 kHz reads flat for music
            for (int i = 0; i < kPoints; ++i) tilt_[static_cast<size_t>(i)] = std::pow(frequencyAt(i) / 1000.f, .45f * std::log2(10.f));
        }

        static float frequencyAt(const int i) { return 20.f * std::pow(1000.f, static_cast<float>(i) / (kPoints - 1)); }

        static int pointAt(const float freq) {
            return juce::jlimit(0, kPoints - 1, juce::roundToInt(std::log(freq / 20.f) / std::log(1000.f) * (kPoints - 1)));
        }

        // power per grid point (1 = a full-scale sine, before the tilt) of the input or the output
        void analyse(const Tap& tap, const bool is_post, const double sr, Grid& power, const int channel = Tap::kStereo) {
            // at high sample rates the long frame is read at half rate, so the low end keeps its resolution
            const size_t stride = sr > 50000.0 ? 2 : 1;
            const auto long_hz = static_cast<float>(sr) / static_cast<float>(stride) / kLong, short_hz = static_cast<float>(sr) / kShort;
            spectrum(tap, is_post, channel, long_fft_, long_window_, stride, long_power_);
            spectrum(tap, is_post, channel, short_fft_, short_window_, 1, short_power_);
            const auto width = std::exp2(1.f / 24.f); // a twelfth of an octave around each point
            for (int i = 0; i < kPoints; ++i) {
                const auto f = frequencyAt(i), lo = f / width, hi = f * width;
                const auto w = juce::jlimit(0.f, 1.f, std::log(kShortAbove / f) / std::log(kShortAbove / kLongBelow)); // 1 = all long
                float p = 0.f;
                if (w > 0.f) p += w * bandMean(long_power_, lo / long_hz, hi / long_hz);
                if (w < 1.f) p += (1.f - w) * bandMean(short_power_, lo / short_hz, hi / short_hz);
                power[static_cast<size_t>(i)] = p * tilt_[static_cast<size_t>(i)];
            }
        }

    private:
        zldsp::fft::RFFT<float> long_fft_, short_fft_;
        std::vector<float> long_window_, short_window_, frame_, re_, im_, long_power_, short_power_;
        Grid tilt_{};

        void spectrum(const Tap& tap, const bool is_post, const int channel, zldsp::fft::RFFT<float>& fft, const std::vector<float>& window, const size_t stride,
                      std::vector<float>& out) {
            const auto n = window.size();
            tap.read(is_post, channel, frame_.data(), n, stride);
            for (size_t i = 0; i < n; ++i) frame_[i] *= window[i];
            fft.forward(frame_.data(), {re_.data(), im_.data()});
            // Hann window, amplitude spectrum: 1 = full-scale sine
            const auto norm = 1.f / (static_cast<float>(n) * static_cast<float>(n) * .0625f);
            for (size_t b = 0; b < out.size(); ++b) out[b] = (re_[b] * re_[b] + im_[b] * im_[b]) * norm;
        }

        // The mean of the spectrum between two fractional bins, taking it as straight lines between
        // bins. Where a band is narrower than a bin this interpolates instead of jumping bin to bin.
        static float bandMean(const std::vector<float>& p, float lo, float hi) {
            const auto last = static_cast<float>(p.size() - 1);
            lo = juce::jlimit(1.f, last - .01f, lo);
            hi = juce::jlimit(lo + .001f, last, hi);
            const auto at = [&p](const float b) {
                const auto i = static_cast<size_t>(b);
                return p[i] + (p[std::min(i + 1, p.size() - 1)] - p[i]) * (b - static_cast<float>(i));
            };
            const auto i0 = static_cast<size_t>(lo), i1 = static_cast<size_t>(hi);
            if (i0 == i1) return .5f * (at(lo) + at(hi));
            auto sum = .5f * (at(lo) + p[i0 + 1]) * (static_cast<float>(i0 + 1) - lo);
            for (auto i = i0 + 1; i < i1; ++i) sum += .5f * (p[i] + p[i + 1]);
            sum += .5f * (p[i1] + at(hi)) * (hi - static_cast<float>(i1));
            return sum / (hi - lo);
        }
    };

    // One listener's view of a spectrum: smoothed in the power domain, by time (not by frame count),
    // so it looks the same at any refresh rate. Quick to rise, falls at about 20 dB a second.
    struct Spectrum {
        Grid power{}, db{};

        Spectrum() { db.fill(-140.f); }

        void follow(const Grid& raw, const double dt, const double up = .025, const double down = .22) {
            const auto a = static_cast<float>(1.0 - std::exp(-dt / up)), r = static_cast<float>(1.0 - std::exp(-dt / down));
            for (size_t i = 0; i < power.size(); ++i) {
                power[i] += (raw[i] - power[i]) * (raw[i] > power[i] ? a : r);
                db[i] = powerToDb(power[i]);
            }
        }
    };

    // true when a frame carries signal: its loudest stretch is above -80 dB
    inline bool audible(const Grid& power) { return *std::ranges::max_element(power) > 1e-8f; }
}
