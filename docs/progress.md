# Progress log

Dated engineering log. One entry per milestone or significant finding; link to
the detailed document instead of duplicating it.

## 2026-11-06 — Research and stack selection

- Selected **ESP-IDF v5.5.5 + Waveshare BSP 3.0.1 + LVGL 9.5.0** as the base.
- Rejected Arduino, PlatformIO, ESP-Brookesia-as-framework, LVGL 8.x/9.2 and the
  legacy `esp_lvgl_port`.
- Recorded the verified pin map, display timing, audio routing and C6 SDIO
  wiring from the schematic/BSP.
- Decision: keep hardware knowledge behind a BSP/service boundary.
- Evidence: [`research/handoff-2026-11-06.md`](research/handoff-2026-11-06.md).

## 2026-11-06 — Environment and official examples

- Installed ESP-IDF v5.5.5 on macOS Apple Silicon.
- Built official examples `00`, `03`, `05`, `06`, `08`, `09` for `esp32p4`.
- Established that first-time builds must be serialized: parallel builds corrupt
  the shared Component Manager cache.
- Evidence: `docs/research/handoff-2026-11-06.md` §D.

## 2026-11-06 — Board identity

- Unit is **ESP32-P4 rev1.3**, not the repo default rev3.x.
- 32 MB GD QIO flash, 32 MB PSRAM at 200 MHz, 360 MHz CPU.
- CH343P enumerated with Apple's built-in CDC driver; 460800 baud flashing
  succeeded without the WCH driver.
- Decision: keep both revision profiles; this unit builds with the rev1.3
  overlay ([ADR-0005](decisions/0005-revision-profiles.md)).

## 2026-11-06 — Display and touch

- EK79007 MIPI-DSI initialized at 1024×600; GT911 found at `0x5D`.
- Verified RGB→white sequence and touch squares.
- Correct mapping at 180° is **no mirror flags**; the BSP/example combination of
  180° + mirrors maps the visual top-left to the opposite corner.
- Five-point capability exists but the bring-up keeps single-pointer semantics.

## 2026-11-06 — Audio capture

- ES7210 MIC1/MIC2 captured at 16 kHz, stereo, 16-bit, 24 dB PGA.
- Per-channel RMS/dBFS/peak implemented; confirmed both channels respond.
- Confirmed MIC3/MIC4 are the speaker/AEC reference network, not extra mics.
- Recorded that dBFS is relative digital level, not calibrated dB SPL.

## 2026-11-06 — Hosted Wi-Fi

- ESP-Hosted 1.4.7 / `esp_wifi_remote` 1.2.5 completed the handshake with the
  factory C6 image.
- SDIO 4-bit at 40 MHz, GPIO map confirmed.
- No C6 reflash required; decision recorded in
  [ADR-0006](decisions/0006-no-c6-reflash.md).

## 2026-11-06 — Display freeze root cause and fix

- Symptom: LVGL worker stops after ~20–26 s while audio, heap, PSRAM and
  temperature stay healthy; no panic or watchdog reset.
- Isolated to the adapter's rotated partial-refresh path with an unbounded
  framebuffer wait.
- Raw DSI stress proved the panel/DSI/PSRAM/power path healthy: 70 s at 66 fps,
  zero completion timeouts.
- Adopted `DOUBLE_DIRECT + 180°` with adapter 0.7.5.
- Soaks: 386 s display/audio/touch; 341 s with Wi-Fi + 5 Hz ping + touch + audio.
- Decision: [ADR-0002](decisions/0002-display-pipeline.md),
  [ADR-0003](decisions/0003-local-adapter-override.md).

## 2026-11-06 — Repository organization

- Tagged the bring-up firmware `bringup-m1`.
- Moved the research handoff into `docs/research/`, created the living handbook
  (`status`, `hardware`, `bringup`, `stability`, `architecture`, `roadmap`),
  ADRs and this progress log.
- Imported the DSI stress test as `probes/dsi/`.
- Recorded upstream provenance and added `tools/fetch_upstream.sh`; external
  sources stay out of the repository.
- Decision: [ADR-0004](decisions/0004-external-dependencies.md),
  [ADR-0007](decisions/0007-portability-boundary.md).

