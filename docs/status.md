# Status

**As of:** 2026-12-08

**UI v3 (this branch, `ui-v3`, pushed 2026-12-08; not merged to `main`):**
- What it adds:
  - a lights-first home screen, room screens, the bulbs view and scenes;
  - a stability pass (coredump to flash, reset history, task watchdog panic,
    LVGL and cJSON heaps in PSRAM);
  - HA client fixes;
  - motion (weather loops, light animations, an Animations toggle);
  - faster sound visuals (organism scenes at 30 fps, SPECTRO at 60, tuner
    waveform at 30).
- Flashed on the panel at `54572ea`. It ran 25 hours with no reset or error
  line, including a short hands-on session.
- A full on-panel test pass and the cause of the v2.3 reboot are still open.
- Design, open items and handoff: section 16 of `docs/UI_V3_SPEC.md` in the
  workspace repo (`../../docs/UI_V3_SPEC.md` from this file).
- The sections below describe the state up to v2.3 (`main`).

**Milestone:** M10 merged/tagged; M7b real Home Assistant four-panel dashboard
verified; Organism 11-scene visual refinement and screen-power idle stages
implemented; UI v2.2 (realtime coalesced color drag, bigger swatches, 3-hour /
7-day forecast fix, ESP32-P4 mic-rhythm smart FX and the quick cooking timer)
implemented, built and flashed; UI v2.3 (weather-detail crash fix, compact
7-shape weather icons, individual bulb screens for the grouped panels, the
multi-color cycle picker with mic sensitivity and the louder adjustable timer
alarm) implemented, built and flashed. Organism now
has 11 scenes, including five audio-data visualizations and a persisted control
panel. Screen power adds a random screensaver and backlight-off stage, both
configurable in Settings. A build-only UI v2 visual pass (shared theme,
procedural weather/Wi-Fi/fixture icons, redesigned dashboard, launcher, tuner,
organism HUD, settings and diagnostics) is implemented and builds clean; it
still needs a flash and on-screen check. Board feel/per-scene performance,
wake-touch, and the four-panel on-screen touch pass + 30-minute HA soak remain.
M11's 24-hour soak is waived/deferred after the owner's real-world >24-hour run.

**Firmware tag:** `bringup-m1` (bring-up), `m6` (audio), `m7` (dashboard/HA),
`m8` (organism), `m8.1` (touch + density), `m9` (tuner/tone/metronome),
`m10` (settings/provisioning)

## Verified unit

| Property | Value | Evidence |
| --- | --- | --- |
| Board | Waveshare ESP32-P4-WIFI6-Touch-LCD-7B (SKU 32510) | Silkscreen, official docs |
| P4 silicon | **rev1.3** (`min v1.0`, `max v1.99`) | `esptool chip_id`, `00_board_check` |
| CPU | 360 MHz, dual-core HP RISC-V | Runtime log |
| Flash | 32 MB, GD, QIO | `esptool flash_id`, runtime |
| PSRAM | 32 MB, 200 MHz, X16 | Runtime log |
| Internal heap free | ~445 KB after boot | `00_board_check` |
| PSRAM free | ~33.4 MB | `00_board_check` |
| Wireless | ESP32-C6-MINI-1-N4 over SDIO | ESP-Hosted boot log |
| Serial | CH343P, Apple CDC driver, 460800 baud | Successful flash, verified hashes |

## Verified paths

| Path | State | Evidence |
| --- | --- | --- |
| EK79007 MIPI-DSI 1024×600 | Working, 180° product orientation | `08_lvgl_display_panel`, `battlestation-ui` |
| GT911 touch | Working at I2C `0x5D`, polling mode | Touch coordinates + visual dot |
| LVGL 9.5 + adapter | Working with `DOUBLE_DIRECT` at 180° | 386 s soak |
| ES7210 MIC1/MIC2 | Working, 16 kHz stereo 16-bit, 24 dB PGA | Live bars, dBFS/peak |
| ES8311 + NS4150B | Playback path initialized | `06_i2s_codec` echo test |
| C6 hosted Wi-Fi | Working, ESP-Hosted 1.4.7, SDIO 4-bit @ 40 MHz | Association + IP + ping |
| Concurrent operation | Working | 341 s combined soak |

## Stability summary

