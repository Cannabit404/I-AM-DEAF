# I Am Deaf — VST3 Sidechain Ducker

A stereo sidechain ducking compressor VST3 plug-in built with [JUCE](https://juce.com).
It ducks the main signal whenever a trigger signal exceeds the threshold — either an
external **sidechain bus** (e.g. a voice or podcast track ducking your music) or the
**main signal itself** (internal trigger mode).

## Features

- Sidechain input bus (stereo) or internal trigger
- Threshold, Ratio (quadratic mapping, up to ∞:1), Attack, Release
- Peak or RMS detection
- Sidechain HPF / LPF (one-pole each, only applied to the sidechain path)
- Mix (0–100 % ducking amount) and Output trim (±24 dB)
- Front Cut: max hold per engagement (the duck never stays engaged longer than the knob)
- Bypass (exposed as the canonical VST3 host bypass) and Polarity (Ø) invert as a null-test aid
- Oscilloscope editor with main/sidechain traces, a gain-reduction meter and a
  BS.1770 K-weighted loudness meter (momentary / short-term LUFS + peak dBFS)

## Build

Requirements: CMake ≥ 3.22, a C++17 compiler (tested with MSVC 2022 on Windows 11),
and **JUCE 9.0.7**. JUCE is not vendored — clone it into the repository root:

```sh
git clone --branch 9.0.7 --depth 1 https://github.com/juce-framework/JUCE.git JUCE
```

Then configure and build:

```sh
cmake -S . -B build
cmake --build build --config Release
```

That is for Visual Studio generators (the default on Windows), which pick the
configuration at build time. Single-configuration generators such as Ninja or
Makefiles ignore `--config`; choose the configuration when configuring instead,
otherwise the build is unoptimised and lands in a different folder:

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
```

The plug-in lands in `build/IAMDeaf_artefacts/Release/VST3/`. To install it, copy the
`I Am Deaf.vst3` bundle into your system VST3 directory
(Windows: `C:\Program Files\Common Files\VST3\`).

With MSVC the C/C++ runtime is linked statically, so the plug-in does not need the
Visual C++ redistributable on the machine it runs on.

### Windows installer

`installer/InnoSetup.iss` (Inno Setup 6.3 or later) packs the bundle into a setup.exe
that installs it into the system VST3 directory and adds an uninstall entry. Copy the
built `I Am Deaf.vst3` bundle into `dist\I Am Deaf v2.13\`, then run from the
repository root:

```bat
ISCC installer\InnoSetup.iss
```

The installer does not contain the Visual C++ redistributable, so package only a
bundle built from version 2.13 or later (earlier builds link the runtime dynamically).

The setup.exe is written next to the bundle. `/DMyAppVersion=<x.y>` sets another
version (the default folder name follows it) and `/DMyDist="<folder>"` another
folder. For a new release, change the version in both `CMakeLists.txt`
(`project(IAMDeaf VERSION ...)`, which is written into the plug-in binary) and
`MyAppVersion` in the installer script.

## Automated test (headless host)

The repository ships with a minimal console host (`TestHost/`) that loads the built
binary through `juce_audio_processors_headless`, feeds it deterministic test signals
and measures the ducking behaviour. It is registered with CTest, and building it
also (re)builds the plug-in it loads:

```sh
cmake --build build --config Release --target TestHost
ctest --test-dir build -C Release --output-on-failure
```

CTest passes the path of the built bundle to the host; add `-V` to see the output of
a passing run. To run the host directly, pass the bundle path yourself:

```sh
./build/TestHost_artefacts/Release/TestHost.exe "build/IAMDeaf_artefacts/Release/VST3/I Am Deaf.vst3"
```

It prints one line per check and exits `0` when everything passes
(`76 / 76 checks passed`). Coverage:

| Test | Verifies |
|------|----------|
| Parameter export | the 14 DSP parameters and 7 scope settings reach the host by name (ids are printed, not asserted) |
| A | internal trigger ducks the main signal (~17 dB at Threshold −24, Ratio 200) |
| A2 | signal below threshold passes through unchanged |
| B | sidechain bus routing (4-channel buffer) drives ducking and releases |
| C | bypass is a bit-exact pass-through, also with Polarity on, Output −12 dB and Mix 50 %; releasing bypass with a silent sidechain does not bring back the earlier duck |
| D | Output trim −12 dB lowers the level by 12 dB (±0.5 dB) |
| E | SC HPF shapes the detector (filtered trigger ducks far less) |
| F | the offline `DuckingEngine` (used by the paused preview) reproduces the real-time DSP (largest difference below 1e-5) |
| G | Front Cut: max hold per engagement (sustained + one-shot) |
| H | null paths (Mix 0 / silent sidechain are bit-exact) + polarity invert |
| I | loudness meter: BS.1770 K-weighted LUFS floor, level, linearity (−6.02 dB) + peak |
| J | Front Cut ducks again on every hit: with −36 dBFS bleed between the hits, without a gain step when a hit lifts the hold, for 30 ms hits every 130 / 150 ms that arrive during the forced release, as deep as the envelope allows on the hits after the first (Attack 30 ms, Front Cut 20 ms, Release 120 and 1000 ms), and on the first loud hit over a quieter noise bed |
| K | a NaN, Inf or 3e38 sample on the sidechain (SC filter off and on, Release 120 and 1000 ms): the output stays finite and the duck is back to normal 1 s later |
| L | the output is bit-identical for 64-, 480- and 4096-sample host blocks and for changing block sizes with a zero-length block |
| M | state: a saved state brings back every parameter and the same output; a foreign root tag and random bytes are ignored; a NaN value loads the parameter's default |

Notes for test writers: the bus layout can only be changed while the plug-in is
inactive (call `releaseResources()` before `setBusesLayout`, as real hosts do), and
parameter values travel normalised 0–1 through the host — see `TestHost/Main.cpp`
for the exact patterns.

## Using the sidechain

In your DAW, enable the plug-in's **Sidechain** input bus and route a track to it
(wording varies by host). With `Trigger = Sidechain` (default) the sidechain drives
the ducking; `Trigger = Internal` makes the main signal duck itself.

## Licensing

JUCE is dual-licensed (AGPLv3 or a commercial licence) — see
<https://juce.com/legal/juce-9-licence/>. Any use of this plug-in source with JUCE
requires complying with one of those terms.