## 2026-11-06 — M5 launcher shell merged

- Added `app_manager` with a static app table: launcher, dashboard, organism
  placeholder, settings.
- Added a home grid, persistent HOME button, and a live brightness slider.
- Reused the bring-up probe as the dashboard app; audio/Wi-Fi still run as
  probes until M6.
- App switches are deferred out of LVGL event callbacks
  ([ADR-0011](decisions/0011-deferred-app-switching.md)).
- Manager owns heartbeat/FPS so diagnostics remain valid when the dashboard is
  unmounted.
- Build verified for rev1.3: ~1.09 MB, 87% free (1.23 MB with Wi-Fi).
- On-hardware self-test: **100 switches**, child count 6 → 6, PSRAM delta 0,
  internal heap delta 484 B, no errors. Boot to launcher ~1.5 s.
- 10-minute launcher soak: **611 s**, heartbeat 99 → 12047, zero stalls, no
  reset, PSRAM delta 0, internal heap stable at ~294 KB, 38.3 °C.
- Touch navigation verified live through organism → settings → dashboard →
  HOME. Brightness slider still needs a visual check.
- PR #1 merged to `main`.

## 2026-11-06 — Roadmap expanded: dashboard cards and tone lab

- Dashboard: clock, weather, Wi-Fi/audio status, and four Home Assistant light
  cards, each expandable to a fullscreen detail view
  ([ADR-0012](decisions/0012-dashboard-cards.md)).
- New tuner/tone-lab app: guitar/chromatic tuner, waveform generator, multiple
  graphs and metronome ([ADR-0013](decisions/0013-audio-output-tuner.md)).
- M6 scope expanded to own the duplex I2S bus and define the playback API now,
  so the tone lab does not force a second audio refactor.
- Roadmap renumbered: M9 tuner/tone lab, M10 settings, M11 stabilization.

## 2026-11-06 — M6 audio service (branch `m6-audio-service`)

- Split capture out of `audio_probe` into `audio_service` in two steps: a
  behavior-preserving refactor, then a 200 ms SPSC ring with an `audio_rx` task.
- Added `audio_analysis`: 20 ms task, legacy levels, 1 s Leq, 1024-point FFT,
  16 half-octave bands, seqlock feature snapshot.
- Added pure-C `audio_ring`, `audio_features`, `audio_fft`, `audio_mixer` and
  `audio_seqlock`; host tests cover FFT, bands, levels, Leq and mixer.
- Added duplex playback ownership: ES8311 opens with the same 16 kHz/2/16
  format, starts muted, three playback lanes and a TX mixer.
- Added an opt-in 1 kHz test tone; it plays and returns to mute with `under=0`.
- Analysis timing: 1.44 ms steady / 1.90 ms max (gate < 5 ms); early 3.1 ms
  steady and 19.6 ms cold spike were removed by linear FFT power, precomputed
  band ranges and spread spectrum dB conversion.
- 10-minute duplex soak: **615 s**, 122 samples, heartbeat 99 → 12076,
  `under=0`, PSRAM delta 0, internal heap stable at ~246 KB, 36.3 °C, `dsp`
  max 1.90 ms. Zero errors/stalls/resets.

## 2026-11-07 — Brightness verified; local CI replaces GitHub Actions

- Brightness slider verified on hardware; M5 acceptance is now complete.
- GitHub Actions is blocked by an account billing issue. Removed the workflow
  and added local CI: `make ci` runs whitespace checks, host DSP tests and the
  rev1.3 firmware build. `make ci-quick`, `make host`, `make firmware` and
  `make asan` are available.
- Optional versioned git hooks: `pre-commit` runs `--quick`, `pre-push` runs the
  full gate; install with `tools/install_git_hooks.sh`.
- Hosted alternatives and the rationale are documented in
  [`ci.md`](ci.md).

## 2026-11-09 — M7 dashboard + HA

- Replaced the probe-as-dashboard with a card grid: clock, weather, status and
  four light cards; fullscreen detail views with BACK.