The earlier UI freeze was a **display-pipeline deadlock inside the adapter's
rotated partial-refresh path**, not a power, panel or PSRAM fault. Raw DSI ran
70 s at 66 fps with zero completion timeouts.

Current default:

```text
tear mode:  DOUBLE_DIRECT
rotation:   180°
adapter:    esp_lvgl_adapter 0.7.5 (local override)
PPA:        disabled
```

Measured results:

| Configuration | Result |
| --- | --- |
| Raw `esp_lcd` DSI, no LVGL | 70 s, 66 fps, 0 timeouts |
| LVGL, rotation 0°, `TRIPLE_PARTIAL` | 75 s stable |
| LVGL, 180°, `TRIPLE_PARTIAL` | deadlock ~21–26 s |
| LVGL, 180°, `TRIPLE_FULL` | 75 s stable (fallback) |
| LVGL, 180°, `DOUBLE_DIRECT` | **386 s stable**, ~20 fps idle / 60 fps touch |
| + Wi-Fi + 5 Hz ping + touch + audio | **341 s stable**, 1.6% ping loss, 30.9 ms avg |

Details: [`stability.md`](stability.md).

## Build output

| Profile | Binary | App slot | Free |
| --- | ---: | ---: | ---: |
| rev3.x | 1,066,112 B | 8 MB factory | ~87% |
| rev1.x overlay | 1,061,984 B | 8 MB factory | ~87% |

No filesystem, no OTA slots. Settings (when added) go to a small NVS namespace.

## Known warnings / open items

| Item | State | Action |
| --- | --- | --- |
| `ledc: GPIO 32 is not usable` warning | Known BSP double-init | Validate brightness linearity; guard second `bsp_display_brightness_init()` if needed |
| 10-minute launcher soak | **Passed** 2026-11-06 | 611 s, zero stalls, no reset |
| PPA acceleration | Disabled | Revisit only with the PPA patch and a benchmark |
| BLE through C6 | Not validated | Separate milestone; not required for M5–M8 |
| Wi-Fi latency | 30.9 ms avg, 1.6% loss | Acceptable for HA; tune later |
| dBFS calibration | Not calibrated | Displayed value is relative digital level, not dB SPL |
| HA integration | **Real HA verified** 2026-11-27 | On-screen touch pass, 30-min soak |
| Launcher / app manager | **Done**, merged | Touch and brightness verified 2026-11-07 |
| M6 audio service | **Done**, merged | — |
| M7a dashboard shell | **Real HA verified** 2026-11-27 | On-screen touch pass |
| M7b HA transport/weather | **Real HA verified** 2026-11-27 | 30-min soak, fault injection |
| M8 organism | **Merged** `m8.1` | Full 30-min soak at final density |
| M9 tuner + tone lab | **Merged** `m9` | 30-min soak, low-E guitar |
| M10 settings/provisioning | **Merged** `m10` | Manual scan/timezone, HA, soak |
| Organism visual refinement | Implemented and built | Final flash, board feel/performance, targeted soak |
| Screen saver / display off | Implemented; final 10/20 boot passed | Wake-touch check |
| UI v2 visual pass | Implemented and built (1,835,120 B) | Flash, on-screen pass, animation feel |
| M11 24-hour soak | **Waived/deferred** | Owner's successful real-world >24-hour run |

## M5 launcher shell

Merged to `main`; touch and brightness verified on hardware (2026-11-07).

- `app_manager` with a static table of four apps: **launcher**, **dashboard**,
  **organism** (placeholder), **settings**.
- Launcher home grid with tappable tiles and a persistent `HOME` button on every
  non-launcher screen.
- Dashboard is the bring-up probe, mounted/unmounted as an app. M7 expands it
  into a card dashboard (clock, weather, status, four HA lights).
- Settings has a live brightness slider; organism is an M8 placeholder.
- App switching is deferred to the manager timer so an LVGL event target is
  never deleted inside its own callback ([ADR-0011](decisions/0011-deferred-app-switching.md)).
- Manager owns the heartbeat/FPS counters so diagnostics stay valid across
  switches.
- Build: ~1.09 MB without Wi-Fi, ~1.23 MB with Wi-Fi; 85–87% of the 8 MB app
  slot free.
