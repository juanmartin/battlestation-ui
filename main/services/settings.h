#pragma once

#include <stdbool.h>

#include "esp_err.h"
#include "settings_codec.h"

/*
 * Runtime settings: one versioned NVS blob, loaded before display/audio/Wi-Fi
 * start. Kconfig defaults are written to NVS only when no blob exists (first
 * boot). A blob this build cannot read (another version, wrong length, bad
 * CRC) is left untouched and the defaults stay in RAM, so flashing a build
 * with a different codec never erases the stored Wi-Fi and HA settings. An
 * explicit save (Settings page, Organism SAVE) still writes the blob.
 */
esp_err_t settings_init(void);

/* In-memory settings; NULL before settings_init() succeeds. */
const app_settings_t *settings_get(void);

/* Validate and copy into memory. Does not write NVS; call settings_save(). */
esp_err_t settings_update(const app_settings_t *settings);

/* Persist the current in-memory settings. */
esp_err_t settings_save(void);

/* Rebuild from Kconfig defaults and persist (animations back on too). */
esp_err_t settings_reset_defaults(void);

/* UI v3 motion toggle (spec 14.1 R6). It lives in its own NVS key, outside
 * the versioned blob, so older builds keep reading the blob and ignore it.
 * Default on when the key is missing. The getter is a RAM read. */
bool settings_animations(void);
/* Updates RAM at once and writes the key; returns the NVS error, if any. */
esp_err_t settings_set_animations(bool on);