- Added `time_service` (SNTP) and a real HA client: WebSocket state push + REST
  initial sync/commands, command queue, 30 s resync and auto-reconnect.
- Slider commands are coalesced to one send on release; light cards show
  pending/syncing/offline states honestly.
- Moved the old probe to the Diagnostics app, reachable from the status card.
- Added Kconfig for timezone, HA URL/token, four light entities, weather entity
  and an optional HA command self-test.
- 100-switch self-test: dashboard mounted 25 times, child 6 → 6, PSRAM delta 0,
  no errors/stalls. 30 s device smoke passed with Wi-Fi.
- Mock HA: WS auth/subscribe, four light states, weather, REST on/off commands
  and WS light/weather pushes; an initial WS error/disconnect reconnected.
- Pending: visual layout/detail check, real HA instance and the 30-minute soak.

## 2026-11-09 — M8 organism

- Implemented the pure-C organism engine: 96×96 vector field, 3072 particles,
  trails, palette, audio/touch inputs; host test 2150 checks + ASan.
- First LVGL image integration reached only ~6 fps; switched to the adapter's
  direct dummy-draw framebuffer path (ADR-0016).
- Engine pre-rotates for the panel, renders directly into the adapter free
  buffer, draws a HOME hint and flushes; no extra full-frame copy.
- Hardware: **30.2 fps**, step 20.7 ms, flush 11.4 ms, zero errors/underruns,
  no watchdog.
- 100-switch self-test: organism mounted/unmounted 25 times, child 6 → 6,
  PSRAM delta 0.
- 10-minute organism soak: **615.6 s**, 29.9–30.2 fps, step avg 19.6 ms,
  flush avg 12.6 ms, zero errors/underruns, no watchdog, PSRAM delta 0.
- Visual check and full 30-minute soak pending.

## 2026-11-09 — M8.1 organism touch + loudness density

- Fixed organism touch: dummy-draw mode has no rendered object tree, so the
  overlay events were unreliable. A 16 ms LVGL timer now polls the pointer
  indev (`lv_indev_get_state`/`lv_indev_get_point`) and publishes state to the
  engine task.
- Added a soft fingertip glow, expanding ripple and gentle swirl; reduced the
  burst impulse after the first feel check.
- Brightness is fixed. Loudness now controls the active particle pool
  (~1,024 quiet → 4,096 loud) and loud frames use 3×3 cores, so sound visibly
  fills the scene.
- Full-density hardware: **30.2 fps**, step ~22.6 ms, flush ~9.5 ms, zero
  errors/watchdog. Startup/remount windows briefly show ~25.5 fps while LVGL
  rebinds the panel.
- Merged PR #5 and tagged **`m8.1`**; normal launcher + Wi-Fi build restored.
- Host tests 4/4; zero compiler warnings; firmware 1,430,976 B (83% free).
- Full 30-minute soak at 4,096 particles still pending.

## 2026-11-10 — M9 tuner + tone lab

- Added pure-C YIN tuner, phase-continuous tone generator and Q32.32 metronome;
  host tests 7/7 (tuner ±0.01 cents synthetic, tone 0.1%, metronome
  sub-sample). ASan/UBSan clean.
- Added `tuner_service`: capture reader + tuner task, tone/metronome generator
  task and two playback lanes. Tone/metronome lanes are only active when
  enabled so an idle silent lane cannot duck the other.
- Added the Tuner app: pitch/cents/needle/waveform, tone controls, metronome
  controls/visual beat, header output-volume slider.
- Fixed two hardware issues found in the feel pass: metronome was silent because
  the service zeroed the engine gain fields; sweep now ends in silence instead
  of parking at the final frequency.
- Added a -50 dBFS RMS gate so room rumble does not invent low notes.
- Hardware: 440 Hz tone read back acoustically as 440.1 Hz / +0.2 cents; tone
  and metronome audible; volume works; zero TX underruns; no watchdog/reset.
- Lifecycle: 5 apps × 25 cycles = 125 switches, tuner mounted/unmounted 25
  times; child delta 0, PSRAM delta 0, no errors.
- Merged PR #6 and tagged **`m9`**; normal launcher + Wi-Fi build flashed and
  device smoke passed.