- Self-test: **100 switches passed** on hardware — LVGL child count 6 → 6
  (delta 0), PSRAM delta 0, internal heap delta 484 B, no errors. Boot to
  launcher ~1.5 s.
- 10-minute idle soak: **611 s**, heartbeat 99 → 12047 (zero stalls), no reset,
  PSRAM delta 0, internal heap settled at ~294 KB, temperature 38.3 °C.

Acceptance on hardware:

- [x] Boot reaches the launcher in < 3 s (measured ~1.5 s).
- [x] 100 app switches without crash or LVGL object growth (self-test).
- [x] 10-minute idle soak from the launcher.
- [x] Audio and Wi-Fi continue running across app switches.
- [x] Touch still responds after repeated switches (manual).
- [x] Brightness slider changes the panel immediately (manual, 2026-11-07).

## M6 audio service (merged)

Implemented, validated and merged to `main`.

- `audio_service` owns the duplex I2S bus, ES7210 capture, ES8311 playback,
  capture readers and three playback lanes with a pure-C mixer.
- `audio_analysis` runs at 20 ms: legacy RMS/dBFS/peak, 1 s Leq, 1024-point
  FFT, 16 half-octave bands, seqlock feature snapshot.
- Capture refactor is behavior-preserving; M5 UI is unchanged.
- Analysis time: **1.44 ms steady / 1.90 ms max** (gate < 5 ms).
- Test tone: 1 kHz −20 dBFS for 2 s, then muted; zero write errors and
  `under=0`.
- Normal build: speaker opens with the same 16 kHz/2/16 format, starts muted,
  `audio_tx` writes silence; capture/analysis unaffected.
- Host tests: 3/3 (`test_fft`, `test_features`, `test_mixer`).
- 10-minute duplex soak: **passed** — 615 s, heartbeat 99 → 12076,
  `under=0`, PSRAM delta 0, internal heap stable at ~246 KB, 36.3 °C,
  `dsp` max 1.90 ms (steady max 1.45 ms). Zero errors/stalls/resets.
- Open item for M9: playback `close`/`flush` must not race an in-flight
  `write`; app lifecycle will stop the writer first or add a per-lane lock.

Detail: [`m6-audio-validation.md`](m6-audio-validation.md).

## M7 dashboard + Home Assistant (branch `m7-dashboard`)

Real Home Assistant verified 2026-11-27; an on-screen touch pass and a
30-minute soak remain.

- Card grid: clock, weather, status and four light cards.
- Fullscreen detail view per card; BACK returns; dashboard stays mounted.
- Four light cards with on/off and brightness; slider sends one command on
  release, not per drag tick.
- HA WebSocket state push + REST initial sync/commands; 30 s resync and
  auto-reconnect; token never logged.
- Clock via SNTP, Kconfig timezone; “not synced” until a valid time.
- Old bring-up probe is now the Diagnostics app, opened from the status card.
- 100-switch self-test: dashboard mounted/unmounted 25 times, child 6 → 6,
  PSRAM delta 0, no errors/stalls.
- Mock HA: WS auth/subscribe, four light states, weather, REST on/off commands,
  WS light/weather pushes; initial WS error/disconnect reconnected.
- Real HA 2026.11.2 at `http://192.168.1.254:8123`; board at `192.168.1.62`.
  Four panels map to `light.quincho` (4 bondis), `light.living` (2 veladores),
  `light.bedroom_cuarto` and `light.living_room_dj`.
- Brightness is **0–255**. Detail views discover `supported_color_modes`,
  `supported_features` and `effect_list`, and expose color temperature, RGB
  presets, effect buttons and per-panel scene/animate scripts. Unsupported
  controls are hidden.
- Each panel derives `script.<light-base>_fx`, called with
  `fx_mode: scene|animate`; `script.turn_off` stops an animation. The source is
  `server/homeassistant/config/scripts.yaml` in the workspace.
- HA-side tests passed for all four panels: groups control every member, color
  temperature and RGB work, and Quincho scene/animate start and stop. The board
  received group and script state pushes for all four panels over WebSocket.
- Open: on-screen touch/control pass, 30-minute soak, and 401/timeout fault
  injection. The 401/offline paths are implemented but not physically injected.
