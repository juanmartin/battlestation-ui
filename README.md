# Battlestation

Firmware and engineering notes for the **Waveshare ESP32-P4-WIFI6-Touch-LCD-7B**
(ESP32-P4 rev1.3 + ESP32-C6, 7-inch 1024×600 MIPI-DSI, GT911 touch,
ES7210 microphones, ES8311 speaker path).

`main` carries the M5 launcher shell: a static app table, a home grid, the
bring-up dashboard, an organism placeholder and a brightness settings screen.
The `m6-audio-service` branch adds the shared audio service: capture and
playback ownership, a 20 ms analysis task with FFT/bands/Leq, and a lane mixer.
Next are the full dashboard (clock, weather, status, four Home Assistant
lights), the organism and the tuner/tone lab.

## Status

**Milestone:** M10 merged/tagged. Organism refinement: 11 scenes plus a saved
tuning panel flashed; panel/audio-scene performance check pending.

- ESP32-P4 **rev1.3**, 32 MB flash, 32 MB PSRAM, 360 MHz.
- EK79007 display + GT911 touch initialized at 180°.
- ES7210 MIC1/MIC2 stereo capture at 16 kHz, per-channel RMS/dBFS.
- Wi-Fi 6 through the C6: ESP-Hosted 1.4.7, SDIO 4-bit @ 40 MHz.
- Display pipeline pinned to `DOUBLE_DIRECT + 180°` with a local
  `esp_lvgl_adapter` 0.7.5 override.
- 386 s display/audio/touch soak and 341 s Wi-Fi + ping + touch + audio soak
  passed with zero UI stalls.
- M5 launcher shell merged: four static apps, home grid, persistent HOME button
  and a live brightness slider. 100-switch self-test and 611 s soak passed;
  touch and brightness verified on hardware (2026-11-07).
- Roadmap: dashboard cards (clock, weather, status, four HA lights with detail
  views) and a tuner/tone lab (guitar tuner, waveform generator, graphs,
  metronome).
- M6 audio service: duplex capture/playback ownership, 20 ms analysis with FFT,
  16 half-octave bands and Leq, three playback lanes and a pure-C mixer.
  Analysis 1.44 ms steady / 1.90 ms max; 615 s duplex soak with zero
  errors/stalls and `under=0`; host tests 3/3.
- M7a dashboard shell: clock/SNTP, weather placeholder, Wi-Fi/audio status and
  four light cards with detail views; HA stub shows offline honestly. Dashboard
  mount/unmount passed 25 cycles in the 100-switch self-test.
- M7b HA client: WebSocket auth/subscribe, REST initial sync/commands, four
  lights and weather; validated against a local mock HA, including WS pushes
  and an initial reconnect. Real HA verified 2026-11-27: four group panels,
  brightness 0–255, color temp/RGB/effects, per-panel scripts; 30-minute soak
  pending.
- M8.1 organism: touch input via a 16 ms pointer-indev poll, glow/ripple/swirl
  feedback, soft burst, and loudness-driven particle density (1,024 quiet →
  4,096 loud). Full-density hardware 30.2 fps, zero errors/watchdog.
  Merged and tagged `m8.1`.
- M9 tuner + tone lab: pure-C YIN tuner, phase-continuous tone generator and
  Q32.32 metronome; Tuner app with three tabs, cents needle, waveform, volume,
  one-shot sweep and visual beat. 440 Hz tone loopback read 440.1 Hz /
  +0.2 cents; tone and metronome audible; zero TX underruns. Host tests 7/7.
  Merged and tagged `m9`; 30-minute soak pending.
- M10 settings/provisioning: CRC/versioned NVS settings blob, persistent
  brightness/mic/volume/A4/Wi-Fi/HA/timezone/entity IDs, live audio/timezone
  controls, Wi-Fi scan/connect, a four-tab Settings app with on-screen keyboard,
  12 timezone presets + live local clock, and P4 die temperature in Settings and
  Diagnostics. Host tests 8/8; persistence verified across reset; normal
  launcher + Wi-Fi smoke passed. Scan/timezone manual check pending.
  Merged and tagged `m10`.
- Organism refinement: eleven scenes—DRIFT and five fluid variations, plus
  Oscillogram, Spectrogram, 3D Spectrogram, Vectorscope and Cymatics using real
  PCM/FFT data. Hideable panel tunes Gain/Speed/Trail and saves the scene in NVS
  v3 (v1/v2 migration). Host tests 8/8, sanitizer clean, zero warnings.
- Screen power: random controls-free Organism screensaver after 10 idle minutes
  and backlight-off after 20, configurable in Settings. Wake restores brightness
  and returns to the previous app. Timing and final 10/20 boot passed; physical
  wake-touch check pending.