- Pending: 30-minute soak, real low-E guitar check.

## 2026-11-12 — M10 settings and provisioning

- Added a CRC/versioned NVS settings blob (`battlestation/cfg`) with Kconfig
  fallback and pure-C codec/validation; host tests added.
- Added the Settings app with DISPLAY/AUDIO, NETWORK, HOME ASSISTANT and SYSTEM
  tabs, a reusable full-width keyboard editor, 12 readable timezone presets,
  live local clock, P4 die temperature and reset defaults.
- Runtime integration: brightness, mic gain, output volume and timezone apply
  live; Wi-Fi credentials/scan; HA config loaded at boot with save+restart;
  Tuner reads the saved A4 reference.
- Fixed the first hardware pass issues: keyboard no longer overflowed the
  editor, timezone options are readable with a live clock, paragraphs wrap
  naturally, and the timezone note no longer clips.
- Persistence verified across reset (`defaults` → `nvs`, brightness/mic values
  survived). Normal launcher + Wi-Fi smoke passed; host tests 8/8; zero
  warnings.
- Merged PR #7 and tagged **`m10`**; normal launcher + Wi-Fi build flashed.
- Pending: manual SCAN/CONNECT and timezone tap on the final build, real HA
  config/invalid token, 30-minute settings soak.

## 2026-11-13 — Organism visuals refinement

- Added five scenes alongside the original DRIFT: INK (advected dye), RIPPLE
  (water waves), AURORA (warped curtains), BLOOM (liquid metaballs) and SPECTRA
  (live 16-band waterfall). RIPPLE/AURORA are ambient; the others react to sound.
- Added six rasterized top tabs with touch suppression on controls, mode-local
  reset/destroy-safe state, live audio bands and low-resolution fluid shading.
- Host tests 8/8; Organism now covers 3,574 checks, all-scene touch/audio
  behavior, rotation, direct buffers and guard bytes. ASan/UBSan clean.
- Firmware 1,794,832 B, 79% free, zero warnings. Initially flashed visual image
  passed DRIFT hardware smoke at 30.2 fps with Wi-Fi/audio and no errors/stalls.
- Added OSCILLOGRAM, SPECTROGRAM, 3D SPECTROGRAM, VECTORSCOPE and CYMATICS from a
  dedicated stereo PCM reader and 128-point grouped FFT history. Added a
  hideable PANEL with live GAIN/SPEED/TRAIL and SAVE; settings blob v2 appends
  Organism fields and migrates v1 settings without resetting existing values.
- Organism now covers 4,492 host checks (settings 66); all eight suites and
  sanitizer pass. Firmware 1,806,064 B, 78% free, zero warnings. Final image
  booted on hardware with PCM capture active and DRIFT at 30.2 fps; panel and
  audio-scene performance/feel checks remain. Detail:
  [`organism-visuals-validation.md`](organism-visuals-validation.md).

## 2026-11-26 — Screen saver and display power

- Added app-manager idle state: a random controls-free Organism screensaver after
  10 minutes, backlight 0% after 20, and wake-on-touch that restores brightness
  and returns to the previous app on release. The wake gesture is consumed.
- Settings blob v3 appends both delays, configurable in Settings → DISPLAY /
  AUDIO and migratable from v2/v1 without losing existing values.
- Shortened 1/2-minute hardware test: screensaver at 61.4 s, display off at
  121.4 s, zero errors/stalls. Final 10/20 image boots with the expected values;
  physical wake-touch test remains. Detail:
  [`screen-power-validation.md`](screen-power-validation.md).

## 2026-11-27 — Four-panel Home Assistant dashboard

- Connected the board to the real HA 2026.11.2 at `192.168.1.254:8123`; board
  got `192.168.1.62`. HA URL, token, weather entity and four light entities were
  provisioned into NVS without re-entering Wi-Fi or other settings.
- Created two HA light group helpers (`light.quincho`, `light.living`) through
  the HA config-flow API and deployed four `script.<base>_fx` panel scripts
  through the script config API. No per-bulb dashboard cards.