- Device smoke: launcher/audio/Wi-Fi pass, zero errors.
- Detail: [`m7-dashboard-validation.md`](m7-dashboard-validation.md).

## M8.1 organism (merged)

Merged to `main` and tagged `m8.1`; the full 30-minute soak at the final
density remains.

- Pure-C engine: 96×96 field, up to 4,096 particles, trails, audio/touch inputs.
- Direct adapter framebuffer path (dummy draw): no LVGL image, no extra
  full-frame copy; engine pre-rotated for the panel.
- Touch is read by polling the LVGL pointer indev in a 16 ms timer; press
  starts a soft glow, expanding ripple and gentle particle swirl. HOME
  hint/hotspot unchanged.
- Loudness now controls the active particle pool (~1,024 quiet → 4,096 loud);
  loud frames draw 3×3 cores. Brightness is fixed.
- Hardware at full density: **30.2 fps**, step ~22.6 ms, flush ~9.5 ms, zero
  errors/underruns, no task watchdog. Startup/remount windows briefly show
  ~25.5 fps while LVGL rebinds the panel.
- 100-switch self-test from the initial M8 pass: organism mounted/unmounted 25
  times, child count 6 → 6, PSRAM delta 0.
- Host tests: 4/4; organism test covers determinism, invalid input and touch
  reaction.
- Detail: [`m8-organism-validation.md`](m8-organism-validation.md).

## M9 tuner + tone lab (merged)

Merged to `main` and tagged `m9`; the 30-minute soak and real low-E guitar check
remain.

- Pure-C engines: YIN tuner (2048/800 at 16 kHz), phase-continuous tone
  generator (sine/square/triangle/saw, linear/log sweep), Q32.32 metronome.
- Host tests 7/7: tuner ±0.01 cents on synthetic A4/E2; tone frequency within
  0.1%; metronome sub-sample. ASan/UBSan clean.
- Tuner app: TUNER/TONE/METRONOME tabs, cents needle, input waveform, tone
  waveform/frequency/amplitude/sweep, BPM/meter/accent/click, visual beat.
- Header output-volume slider controls ES8311; tone and metronome both follow.
- One-shot sweep goes silent when the ramp ends.
- Hardware: acoustic loopback of the 440 Hz tone read 440.1 Hz / +0.2 cents;
  humming/guitar tracks; tone and metronome audible; zero TX underruns; no
  watchdog/reset. A -50 dBFS RMS gate rejects room rumble.
- Lifecycle: 5 apps × 25 cycles = 125 switches with the tuner started/stopped
  25 times; child delta 0, PSRAM delta 0, no errors.
- Detail: [`m9-tuner-validation.md`](m9-tuner-validation.md).

## M10 settings/provisioning (merged)

Merged to `main` and tagged `m10`; manual scan/timezone/HA checks and the
30-minute soak remain.

- NVS-backed versioned settings blob with CRC; Kconfig defaults on first boot.
- Settings app: display/audio sliders, Wi-Fi scan/connect with masked password,
  HA URL/token/entities, 12 timezone presets + live local clock, P4 die
  temperature, reset defaults.
- Runtime mic gain, output volume and timezone apply live; Wi-Fi credentials
  apply immediately; HA changes apply on restart; Tuner reads A4 on start.
- Persistence verified across reset (`defaults` → `nvs`; brightness/mic values
  survived). Normal launcher + Wi-Fi smoke passed; host tests 8/8.
- Detail: [`m10-settings-validation.md`](m10-settings-validation.md).

## Organism visual refinement (in progress)

Eleven scenes: DRIFT plus INK/RIPPLE/AURORA/BLOOM/SPECTRA and the audio-data
OSCILLOGRAM/SPECTROGRAM/3D SPECTROGRAM/VECTORSCOPE/CYMATICS.

- Compact PANEL/PREV/NEXT bar plus a hideable panel with GAIN, SPEED, TRAIL and
  SAVE. Scene and parameters persist through the versioned NVS blob (v3, with
  v1/v2 migration).
- Real stereo PCM and 128-point grouped FFT history drive the audio scenes;
  RIPPLE/AURORA remain ambient. Control gestures never reach the canvas.
- Host suite 8/8 (Organism 4,492 checks, settings 66), sanitizer clean, firmware
  1,806,064 B with zero warnings. Final image boots into Organism, opens PCM
  capture, holds DRIFT at 30.2 fps and has no errors/stalls. Panel and audio-scene
  feel/per-scene rates still need board verification.
