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

The plug-in lands in `build/IAMDeaf_artefacts/Release/VST3/`. To install it, copy the
`I Am Deaf.vst3` bundle into your system VST3 directory
(Windows: `C:\Program Files\Common Files\VST3\`).

## Automated test (headless host)

The repository ships with a minimal console host (`TestHost/`) that loads the built
binary through `juce_audio_processors_headless`, feeds it deterministic test signals
and measures the ducking behaviour:

```sh
cmake --build build --config Release --target TestHost
./build/TestHost_artefacts/Release/TestHost.exe        # or pass a .vst3 path as argument
```

It prints one line per check and exits `0` when everything passes
(`50 / 50 checks passed`). Coverage:

| Test | Verifies |
|------|----------|
| Parameter export | all plug-in parameters reach the host with stable ids |
| A | internal trigger ducks the main signal (~17 dB at Threshold −24, Ratio 200) |
| A2 | signal below threshold passes through unchanged |
| B | sidechain bus routing (4-channel buffer) drives ducking and releases |
| C | bypass is bit-exact pass-through |
| D | Output trim applies exactly |
| E | SC HPF shapes the detector (filtered trigger ducks far less) |
| F | the offline `DuckingEngine` (used by the paused preview) reproduces the real-time DSP sample-exact |
| G | Front Cut: max hold per engagement (sustained + one-shot) |
| H | null paths (Mix 0 / silent sidechain are bit-exact) + polarity invert |
| I | loudness meter: BS.1770 K-weighted LUFS floor, level, linearity (−6.02 dB) + peak |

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
<https://juce.com/legal/juce-licence/>. Any use of this plug-in source with JUCE
requires complying with one of those terms.