- Dashboard: brightness 0–255, color-temperature slider, RGB presets, effect
  buttons, capability hiding, friendly names, and per-panel SCENE/ANIMATE
  buttons. Group and script state arrive over WebSocket.
- Verified HA-side: all four groups control their members, color temp and RGB;
  Quincho scene/animate scripts start and stop. Board received all four group
  states and script state changes over WebSocket; weather `clear-night 26.4 °C`.
- Firmware 1,816,368 B (78% free), zero warnings; host tests 8/8.
- Open: on-screen touch/control pass, 30-minute soak, 401/timeout fault
  injection. Token stays in NVS; no token in firmware or git.

## 2026-11-27 — UI v2 visual pass (build-only, not flashed)

- Implemented `docs/UI_V2_SPEC.md` in the firmware; no service/HA/tuner API
  changes and no new heap allocations at runtime.
- `ui_theme`: shared palette, pill/accent-bar/icon-badge helpers, Kelvin->RGB,
  and procedural weather, Wi-Fi-bar and per-panel fixture-icon widgets built
  from preallocated LVGL child shapes.
- Dashboard: HA status pill header with ALL ON/ALL OFF, clock seconds + NTP
  badge + progress bar, weather card/detail with animated condition icons,
  status card/detail with Wi-Fi bars and color-zoned audio meters, and four
  light cards with dynamic RGB/Kelvin accent bars, fixture orbs, state/FX
  pills, percentage brightness and full detail (presets, Kelvin ramp, RGB
  swatches, highlighted SCENE/ANIMATE).
- Launcher: status strip, accent bars, icon badges, capability pills and a
  footer DIAGNOSTICS button. Tuner: colored note + direction pill, 11-tick
  cents gauge with lock zone, oscilloscope graticule, frequency preset chips,
  waveform preview and glowing beat circles. Organism: beveled HUD badges,
  purple audio-scene borders, wider slider thumb. Settings/Diagnostics: card
  accent bars, Wi-Fi scan symbols with color-coded RSSI, die-temp colors and a
  touch crosshair ring.
- `make ci-quick` 8/8; firmware builds with zero warnings at 1,835,120 B
  (78% free). On-screen pass, animation feel and board soak still pending; the
  board was not flashed in this pass.

## 2026-11-27 — UI v2.1 fidelity, color palette and weather forecasts

- `docs/UI_V2_1_SPEC.md` implemented: gradient cards with drop shadows and halo
  glows, color-matched light cards (ambient glow, border, power button, slider),
  `EVENT_BUBBLE` sub-panels, `UNSET` pill fix, HOME pill and `UI_COLOR_BG` root.
- Free-choice color: 8 one-tap swatches per light card; detail view gains a
  16-color palette, continuous 0..359° hue (6-segment rainbow bar) and 0..100 %
  saturation sliders, live preview + `#RRGGBB` and the 6 named presets.
- Weather: humidity/wind/pressure plus 6 hourly and 7 daily forecast slots from
  `weather.get_forecasts`; compact card shows humidity/wind and the new
  fullscreen view has `TODAY'S FORECAST` and `7-DAY OUTLOOK` rows with
  procedural mini icons.
- Found and worked around an LVGL 9.5 trap: `clip_corner` on the dashboard's
  cards grows the draw task list forever (first frame never completes; watchdog
  storm). Corner clipping is replaced by inset accent bars / ambient glow.
- Also shared one static style across weather shapes and made forecast labels
  update only on change; both cut internal-heap churn in the detail view.
- Verified on hardware: `make ci-quick` 8/8, firmware 1,845,344 B (78 % free),
  zero build warnings, flashed to `/dev/cu.usbmodem2101`; 3-minute automated
  detail open/close soak with zero watchdogs/asserts and no heap drift.
  Physical touch pass of the new palette/forecast screens is still pending.

## 2026-11-28 — UI v2.2 realtime color, smart FX and quick timer

- `docs/UI_V2_2_SPEC.md` implemented in `ha_client.c` and `dashboard.c`.
- Realtime slider drag: 130 ms throttled live commands plus a final release
  send for brightness, color temperature and hue/sat; `HA_CMD_QUEUE_DEPTH`
  raised to 24 and the HA worker drains the queue, coalescing duplicate
  `(kind, light_cmd, index)` commands so a drag becomes one POST. The pull path
  no longer overwrites on/brightness/color/effect while a color slider is
  pressed or a command is pending.
