# Organism visuals refinement

Target: rev1.3, 1024×600, 180° direct framebuffer path.

## Scenes and interaction

The compact top bar has **PANEL**, **PREV**, **NEXT**, the current scene name and
HOME. PANEL opens an overlay with all scenes and live controls; HIDE closes it.
Controls and the simulator do not receive touches from panel gestures.

| Scene | Rendering | Touch | Sound/data |
| --- | --- | --- | --- |
| DRIFT | Rotating flow-field particles | Attract, swirl, ripple/burst | Bass speed, treble hue, loudness density |
| INK | Advected dye in a moving flow field | Stir and inject dye | Level/bass injection, mid-range spread |
| RIPPLE | Damped water-wave simulation | Continuous drops | Ambient; sound-independent |
| AURORA | Layered domain-warped curtains | Bend curtains | Ambient; sound-independent |
| BLOOM | Additive liquid-light metaballs | Attract and glow | Bass expands, loudness energizes |
| SPECTRA | Stylized scrolling 16-band waterfall | Local light pulse | 16 normalized bands |
| OSCILLOGRAM | Stereo time-domain traces with grid | Cursor and vertical zoom | Real L/R PCM |
| SPECTROGRAM | 128-bin FFT color history | Frequency cursor/pulse | Live grouped FFT bins |
| 3D SPECTROGRAM | Receding perspective spectrum mesh | Camera yaw/tilt | Live grouped FFT history |
| VECTORSCOPE | Phosphor-persistent stereo Lissajous | Rotate/expand the image | Real L/R PCM, correlation color |
| CYMATICS | Dominant-frequency Chladni sand modes | Local excitation ring | Interpolated dominant FFT peak |

## Mini control panel

- **GAIN** 25–400% scales bands, spectrum and PCM. The engine clamps it again.
- **SPEED** 10–200% changes history and animation cadence.
- **TRAIL** 0–95% controls scope/Lissajous persistence, spectral history age and
  fluid afterglow where meaningful.
- **SAVE** writes the selected scene and all three values through the existing
  versioned NVS settings blob (`battlestation/cfg`). Slider movement is live but
  does not wear NVS; only SAVE commits.
- The settings blob moved to **version 2** with four appended fields. Version 1
  blobs are CRC-checked and migrated in memory, preserving brightness, audio,
  Wi-Fi, HA, timezone and entities while assigning Organism defaults.

## Implementation

- `organism_fx.c/.h`: original new fluid scenes INK/RIPPLE/AURORA/BLOOM/SPECTRA.
- `organism_audio_fx.c/.h`: OSCILLOGRAM/SPECTROGRAM/3D SPECTROGRAM/VECTORSCOPE/
  CYMATICS. Only the active scene advances or draws.
- Audio comes from the shared 20 ms FFT snapshot plus a dedicated 120 ms stereo
  capture reader. The Organism never steals the analyzer/tuner reader.
- The five audio scenes use real waveform/spectrum data; no synthetic stand-in
  is shown while sound is present. CYMATICS uses a parabolic interpolated FFT
  peak for its modal pattern.
- Fluid fields run on an 8-pixel simulation grid with bilinear/shaded output.
  Spectrogram histories are 128 bins. Scope and vector traces use direct line
  primitives. Palettes/sine tables are precomputed; there is no per-frame heap
  allocation.
- All logical-to-physical drawing goes through rotation-safe primitives. Scene
  changes reset their state and suppress prior trail history.
- Additional fixed state: ~24 KB spectrogram histories plus palettes/LUTs;
  the existing engine allocations remain PSRAM-backed.

## Validation

- Host suite: **8/8**. Organism: **4,492 checks** covering 11 deterministic
  scenes, changing/non-black frames, touch response, expected sound response,
  real waveform/spectrum input, rotation, scene switching, direct `step_into()`,
  guard bytes, parameter clamping and gain response.
- Settings: **66 checks**, including v1→v2 migration and CRC/corruption cases.
- Address/UB sanitizer: **clean**.
- Firmware: **1,806,064 B**, 78% free, zero compiler warnings.
- Full-resolution previews of all 11 scenes were generated and inspected.
- Final hardware boot: PCM capture opened without fallback, DRIFT **30.2 fps**,
  zero frame errors, zero UI stalls, Wi-Fi/audio alive, no errors/panic.
  Selecting AURORA stayed alive with no errors.

## Pending

- Board-side panel ergonomics and look/feel of all five audio scenes.
- Per-scene frame-rate capture. SPECTROGRAM, 3D SPECTROGRAM and CYMATICS are the
  heaviest scenes and may need a block-size reduction if below 30 fps.
- Targeted audio-visual soak with real music/voice and SAVE/reset persistence.
