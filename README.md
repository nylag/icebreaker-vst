# ICE BREAKER (beta)

**ICE BREAKER** is a tempo-synced VST3 modulation sequencer effect built with the Steinberg VST3 SDK 3.8.1 and VSTGUI.

It is a stereo audio effect (Fx|Modulation) that draws rhythmic modulation shapes across four lanes and applies them to the input signal.

## What it does

- **Lanes** (top to bottom): amp-gain scope, amp, filter (low-pass SVF), wavefolder (labelled DISTORT), pitch (granular, +/-12 st). Processing order is pitch -> wavefold -> filter -> amp -> master dry/wet -> peak limiter. Row 1 is the top of the window and every lane shares its exact time axis and playhead; drag a START SHIFT slider to slide the slice waveforms in their rows.
- **Timing**: host tempo synced; loop 1-4 measures; follows host time signature (or a manual override); 32nd-note edit grid; each beat outlined. Changing loop length rescales all lanes in step with the scope.
- **Slices**: left-click a slice to cut at the quantised point, right-click to glue it to the next slice (keeps the left slice's palette).
- **Palette**: 16 morphing cells (tall waveform display, start/end shape, morph centre, reverse, pencil to draw) plus the \
ull\/\eset\ cell below for per-slice lane bypass. Each colour has a speed row above its footer: **1x / 2x / 3x / 4x** buttons plus a tiny variable-speed knob (0.1-11 cycles per slice; 1x restores the native single-cycle waveform). The footer strip has **DRAG TO SLICE** (the only place you can drag a colour from) and **RANDOMIZE** (random start/end shape, morph centre and reverse for that colour). Drop a WAV file on a cell to load a custom shape (first 2 s, mono, DC-removed, peak-normalised). The 16 colours are a bright, full-spectrum rainbow (red -> orange -> yellow -> green -> cyan -> blue -> violet -> magenta) with each column's top and bottom cells on complementary hues; each card is colour-tinted with a solid colour chip along its top edge (matching the strip on each lane slice), and the canvas is neutral charcoal so the colours read true.
- **Master output** (top-right, next to the loop controls): vertical **master dry/wet** slider (default 100% wet), vertical **peak limiter** (top = open/bypass, middle = gentle compression, bottom = hard 0 dBFS ceiling) and a vertical stereo **output VU meter** with latched clip LEDs (click the meter to clear the clip indicators).
- **Right column**: wet/dry for AMP, FILTER and DISTORT; weight for PITCH, with the function name to the right of each knob; a 0-100 start-shift slider under each.
- Footer credit: **ICE BREAKER (beta)** / Rylan White - allhousemusic.com (the domain opens the website).

## Build (Windows)

Prerequisites: CMake 3.25+, Visual Studio 2022 C++ toolchain, Git.

```powershell
git clone --depth 1 --recurse-submodules --shallow-submodules https://github.com/steinbergmedia/vst3sdk.git external/vst3sdk
cmake -S . -B build -G \"Visual Studio 17 2022\" -A x64 -DSMTG_CREATE_PLUGIN_LINK=0
cmake --build build --config Release --target modseq modseq_tests --parallel 8
```

Outputs:
- `build\VST3\Release\IceBreaker.vst3` — VST3 bundle
- `build\modseq\Release\modseq_tests.exe` — offline DSP/core verification suite
- `build\bin\Release\validator.exe` — Steinberg VST3 plug-in validator

Run verification:

```powershell
.\build\modseq\Release\modseq_tests.exe
.\build\bin\Release\validator.exe .\build\VST3\Release\IceBreaker.vst3
```

## Install

Copy `build\VST3\Release\IceBreaker.vst3` into your VST3 folder. On Windows the per-user folder is:

```
%LOCALAPPDATA%\Programs\Common\VST3\IceBreaker.vst3
```

Rescan plug-ins in your DAW if it was already running.

## Limitations

- No sidechain/ducking source yet (lane evaluation is modular so an envelope/MIDI source can be added).
- No oversampling.
- The scope shows a static preview when no audio is running.

## Credits

ICE BREAKER (beta) by Rylan White — [allhousemusic.com](https://allhousemusic.com)