- Layout: removed the six named color presets, enlarged the detail palette
  tiles (48×42) and hue/sat sliders, moved the card swatches to 2 rows × 4
  columns at 43×22, and replaced `BACK` with `LV_SYMBOL_LEFT` everywhere.
- Weather: hourly forecast steps by 3 h (18 h span) and the 7th daily slot is
  extrapolated from the last entry with an advanced weekday label.
- Smart FX: firmware mic-rhythm (16-band bass/mid/treble + beat transients),
  rainbow cycle and warm candle pulse drive color/brightness locally and send
  coalesced HA updates every 300/600 ms; the Tuya effects and HA scene script
  moved into a compact bulb-mode row.
- Quick timer: background task and persistent state in the CLOCK card (live
  pill, progress bar, alarm pulse) with a two-column Clock + Timer detail
  (`+1..+15`, `1..10 MIN`, `±30s`, `CLEAR`, `START/PAUSE/STOP ALARM`, `RESET`)
  and an 880/1320 Hz chime on the notification lane.
- Verified: `make ci-quick` 8/8, zero build warnings, firmware 1,854,208 B
  (78 % free). Booted with the dashboard as boot app (9 fps, HA 6 hourly /
  7 daily) and exercised a temporary 10 s timer that rang and auto-stopped the
  ES8311 lane without asserts; then rebuilt and reflashed the normal launcher
  image and re-checked the boot log.

## 2026-11-28 — UI v2.3 weather-crash fix, individual bulbs, color-cycle picker

- `docs/UI_V2_3_SPEC.md` §1–§6 implemented in `main.c`, `ui_theme.c`,
  `ha_client.[ch]`, `settings.c`, `tuner.c` and `dashboard.c`.
- Weather detail crash: LVGL task stack 8 KB → 24 KB and the procedural weather
  icon reduced from 21 to 7 children; the Weather view now builds ~190 instead
  of ~390 objects. Only the visible hero icon animates.
- `make_button()` builds a flat `lv_obj_create()` container (dashboard) and
  Settings/Tuner buttons/tabs disable the card gradient and shadow, so selected
  tabs are a flat accent fill with dark text.
- `HA CONNECTED` pill moved to `x=284, y=20`.
- Timer alarm: amplitude 24000, +6 dB lane gain, 880/1760 Hz bell with soft
  clipping, alarm-volume slider (20–100 %, default 90 %) in the Clock detail
  with live speaker volume and restore, plus `TEST BELL`.
- Individual bulbs: `HA_SUBLIGHT_COUNT 6`, sub-light sync over REST and
  WebSocket, sublight command path in `ha_cmd_t`, and a `BULBS (4)/(2)` view for
  Quincho/Living with per-bulb power, brightness, temperature, swatches and hue.
- Smart FX: `CANDLE` removed; COLOR CYCLE uses eight toggleable color chips and
  2.2 s `transition: 2` crossfades; MIC RHYTHM gained a 10–100 % sensitivity
  slider, −46 dBFS noise gate and 900 ms beat hold.
- Verified: `make ci-quick` 8/8, zero build warnings, firmware 1,860,304 B
  (78 % free), flashed with verified hashes. Temporary dashboard-boot image
  walked every detail screen at 9 fps without asserts, heap returned to
  baseline; launcher image rebuilt, reflashed and re-checked.

## Next

- Boot final 10/20 image and test physical wake brightness/return/consumption.
- Check Organism panel ergonomics, all 11 scenes, SAVE/reload persistence,
  real-audio tuning and per-scene frame rate, then targeted soak.
- On-screen touch pass of the four HA dashboard panels, 30-minute live-HA soak,
  and physical 401/timeout fault injection.
- M11 24-hour soak waived/deferred after the owner's successful >24-hour run;
  targeted refinement soaks instead. M8/M9 longer soaks remain deferred.
- Remaining post-plan ideas: [`backlog.md`](backlog.md).
