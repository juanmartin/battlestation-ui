# Screen power and screensaver refinement

Target: rev1.3, 1024×600, direct framebuffer Organism path.

## Behavior

- Defaults: screensaver after **10 minutes** idle; display backlight off after
  **20 minutes** idle.
- The screensaver is a random Organism scene with no toolbar, panel or HOME
  button. Audio continues and sound-reactive scenes still react.
- The display-off stage sets the backlight to 0%. Audio, Wi-Fi, Home Assistant,
  timers and services remain active.
- A touch while the display is off restores the configured brightness. The
  screensaver remains visible until release; releasing returns to the app that
  was active before the screensaver.
- Wake touches are consumed by the screensaver and cannot click the restored
  app.
- While the display is off, the Organism render loop pauses.
- Both delays are configurable from **Settings → DISPLAY / AUDIO → SCREEN
  POWER**; `OFF` disables the corresponding stage.

## Settings migration

- NVS settings blob version **3** appends `screen_saver_minutes` and
  `screen_off_minutes`.
- Version 2 blobs retain all existing Organism/Wi-Fi/audio/HA values and receive
  the 10/20-minute defaults.
- Version 1 blobs continue to migrate through the existing path.
- Values are clamped to `0..120` minutes; 0 means off.

## Validation

- Host settings suite covers defaults, clamps, current roundtrip, v1 and v2
  migration, CRC corruption and wrong-size/version rejection.
- Firmware build: **1,808,528 B**, 78% free, zero compiler warnings.
- Hardware shortened test with temporary **1/2-minute** defaults:
  - screensaver mounted at **61.4 s** and logged `screensaver started from
    'launcher'`;
  - display-off stage occurred at **121.4 s**, following the configured idle
    timeline;
  - no errors, panic, stall or reset.
- Final 10/20-minute image boots to the launcher, loads NVS v3, and reports
  `saver=10min off=20min` with zero errors.
- Touch wake, brightness restoration, return-to-previous-app and wake-touch
  consumption: **pending physical touch test**.