- Detail: [`organism-visuals-validation.md`](organism-visuals-validation.md).

## Screen power / screensaver

- Defaults: random controls-free Organism scene after 10 idle minutes; backlight
  0% after 20 idle minutes. Audio/Wi-Fi/HA continue; rendering pauses while off.
- Wake touch restores brightness, is consumed, and returns to the previous app on
  release. Delays are configurable on Settings → DISPLAY / AUDIO.
- Settings blob v3 appends both delays and migrates v2/v1 records.
- Shortened 1/2-minute hardware test: screensaver at 61.4 s, display off at
  121.4 s, zero errors/stalls. Final 10/20 image boots with the expected NVS
  values. Detail: [`screen-power-validation.md`](screen-power-validation.md).

## UI v2 visual pass

Implements `docs/UI_V2_SPEC.md` (workspace repo) without changing service APIs
or the HA/tuner call paths.

- Shared `ui_theme` helpers: palette, pills, card accent bars, icon badges,
  Kelvin-to-RGB, procedural weather icons (sun/moon/clouds/rain/bolt/wind),
  Wi-Fi signal bars and per-panel fixture orbs. All animated icons are
  preallocated child shapes; updates only move/show/hide them.
- Dashboard: HA status pill + ALL ON/ALL OFF, clock seconds/NTP badge/progress,
  weather card and detail with animated icons, network + audio status with
  signal bars and meters, four light cards with dynamic accent bars, fixture
  orbs, state/FX pills and percentage brightness, plus the full light detail
  (preset brightness, Kelvin ramp, RGB swatches, highlighted SCENE/ANIMATE).
- Launcher, Tuner, Organism, Settings and Diagnostics received the specified
  status strip, gauges, preset chips, waveform preview, beveled HUD, accent
  bars, scan-row Wi-Fi/RSSI coloring and touch crosshair.
- `make ci-quick` 8/8; firmware 1,835,120 B (78% free) with zero warnings.
  Build-only pass: the board was not flashed, so on-screen layout and
  animation timing still need a device check.

## UI v2.1 visual fidelity, free-choice color & forecasts

Implements `docs/UI_V2_1_SPEC.md` (workspace repo). No service API or HA call
path was renamed; `ha_client` gained weather forecast reads only.

- `ui_theme_card()` now draws a vertical `0x161F2C → 0x0F151E` gradient, 16 px
  radius and a soft 14 px drop shadow. Badges and lit fixture orbs get colored
  halo shadows. Buttons stay flat and shadow-free (dozens of blur shadows were
  measurable), and accent bars are inset 16 px so nothing pokes past the
  rounded corners.
- **`clip_corner` is deliberately not used**: on this LVGL 9.5 build/
  configuration, `lv_obj_set_style_clip_corner(card, true, 0)` makes the draw
  task list grow without bound on the dashboard's first frame (LVGL task never
  returns, watchdog storm, audio starvation). Verified by bisection: with
  `clip_corner` off and everything else identical the dashboard renders at
  9 fps idle with zero watchdogs. The visual intent is met by the inset accent
  bar and the inset ambient glow panel.
- Global chrome: `s_root` uses `UI_COLOR_BG`; HOME is now an 88×38
  `UI_COLOR_ELEVATED` pill at `(H_RES-116, 16)` with `LV_SYMBOL_HOME " HOME"`.
- Light cards: ambient top glow, card border, power button (solid active color,
  dark glyph, colored glow) and brightness slider indicator all follow the
  active light color; `UNSET` replaces the wide `NOT CONFIGURED` pill; pills
  moved so they no longer overlap. `make_panel()` is non-clickable with
  `LV_OBJ_FLAG_EVENT_BUBBLE`, so taps on sub-panels reach the card.
- Free-choice color: 8 one-tap swatches on every compact light card; the light
  detail's right column now has a 16-tile palette, a continuous 0..359° hue
  slider over a 6-segment rainbow bar, a 0..100 % saturation slider, a live
  `62×50` preview with `#RRGGBB`, and the 6 named presets. Hue/sat sync back
  from HA colors; commands are only queued on release.
