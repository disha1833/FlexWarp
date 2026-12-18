# FlexWarp — Smart Audio Timing Quantizer (VST3 / Standalone)

A lightweight **JUCE (C++17)** VST3 & Standalone audio timing quantizer inspired by **Ableton Live Warp** and **Logic Pro / GarageBand Flex Time**, designed specifically to solve FL Studio NewTime's BPM-sync, CPU, and transient-detection pain points—especially for flowing polyphonic recordings like **finger-picking acoustic guitar**.

## Key Features

- **Smart Polyphonic Transient Detection (`ComplexFlux + NINOS² + HFC`)**
  - **Guitar / Polyphonic mode**: Combines **SuperFlux/ComplexFlux** (quarter-tone log filterbank, 3-bin frequency max-filter vibrato suppression, Local Group Delay tremolo suppression) with **NINOS²** (normalized spectral sparsity with top-6% harmonic peak trimming) so newly plucked strings are caught cleanly even underneath loud ringing chords.
  - **Confidence-scored markers**: Real-time **Sensitivity** slider shows/hides candidate transients instantaneously without re-analyzing the audio.
  - **Onset backtracking + attack sizing**: Locates exact pluck start and protects the attack window (~12–42 ms).
- **Asymmetric Hybrid Warping (Zero-Robot Guitar Feel)**
  - **Protected Attack**: Initial pluck/hit plays untouched at raw `1.0x` speed.
  - **Lengthening (`dst > src`)**: Pure polyphonic elastic sustain stretch using **Signalsmith Stretch** (MIT).
  - **Shortening (`dst < src`)**: Blends gentle elastic tightening (capped at a natural limit) with a **phase/correlation-aligned equal-power crossfade trim** so both attack and release overtones stay organic. Adjustable via the **Shorten Blend** slider (`Elastic ↔ Hybrid ↔ Trim`).
- **Ultra-Lightweight Live CPU (Incremental Segment Caching)**
  - Dragging a warp marker only re-renders the **two adjacent segments** on a background thread; unchanged segments come straight out of cache.
  - Live playback reads directly from the pre-rendered buffer (< 1% CPU).
- **Independent Manual BPM + DAW Sync**
  - Switch freely between **Manual BPM** (type, Tap Tempo, `/2`, `x2`) and **Sync DAW**.
  - Set **Beat 1 (`1.1.1`) Anchor** anywhere on the waveform, pick grid (`1/4`–`1/32`, triplets), and dial **Quantize Strength** and **Swing**.
- **Reference Track Overlay & Sidechain Capture**
  - Load any reference track from your project (or drag-and-drop onto the top lane, or capture live via the **VST3 Sidechain bus**) and view it in **Split Lane** or **Ghost Overlay** mode right behind your target waveform, with independent **Mute** and **Volume**.
- **Built-in Sample-Accurate Click**
  - Independent accented metronome click locked directly to the plugin's active BPM and Beat-1 anchor.
- **FL Studio-Friendly Export**
  - **DRAG -> DAW** handle drops the rendered 24-bit WAV straight onto the Playlist, plus **Export WAV** and live plugin playback.

## Building (Linux / Windows / macOS)

```bash
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

Build outputs:
- VST3 plugin: `build/FlexWarp_artefacts/Release/VST3/FlexWarp.vst3`
- Standalone app: `build/FlexWarp_artefacts/Release/Standalone/FlexWarp`
- DSP verification suite: `build/FlexWarpTests`
