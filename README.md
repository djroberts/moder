# Moder

Wavetable synth. Engine is plain C++20 (`engine/`), plugin shell is JUCE (`plugin/`).

## Layout

```
engine/   framework-free DSP: FFT, WAV reader, band-limited wavetables, 8-slot oscillator, AHDSR, voices
plugin/   JUCE AudioProcessor (AU / VST3 / Standalone), parameters, state, async source loading, editor
tests/    engine tests (incl. measured aliasing) + headless plugin tests
```

## Build

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release        # fetches JUCE 9.0.7
cmake --build build -j
ctest --test-dir build --output-on-failure
```

Engine + tests only (no JUCE download): `-DMODER_BUILD_PLUGIN=OFF`.
Install plugins into `~/Library/Audio/Plug-Ins` after build: `-DMODER_COPY_PLUGIN=ON`.
To build and install only the VST3 instrument: `./build-vst3.sh`.

Artefacts: `build/plugin/Moder_artefacts/Release/{AU,VST3,Standalone}`.

## Sound engine

- **Osc 1**: Octave (±4), Step (±12 semitones), Fine (±100 cents). It has 8 generator slots (tabs), and all
  of them read one shared per-sample phase buffer, so they stay in exact sync.
- **Generator per slot**:
  - *Basic*: sine, saw, pulse or triangle. **Width** sets the pulse duty cycle (50 % = square). The pulse
    is the band-limited saw minus a copy shifted by the width, so it stays alias-free at any width.
    **Model** (from aptum) gives the basic shapes an analog character: Ideal, Mini D, Curtis 3340,
    SSM 2030, OB SEM or Juno DCO. Each model is drawn per half-octave pitch band from physical-ish
    parameters (ramp curvature, flyback time, reset spike, triangle skew/notch/slew, sine shaper,
    drive, AC coupling, output low-pass), so the shape changes with pitch like the hardware. Bands are
    ordinary band-limited mip tables and crossfade by pitch. Models are loudness-matched to Ideal at
    110 Hz (`engine/src/AnalogModels.cpp`).
  - *Waveform*: any `.wav` single cycle, e.g. from the presets folder.
  - *Wavetable*: a multi-frame `.wav` (frames come from the Serum `clm ` chunk, or 2048-sample frames),
    or a whole folder with one frame per file. **Index** morphs between neighbouring frames.
- **Every slot** also has:
  - **Octave** (±4) relative to the oscillator. The shared phase runs over a 16-cycle super-cycle, so
    octaves down stay sample-locked to the other slots.
  - **Phase** (0-360°), an offset within the slot's own cycle, i.e. after its octave.
  - **Pan** (L 100 .. C .. R 100), an equal-power balance of the whole slot. Unison spread applies around it.
  - **Unison** (1-16 voices) with Detune (cents, outermost voices), Blend (detuned voices vs. centre)
    and Spread (stereo). Output is power-normalised. With an odd voice count, the centre voice stays
    exactly on the shared phase.
    - **STACK** (own panel with an on/off switch) adds pitches on top of the note, also without unison:
      **Pitches** (1-4), **Interval** Octaves, Oct + 5th, Major, Minor, Sus 4 or 7th; **Direction** Up,
      Down or Centered (each step adds a pitch above *and* below). Every stack pitch always gets at least
      one voice (Unison off + Stack 1 = the note plus its octave, not detuned).
    - **Assign** deals the stack pitches to the unison voices: *Outward* (root in the middle, highest
      pitch outermost, symmetric in stereo), *Alternate* (cycle left to right), *Low > High* (pitch rises
      left to right) or *Scatter* (fixed random deal).
    - Controls that can't do anything (Detune / Blend / Curve with one voice, the stack with STACK off)
      are disabled.
    - **Detune curve**: Linear, Super (inner voices close, outer far), Inverse or Random.
    - **Rand**: start-phase randomisation per note (0 = all voices start together).
    - Every voice picks its own mip level, so stacked high voices don't dull the root
      (`engine/include/moder/Unison.h` holds the layout, shared by the engine and the UI).
- The output is stereo: unison spread pans the voices with equal power.
- **Env 1 (amp)**: AHDSR, the aptum envelope plus a Hold stage. Attack, decay and release each have a
  curve (-1..1).
- Files load on a background thread. The audio thread reads plain pointers, and a replaced table is freed
  only after two further audio blocks (`plugin/src/SourceManager.h`).

## Anti-aliasing

Each waveform is a partial spectrum. `BandlimitedTable` renders it via inverse FFT into mip levels
spaced 1/4 octave apart. The oscillator picks the richest level whose top partial either stays
below Nyquist or folds back above 20 kHz. Tables are 16x oversampled relative to their top partial,
so cubic interpolation error stays under about -100 dB. `EngineTests` measures this on rendered output.

## Presets / wavetables

`presets/` holds bundled content (currently the CC0 AKWF single-cycle wavetables, ~4,400 files).
Each build copies it to `~/Documents/Moder/Presets` (only changed files; override with
`-DMODER_PRESET_DIR=...`, disable with `-DMODER_COPY_PRESETS=OFF`).