- Weather: `ha_weather_t` grew humidity, wind, pressure and 6 hourly / 7 daily
  forecast slots; `ha_client` parses the extra attributes, preserves forecast
  arrays across WebSocket pushes, and pulls `weather.get_forecasts` for
  `hourly` + `daily` (unsupported types are ignored, not treated as transport
  failures). The compact card shows humidity/wind; the new 968×504 detail has
  hero + telemetry, `TODAY'S FORECAST` with 6 hourly slots and `7-DAY OUTLOOK`
  with 7 columns, each with a procedural mini weather icon keyed on condition.
- Weather shapes share one static style so the 13 mini icons stay cheap;
  forecast labels only rewrite on change (LVGL's `lv_label_set_text()` always
  reallocates). Hardware: three minutes of automated detail open/close cycles
  (light ↔ weather) with zero watchdogs/asserts, internal heap min 50.9 KB and
  no drift, then the normal image reflashed. `make ci-quick` 8/8, firmware
  1,845,344 B (78 % free) with zero warnings.

## UI v2.2 realtime color, smart FX & quick timer

Implements `docs/UI_V2_2_SPEC.md` (workspace repo). Hardware-verified by
booting the dashboard directly, then reflashed with the normal launcher image.

- **Realtime sliders**: brightness, color temperature and hue/saturation now
  send a throttled live command every 130 ms while the finger moves and always
  commit the final value on release. `ha_worker_task()` drains the queue
  (`HA_CMD_QUEUE_DEPTH` 8 → 24) and coalesces duplicate
  `(kind, light_cmd, index)` commands, so only the freshest position is POSTed
  while non-matching commands keep their order. `light_pull()` no longer
  overwrites `on`/`brightness`/`color_temp_k`/`rgb` while the hue/sat sliders
  are pressed or a command is pending.
- Light detail: the six named `WARM/WHITE/COOL/RED/GREEN/BLUE` text presets are
  gone; the 16-tile palette is now 48×42 (radius 10), the hue slider is 22 px
  tall over an 18 px rainbow bar and the live preview is 62×64.
- Compact light cards: eight quick swatches in 2 rows × 4 columns, 43×22 each
  (about 3× the old touch area).
- Every detail view uses a `LV_SYMBOL_LEFT` arrow button instead of `BACK`.
- Weather: hourly slots step through the JSON by 3 hours (+0h…+15h, 18 h span,
  stride 1 for short arrays) and the subtitle reads `Every 3 hours (18h span)`.
  When met.no returns 6 daily entries, the 7th is extrapolated with the next
  weekday label so the outlook never shows `--`.
- Smart FX (new, firmware-driven): `MIC RHYTHM` maps 16-band FFT bass/mid/
  treble and beat transients (`> 3.5 dB` over a rolling average) to hue and
  brightness, `COLOR CYCLE` cycles 360° hue and `CANDLE` breathes warm amber.
  10 Hz local preview, HA writes every 300 ms (mic) / 600 ms (cycle, candle),
  `FX: MIC/CYCLE/CANDLE` pill on the card, and any manual color/power action
  stops the animation. The Tuya effect buttons and the HA `SCENE` script share
  one compact `TUYA BULB MODE` row.
- Quick timer: `kitchen_timer` state plus a background FreeRTOS task survive app
  switches; the CLOCK card shows an idle/running/ringing pill (with the clock bar
  as progress and a pulsing red border alarm), and the Clock detail is now a
  two-column Clock + Timer view with `+1/+5/+10/+15 MIN`, `1/3/5/10 MIN`,
  `-30s/+30s/CLEAR`, `START/PAUSE/STOP ALARM` and `RESET`. At zero it rings a
  880/1320 Hz dual-tone chime for up to 20 s on the `AUDIO_PRIO_NOTIFICATION`
  lane, unmuting and restoring the previous mute state.
- `ha_client_set_light_rgb_brightness()` was added so animations move color and
  level in one POST; `ha_client_set_light_rgb()` delegates to it.
- Verified: `make ci-quick` 8/8, zero build warnings, firmware 1,854,208 B
  (78 % free), flashed with verified hashes. Booted with
  `CONFIG_APP_BOOT_APP="dashboard"`: rendered at 9 fps, HA connected (6 hourly /
  7 daily slots), a temporary 10 s timer rang and auto-stopped the ES8311 lane
  with no asserts, then the launcher image was rebuilt, reflashed and re-checked.