Full evidence and open items: [`docs/status.md`](docs/status.md).
When working inside the parent `BATTLESTATION/` workspace alongside the Home
Assistant stack, device inventory and NVS/HA provisioning tools, start with
[`../AGENTS.md`](../AGENTS.md) and [`../docs/INDEX.md`](../docs/INDEX.md).

## Layout

| Path | Purpose |
| --- | --- |
| `main/` | Launcher, app manager and bring-up apps: display, touch, audio, Wi-Fi, diagnostics |
| `components/esp_lvgl_adapter/` | Local 0.7.5 override — the only vendored dependency |
| `docs/` | Handbook: status, hardware, bring-up, stability, architecture, roadmap, ADRs |
| `probes/dsi/` | Standalone raw `esp_lcd` DSI stress test |
| `tests/host/` | Host-side FFT, features and mixer tests (no hardware) |
| `Makefile` / `tools/ci.sh` | Local CI: whitespace, host tests and rev1.3 firmware build |
| `patches/` | Patches kept for provenance/reuse, not applied by default |
| `tools/fetch_upstream.sh` | Fetches pinned upstream sources into a gitignored cache |
| `sdkconfig.rev1_3.defaults` | Build overlay for the rev1.3 silicon on this unit |

## Quick start

```bash
unset VIRTUAL_ENV PYTHONHOME PYTHONPATH
export PATH="/opt/homebrew/bin:/usr/bin:/bin:/usr/sbin:/sbin"
source "$HOME/esp/esp-idf-v5.5.5/export.sh"

idf.py set-target esp32p4
idf.py menuconfig          # Wi-Fi SSID/password, mic gain, rotation

# This unit is rev1.3:
idf.py -D SDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.rev1_3.defaults" \
       -D SDKCONFIG="$PWD/sdkconfig.rev1_3" build

idf.py -p /dev/cu.usbmodemXXXX flash monitor
```

Use the USB-C port labeled **“USB TO UART”** (CH343P). The Type-A port is a USB
host and cannot flash the board. See [`docs/bringup.md`](docs/bringup.md) for
the full sequence, revision handling and troubleshooting.

## Local CI

```bash
make ci          # whitespace + host tests + rev1.3 firmware build
make ci-quick    # whitespace + host tests only
make asan        # host tests with ASan/UBSan
make device PORT=/dev/cu.usbmodemXXXX       # flash + 60 s device smoke
make device-soak PORT=/dev/cu.usbmodemXXXX  # flash + 615 s soak
tools/install_git_hooks.sh   # optional pre-commit/pre-push hooks
```

No hosted runner is required; see [`docs/ci.md`](docs/ci.md) for the full gate
and hosted alternatives.

## Documentation

| Document | Contents |
| --- | --- |
| [`docs/status.md`](docs/status.md) | Current verified state, known warnings, next actions |
| [`docs/progress.md`](docs/progress.md) | Dated engineering log |
| [`docs/hardware.md`](docs/hardware.md) | Verified board architecture, pin map, USB, revision traps |
| [`docs/bringup.md`](docs/bringup.md) | macOS/ESP-IDF setup, build, flash, acceptance checks |
| [`docs/ci.md`](docs/ci.md) | Local CI, optional git hooks, hosted alternatives |
| [`docs/stability.md`](docs/stability.md) | Display-freeze root cause, isolation matrix, chosen pipeline |
| [`docs/architecture.md`](docs/architecture.md) | Target application architecture and portability boundary |
| [`docs/roadmap.md`](docs/roadmap.md) | M0–M11 with status and acceptance criteria |
| [`docs/backlog.md`](docs/backlog.md) | Unscheduled post-M11 product ideas and open questions |
| [`docs/decisions/`](docs/decisions/) | Architecture decision records (ADRs) |
| [`docs/external/upstream.md`](docs/external/upstream.md) | Dependency provenance and update policy |
| [`docs/research/`](docs/research/) | Frozen 2026-11-06 research handoff (source material) |

## Dependency policy

The repository does **not** vendor upstream projects. Dependencies are resolved
through the ESP-IDF Component Manager and pinned in `dependencies.lock`;
`tools/fetch_upstream.sh` can materialize reference sources into a gitignored
cache for inspection.

The single exception is `components/esp_lvgl_adapter/`, kept locally because
the Waveshare BSP pins an older adapter line with a display deadlock. The
reason, scope and removal condition are recorded in
[ADR-0003](docs/decisions/0003-local-adapter-override.md) and
[`docs/external/upstream.md`](docs/external/upstream.md).

Hardware-specific knowledge is deliberately kept at the BSP/service boundary so
the application, audio analysis and organism engine can be ported to another
board later. See [ADR-0007](docs/decisions/0007-portability-boundary.md).
