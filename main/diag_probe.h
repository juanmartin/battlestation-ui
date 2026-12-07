#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "esp_system.h"
#include "lvgl.h"

/* Reset classes counted in NVS namespace "diag", one increment per boot. */
typedef enum {
    DIAG_RESET_PANIC = 0,
    DIAG_RESET_INT_WDT,
    DIAG_RESET_TASK_WDT,
    DIAG_RESET_BROWNOUT,
    DIAG_RESET_SW,
    DIAG_RESET_OTHER,
    DIAG_RESET_CLASS_COUNT,
} diag_reset_class_t;

typedef struct {
    esp_reset_reason_t reason;    /* why the previous run ended */
    bool prev_valid;              /* RTC record of the previous run survived */
    uint32_t prev_uptime_s;       /* previous run's uptime (last heartbeat or esp_restart) */
    uint32_t prev_int_min;        /* previous run's minimum free internal heap, bytes */
    bool sw_restart;              /* previous run ended in esp_restart() */
    char restart_by[16];          /* task that called esp_restart(), "" if unknown */
    bool counts_valid;            /* counts[] were read from NVS */
    uint32_t counts[DIAG_RESET_CLASS_COUNT];
} diag_history_t;

/* Call once, early in app_main, after NVS is initialised (settings_init) and
 * before Wi-Fi/esp_hosted start: snapshots the previous run's RTC record,
 * re-arms it for this run, registers the esp_restart() shutdown handler and
 * counts this reset in NVS. */
void diag_probe_boot_init(void);

esp_err_t diag_probe_start(lv_display_t *disp);

/* Copy of the boot-time reset history (stable after diag_probe_boot_init). */
esp_err_t diag_probe_get_history(diag_history_t *out);

const char *diag_probe_reset_reason_name(esp_reset_reason_t reason);

/* Bytes currently allocated by LVGL (main/lv_mem_psram.c). */
size_t lv_mem_psram_in_use(void);