## UI v2.3 weather-crash fix, individual bulbs, color-cycle picker

Implements `docs/UI_V2_3_SPEC.md` §1–§6 (workspace repo). Flashed and verified
on the board.

- **Weather detail crash**: LVGL adapter stack raised to 24 KB
  (`cfg.lv_adapter_cfg.task_stack_size`) and the procedural weather glyph
  compacted from 21 to 7 children (`WX_SUN_OR_MOON`, `WX_MOON_CUT`,
  `WX_CLOUD_BACK/MAIN/PUFF`, `WX_PRECIP_A/B`). The Weather Detail view drops
  from ~390 to ~190 LVGL objects. Only the on-screen hero icon animates (grid
  icon when no detail is open, detail icon when `detail_kind == CARD_WEATHER`).
  Dashboard `make_button()` now uses a plain container instead of
  `ui_theme_card()` (no gradient/shadow style nodes).
- **Header**: `HA CONNECTED` pill moved from `x=246` to `x=284, y=20`, clearing
  the 192 px `DASHBOARD` title.
- **Settings/Tuner**: buttons and selected tabs are flat
  (`LV_GRAD_DIR_NONE`, zero shadow); selected tabs use a 2 px accent border with
  `UI_COLOR_BG` text, so no cyan→black gradient and no unreadable black text.
- **Timer alarm**: `KITCHEN_ALARM_AMPLITUDE` 3600 → 24000, lane `gain_db = 6`,
  880 Hz + 1760 Hz bell with soft clipping, and the speaker volume is set to the
  new `ALARM VOLUME` slider value (20–100 %, default 90 %) while ringing and
  restored afterwards. The Clock detail right column was compacted and gained
  the volume slider and a `TEST BELL` button.
- **Individual bulbs** (`HA_SUBLIGHT_COUNT = 6`): `ha_client` syncs the four
  Quincho bondis and two Living veladores in `sync_all()`, follows them over
  WebSocket, and exposes `ha_client_get_sublight*()` /
  `ha_client_set_sublight*()`. `ha_cmd_t` carries `is_sublight`, so commands
  keep the same latest-wins coalescing. Light 0/1 detail headers gained a
  `BULBS (4)/(2)` toggle to the new Individual Bulbs screen (2 or 4 columns),
  each with power, brightness, color temperature, 8 quick swatches and a 360°
  hue slider.
- **Smart FX**: `CANDLE` removed. `COLOR CYCLE` now steps only through the eight
  toggleable palette chips (`cycle_mask`, default `0b10110101`, at least two)
  and sends `transition: 2` every 2.2 s so the bulb crossfades in its own PWM
  stage. `MIC RHYTHM` gained a `MIC SENSITIVITY` slider (10–100 %, default 55 %)
  that moves a −46 dBFS noise gate and the beat margin, plus a 900 ms beat hold,
  so silence sends no packets.
- `ha_client_set_light_rgb_transition()` added (RGB + brightness + optional
  bulb-side fade).
- Verified: `make ci-quick` 8/8, zero build warnings, firmware 1,860,304 B
  (78 % free), flashed with verified hashes. A temporary dashboard-boot image
  walked Weather → Quincho → Bulbs (4) → Bulbs (2) → Clock → close at 9 fps with
  no panic and heap returning to baseline; the launcher image was then rebuilt,
  reflashed and re-checked (all six sublights synced from HA).

## Next

For UI v3 (branch `ui-v3`), the ordered list is §16.4 of
`../../docs/UI_V3_SPEC.md` in the workspace repo. The items below are from v2.3.

1. Final 10/20 boot plus physical wake-touch and wake-consumption check.
2. Board-side Organism panel/all-scene frame-rate check, SAVE/reload and
   real-audio soak.
3. On-screen touch pass of the four HA dashboard panels, 30-minute live-HA soak,
   and physical 401/timeout fault injection; plus remaining M10 manual
   scan/timezone checks.
4. M11 24-hour soak waived/deferred after the owner's real >24-hour run; M8/M9
   longer soaks also remain deferred.
5. Remaining product ideas are captured in [`backlog.md`](backlog.md).
