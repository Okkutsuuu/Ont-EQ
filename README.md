# Ont-EQ

Ont-EQ is a free, open-source parametric equalizer plugin by Ontivum Audio, for mixing and mastering.
It is a derivative of [ZL Equalizer](https://github.com/ZL-Audio/ZLEqualizer) by zsliu98 and, like it,
is licensed under the GNU Affero General Public License version 3 (AGPLv3).

Source: https://github.com/Paxie-5/Ont-EQ

Status: beta. Built and tested on macOS (Apple Silicon) as Audio Unit and VST3. Windows and Linux
builds have not been tried yet.

## What it does

- Up to 24 bands: bell, shelves, cuts (6 to 96 dB/oct), notch, band pass, tilt, all pass.
- Two views of the same EQ: Prism, for mixing (drag on the curve, live analyser), and Instrument,
  for mastering (every band on a module with exact values).
- Dynamic bands with an automatic threshold, a range handle on the curve and a threshold bar.
- Spectral dynamics: a dynamic band can react per frequency inside its range.
- Phase per band: Auto (follows the mode), Minimum or Linear.
- Honest Compare: bypass at matched loudness, and a blind test.
- Four snapshots (A to D, saved with the session), a named history of every change, presets, master
  versions with notes, and a recall sheet.
- Suggestions, a collision view between instances, matching to a reference track.
- Character (Clean, Subtle, Warm saturation) and output pan.

## Changes from ZL Equalizer

As required by the AGPLv3 (section 5), this is a modified version of ZL Equalizer. The fork starts at
upstream commit `41261b0` (ZL-Audio/ZLEqualizer, 2026-11-20). Changes made since, through 2026-11-25:

- The whole user interface is new (`source/ont/`). The upstream interface (`source/panel`, `source/gui`)
  was removed.
- Engine additions in `source/zlp/`: spectral dynamics (`spectral_stage.hpp`), the output stage with
  Character and pan (`output_stage.hpp`), Honest Compare (`compare_matcher.hpp`), phase per band, the link
  between a band's gain and its dynamic range (`range_link.hpp`), and changes to the controller for these.
- The processor (`source/PluginProcessor.*`) keeps the snapshots, the history and the session extras,
  writes a state version, and guards its input against inf and NaN.
- Test modes in the standalone app (`source/dsp_test.hpp`, `source/ont/ui_test.cpp`,
  `source/standalone_app.cpp`).
- New name, bundle identifiers and plugin codes, so Ont-EQ and ZL Equalizer can be installed side by side.

## Build from source

You need Clang (AppleClang 16 or newer, or LLVM/Clang 17 or newer), CMake 3.25 or newer and Ninja.
On Linux, install the dependencies first:

```console
sudo apt-get update && sudo apt install libasound2-dev libx11-dev libxcomposite-dev libxcursor-dev libxext-dev libxinerama-dev libxrandr-dev libxrender-dev libfreetype-dev libfontconfig1-dev libxi-dev
```

Then, from a clone of this repository:

```console
git submodule update --init --recursive
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DZL_JUCE_FORMATS="AU;VST3;Standalone" -DZL_HWY_STATIC_TARGET=NEON -DZL_JUCE_COPY_PLUGIN=FALSE .
cmake --build build --config Release
```

- `ZL_JUCE_FORMATS`: the plugin formats to build, for example `"VST3;LV2;Standalone"` on Linux.
- `ZL_HWY_STATIC_TARGET`: the SIMD target. `NEON` on arm64; on x86-64 `SSE2`, `SSE4` or `AVX2`, whichever
  your CPU supports.
- `ZL_EQ_BAND_NUM`: the number of bands, 24 by default. Builds with different numbers are not compatible.
- The plugins are in `build/OntEQ_artefacts/Release`. On macOS, sign the finished bundles before you use
  them, for example ad hoc: `codesign --force --deep --sign - build/OntEQ_artefacts/Release/AU/Ont-EQ.component`.

### Tests

The standalone app has three test modes that need no audio device:

```console
build/OntEQ_artefacts/Release/Standalone/Ont-EQ.app/Contents/MacOS/Ont-EQ --dsptest
build/OntEQ_artefacts/Release/Standalone/Ont-EQ.app/Contents/MacOS/Ont-EQ --selftest
build/OntEQ_artefacts/Release/Standalone/Ont-EQ.app/Contents/MacOS/Ont-EQ --uitest
```

`--dsptest` measures the engine against the maths (responses, latency, clicks, stability, state),
`--selftest` checks the processor's state features, and `--uitest` drives the interface the way the
mouse does and checks the parameters it leaves behind.

## Known limits

- The interface uses the macOS system font. On other systems it falls back to the embedded Inter, which
  has not been checked by eye yet.
- Clash (the collision view) sees only Ont-EQ instances in the same host process and of the same format.
- The macOS builds are not notarised yet.

## License

Ont-EQ is licensed under the AGPLv3, as found in [LICENSE.md](LICENSE.md). If you run a modified version
for users over a network, or distribute it, you must offer them its complete source code under the same
license.

Copyright (c) 2023-2026 [zsliu98](https://github.com/zsliu98) (ZL Equalizer)

Copyright (c) 2026 Ontivum Audio (the changes listed above)

The ZL Audio and ZL Equalizer logos are not covered by the license and are not used by Ont-EQ.

Third-party components:

- [JUCE](https://github.com/juce-framework/JUCE) (AGPLv3), see [licenses/JUCE_LICENSE.md](licenses/JUCE_LICENSE.md)
- JUCE template from [pamplejuce](https://github.com/sudara/pamplejuce)
- [Highway](https://github.com/google/highway) by Google
- [Material Symbols](https://github.com/google/material-design-icons) by Google
- [Inter](https://github.com/rsms/inter) by The Inter Project Authors (SIL Open Font License 1.1)

## Credits

Ont-EQ would not exist without ZL Equalizer: its filters, dynamics, linear-phase correction, analyser
and EQ matching are zsliu98's work. The DSP references below are upstream's.

Yuriy Ivantsov. *On the Ideal Bilinear and Biquadratic Digital Filter*. (2025).

Yuriy Ivantsov. *On the State Space of a Linear Digital Filter*. (2025).

Tomás Oliveira e Silva. [*Rational Orthonormal Functions on the Unit Circle and on the Imaginary Axis, with Applications in System Identification*](https://sweet.ua.pt/tos/bib/8.2.pdf). (1999).

Cleve Moler. [*Makima Piecewise Cubic Interpolation*](https://blogs.mathworks.com/cleve/2019/04/29/makima-piecewise-cubic-interpolation/). MathWorks Blogs. (2019).

Nigel Redmon. *Cascading filters*. (2016).

Martin Vicanek. *Matched One-Pole Digital Shelving Filters*. (2019).

Martin Vicanek. *Matched Second Order Digital Filters*. (2016).

Aaron Wishnick. *Time-Varying Filters for Musical Applications*. DAFx. (2014).
