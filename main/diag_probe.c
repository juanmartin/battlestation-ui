#include "diag_probe.h"

#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_attr.h"
#include "esp_core_dump.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "nvs.h"
#include "sdkconfig.h"
#include "app_manager.h"
#include "audio_service.h"
#include "temperature_service.h"

#define DIAG_TASK_STACK 6144
#define DIAG_PERIOD_MS 5000
#define DIAG_STALL_WARN_CYCLES 2
#define DIAG_STALL_ABORT_CYCLES 6   /* 30 s without a UI heartbeat */
#define DIAG_STACK_REPORT_CYCLES 12 /* 60 s */
#define DIAG_MAX_TASKS 64
#define DIAG_RTC_MAGIC 0xD1A6B007u
#define DIAG_NVS_NAMESPACE "diag"

static const char *TAG = "diag_probe";
static lv_display_t *s_disp;

/* Survives panic, watchdog and esp_restart() resets (not power-on). Refreshed
 * every heartbeat; the shutdown handler adds who called esp_restart(). Change
 * DIAG_RTC_MAGIC whenever this layout changes. */
typedef struct {
    uint32_t magic;
    uint32_t uptime_s;
    uint32_t int_min;
    uint32_t heartbeat;
    uint32_t sw_restart;
    char restart_by[16];
} diag_rtc_record_t;

static RTC_NOINIT_ATTR diag_rtc_record_t s_rtc;

/* Written once by diag_probe_boot_init() before any reader exists. */
static diag_history_t s_history;
static bool s_history_ready;

static const char *const s_reset_keys[DIAG_RESET_CLASS_COUNT] = {
    [DIAG_RESET_PANIC] = "panic",
    [DIAG_RESET_INT_WDT] = "int_wdt",
    [DIAG_RESET_TASK_WDT] = "task_wdt",
    [DIAG_RESET_BROWNOUT] = "brownout",
    [DIAG_RESET_SW] = "sw",
    [DIAG_RESET_OTHER] = "other",
};

/* Tasks whose free stack is logged every 60 s. LVGL's two SW draw units are
 * both named "swdraw" (lv_draw_sw.c); "ha_ws" is the HA WebSocket client;
 * "wifi_probe" runs the esp_hosted Wi-Fi RPCs (track H). */
static const char *const s_stack_tasks[] = {
    "lvgl", "swdraw", "kitchen_timer", "organism", "tuner_dsp", "tuner_gen",
    "audio_rx", "audio_tx", "audio_analysis", "ha_worker", "ha_ws",
    "wifi_probe", "sys_evt", "esp_timer", "diag_probe",
};

typedef struct {
    TaskStatus_t tasks[DIAG_MAX_TASKS];
    char line[512];
} diag_stack_report_t;

/* Allocated once in PSRAM on the first 60 s report. */
static diag_stack_report_t *s_stack_report;

static const char *task_state_name(eTaskState state)
{
    switch (state) {
    case eRunning:
        return "running";
    case eReady:
        return "ready";
    case eBlocked:
        return "blocked";
    case eSuspended:
        return "suspended";
    case eDeleted:
        return "deleted";
    default:
        return "invalid";
    }
}

const char *diag_probe_reset_reason_name(esp_reset_reason_t reason)
{
    switch (reason) {
    case ESP_RST_POWERON:
        return "POWERON";
    case ESP_RST_EXT:
        return "EXT";
    case ESP_RST_SW:
        return "SW";
    case ESP_RST_PANIC:
        return "PANIC";
    case ESP_RST_INT_WDT:
        return "INT_WDT";
    case ESP_RST_TASK_WDT:
        return "TASK_WDT";
    case ESP_RST_WDT:
        return "WDT";
    case ESP_RST_DEEPSLEEP:
        return "DEEPSLEEP";
    case ESP_RST_BROWNOUT:
        return "BROWNOUT";
    case ESP_RST_USB:
        return "USB";
    case ESP_RST_JTAG:
        return "JTAG";
    case ESP_RST_PWR_GLITCH:
        return "PWR_GLITCH";
    case ESP_RST_CPU_LOCKUP:
        return "CPU_LOCKUP";
    default:
        return "OTHER";
    }
}

static diag_reset_class_t reset_class(esp_reset_reason_t reason)
{
    switch (reason) {
    case ESP_RST_PANIC:
    case ESP_RST_CPU_LOCKUP: /* double exception: a panic that could not report */
        return DIAG_RESET_PANIC;
    case ESP_RST_INT_WDT:
        return DIAG_RESET_INT_WDT;
    case ESP_RST_TASK_WDT:
        return DIAG_RESET_TASK_WDT;
    case ESP_RST_BROWNOUT:
    case ESP_RST_PWR_GLITCH:
        return DIAG_RESET_BROWNOUT;
    case ESP_RST_SW:
        return DIAG_RESET_SW;
    default:
        return DIAG_RESET_OTHER;
    }
}

/* Registered with esp_register_shutdown_handler(): runs inside esp_restart()
 * (not on panic) in the context of the task that called it, e.g. esp_hosted's
 * SDIO threads via hosted_restart_host(). RTC stores only: no logging, no
 * allocation. */
static void diag_shutdown_handler(void)
{
    const char *name = pcTaskGetName(NULL);
    size_t i = 0;
    if (name != NULL) {
        for (; i < sizeof(s_rtc.restart_by) - 1 && name[i] != '\0'; i++) {
            s_rtc.restart_by[i] = name[i];
        }
    }
    for (; i < sizeof(s_rtc.restart_by); i++) {
        s_rtc.restart_by[i] = '\0';
    }
    s_rtc.uptime_s = (uint32_t)(esp_timer_get_time() / 1000000);
    s_rtc.sw_restart = 1;
    s_rtc.magic = DIAG_RTC_MAGIC;
}

static void count_reset(diag_reset_class_t cls)
{
    nvs_handle_t nvs;
    esp_err_t err = nvs_open(DIAG_NVS_NAMESPACE, NVS_READWRITE, &nvs);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "reset counters unavailable: nvs_open: %s", esp_err_to_name(err));
        return;
    }

    for (int i = 0; i < DIAG_RESET_CLASS_COUNT; i++) {
        uint32_t value = 0;
        err = nvs_get_u32(nvs, s_reset_keys[i], &value);
        if (err != ESP_OK && err != ESP_ERR_NVS_NOT_FOUND) {
            ESP_LOGW(TAG, "reset counter '%s' unreadable: %s", s_reset_keys[i],
                     esp_err_to_name(err));
            value = 0;
        }
        s_history.counts[i] = value;
    }
    s_history.counts[cls]++;
    s_history.counts_valid = true;

    /* The one NVS write of this boot. */
    err = nvs_set_u32(nvs, s_reset_keys[cls], s_history.counts[cls]);
    if (err == ESP_OK) {
        err = nvs_commit(nvs);
    }
    nvs_close(nvs);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "reset counter '%s' not saved: %s", s_reset_keys[cls],
                 esp_err_to_name(err));
    }
}

void diag_probe_boot_init(void)
{
    if (s_history_ready) {
        return;
    }

    memset(&s_history, 0, sizeof(s_history));
    s_history.reason = esp_reset_reason();
    diag_reset_class_t cls = reset_class(s_history.reason);

    diag_rtc_record_t prev = s_rtc;
    if (prev.magic == DIAG_RTC_MAGIC) {
        s_history.prev_valid = true;
        s_history.prev_uptime_s = prev.uptime_s;
        s_history.prev_int_min = prev.int_min;
        if (prev.sw_restart != 0) {
            s_history.sw_restart = true;
            memcpy(s_history.restart_by, prev.restart_by, sizeof(s_history.restart_by));
            s_history.restart_by[sizeof(s_history.restart_by) - 1] = '\0';
        }
    }

    /* Re-arm for this run before anything can restart: a reset before the
     * first heartbeat then reports this boot, not the stale run. Seed the
     * heap minimum so an early restart does not read as 0 KB free. */
    memset(&s_rtc, 0, sizeof(s_rtc));
    s_rtc.uptime_s = (uint32_t)(esp_timer_get_time() / 1000000);
    s_rtc.int_min = (uint32_t)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL);
    s_rtc.magic = DIAG_RTC_MAGIC;

    if (s_history.prev_valid) {
        uint32_t minutes = s_history.prev_uptime_s / 60u;
        if (s_history.sw_restart) {
            ESP_LOGW(TAG, "previous run: reason=%s uptime=%uh%02um int_min=%uKB restart_by=%s",
                     diag_probe_reset_reason_name(s_history.reason),
                     (unsigned)(minutes / 60u), (unsigned)(minutes % 60u),
                     (unsigned)(s_history.prev_int_min / 1024u),
                     s_history.restart_by[0] != '\0' ? s_history.restart_by : "?");
        } else {
            ESP_LOGW(TAG, "previous run: reason=%s uptime=%uh%02um int_min=%uKB",
                     diag_probe_reset_reason_name(s_history.reason),
                     (unsigned)(minutes / 60u), (unsigned)(minutes % 60u),
                     (unsigned)(s_history.prev_int_min / 1024u));
        }
    }

    esp_err_t err = esp_register_shutdown_handler(diag_shutdown_handler);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_restart() tracing unavailable: %s", esp_err_to_name(err));
    }

    count_reset(cls);
    s_history_ready = true;
}

esp_err_t diag_probe_get_history(diag_history_t *out)
{
    if (out == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!s_history_ready) {
        return ESP_ERR_INVALID_STATE;
    }
    *out = s_history;
    return ESP_OK;
}

static void report_coredump(void)
{
#if CONFIG_ESP_COREDUMP_ENABLE_TO_FLASH && CONFIG_ESP_COREDUMP_DATA_FORMAT_ELF
    esp_err_t err = esp_core_dump_image_check();
    /* NOT_FOUND: no partition. INVALID_SIZE: blank (erased) partition, the
     * normal no-crash case; a corrupt size is already logged by espcoredump. */
    if (err == ESP_ERR_NOT_FOUND || err == ESP_ERR_INVALID_SIZE) {
        return;
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "coredump partition holds an unreadable image: %s",
                 esp_err_to_name(err));
        return;
    }

    /* The summary embeds a stack dump (CONFIG_ESP_COREDUMP_SUMMARY_STACKDUMP_SIZE):
     * keep it off this task's stack. */
    esp_core_dump_summary_t *summary =
        heap_caps_calloc(1, sizeof(*summary), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (summary == NULL) {
        ESP_LOGW(TAG, "coredump present (no memory for its summary); "
                      "read with `idf.py coredump-info`");
        return;
    }

    err = esp_core_dump_get_summary(summary);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "coredump present (summary failed: %s); read with `idf.py coredump-info`",
                 esp_err_to_name(err));
        heap_caps_free(summary);
        return;
    }

    char reason[128];
    if (esp_core_dump_get_panic_reason(reason, sizeof(reason)) != ESP_OK) {
        strcpy(reason, "?");
    }
    summary->exc_task[sizeof(summary->exc_task) - 1] = '\0';

    ESP_LOGW(TAG,
             "coredump: task=%s pc=0x%08" PRIx32 " mcause=0x%" PRIx32 " mtval=0x%08" PRIx32
             " ra=0x%08" PRIx32 " sp=0x%08" PRIx32 " elf=%.8s reason=\"%s\"; "
             "read with `idf.py coredump-info`",
             summary->exc_task, summary->exc_pc, summary->ex_info.mcause,
             summary->ex_info.mtval, summary->ex_info.ra, summary->ex_info.sp,
             (const char *)summary->app_elf_sha256, reason);
    heap_caps_free(summary);
#endif
}

__attribute__((format(printf, 4, 5)))
static void line_append(char *buf, size_t cap, size_t *len, const char *fmt, ...)
{
    if (*len >= cap - 1) {
        return;
    }
    va_list args;
    va_start(args, fmt);
    int n = vsnprintf(buf + *len, cap - *len, fmt, args);
    va_end(args);
    if (n > 0) {
        *len += (size_t)n;
        if (*len > cap - 1) {
            *len = cap - 1;
        }
    }
}

static void log_task_stacks(void)
{
    if (s_stack_report == NULL) {
        s_stack_report = heap_caps_calloc(1, sizeof(*s_stack_report),
                                          MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (s_stack_report == NULL) {
            ESP_LOGW(TAG, "stacks: no memory for the task snapshot");
            return;
        }
    }

    UBaseType_t count = uxTaskGetSystemState(s_stack_report->tasks, DIAG_MAX_TASKS, NULL);
    if (count == 0) {
        ESP_LOGW(TAG, "stacks: %u tasks do not fit the %d-entry snapshot",
                 (unsigned)uxTaskGetNumberOfTasks(), DIAG_MAX_TASKS);
        return;
    }

    char *line = s_stack_report->line;
    const size_t cap = sizeof(s_stack_report->line);
    size_t len = 0;
    line[0] = '\0';
    for (size_t i = 0; i < sizeof(s_stack_tasks) / sizeof(s_stack_tasks[0]); i++) {
        line_append(line, cap, &len, "%s%s=", i > 0 ? " " : "", s_stack_tasks[i]);
        int found = 0;
        for (UBaseType_t t = 0; t < count; t++) {
            const TaskStatus_t *task = &s_stack_report->tasks[t];
            if (task->pcTaskName == NULL || strcmp(task->pcTaskName, s_stack_tasks[i]) != 0) {
                continue;
            }
            line_append(line, cap, &len, "%s%u", found > 0 ? "/" : "",
                        (unsigned)(task->usStackHighWaterMark * sizeof(StackType_t)));
            found++;
        }
        if (found == 0) {
            line_append(line, cap, &len, "-");
        }
    }
    ESP_LOGI(TAG, "stack free (bytes): %s", line);
}

static void diag_task(void *arg)
{
    (void)arg;

    ESP_LOGI(TAG, "reset reason: %s; heartbeat starting",
             diag_probe_reset_reason_name(esp_reset_reason()));
    report_coredump();

    uint32_t last_heartbeat = 0;
    uint32_t stall_cycles = 0;
    uint32_t cycles = 0;

    while (true) {
        vTaskDelay(pdMS_TO_TICKS(DIAG_PERIOD_MS));
        cycles++;

        uint32_t heartbeat = app_manager_heartbeat();
        uint32_t fps = app_manager_fps();
        TaskHandle_t lvgl = xTaskGetHandle("lvgl");
        TaskHandle_t audio_rx = xTaskGetHandle("audio_rx");
        TaskHandle_t audio_tx = xTaskGetHandle("audio_tx");
        TaskHandle_t audio_analysis = xTaskGetHandle("audio_analysis");
        eTaskState lvgl_state = lvgl ? eTaskGetState(lvgl) : eDeleted;
        eTaskState audio_rx_state = audio_rx ? eTaskGetState(audio_rx) : eDeleted;
        eTaskState audio_tx_state = audio_tx ? eTaskGetState(audio_tx) : eDeleted;
        eTaskState audio_analysis_state = audio_analysis ? eTaskGetState(audio_analysis) : eDeleted;
        UBaseType_t lvgl_stack = lvgl ? uxTaskGetStackHighWaterMark(lvgl) : 0;
        UBaseType_t audio_rx_stack = audio_rx ? uxTaskGetStackHighWaterMark(audio_rx) : 0;
        UBaseType_t audio_tx_stack = audio_tx ? uxTaskGetStackHighWaterMark(audio_tx) : 0;
        UBaseType_t audio_analysis_stack = audio_analysis ? uxTaskGetStackHighWaterMark(audio_analysis) : 0;
        audio_service_status_t audio_status = {0};
        if (audio_service_get_status(&audio_status) != ESP_OK) {
            memset(&audio_status, 0, sizeof(audio_status));
        }
        float temp_c = -999.0f;
        if (!temperature_service_read(&temp_c)) {
            temp_c = -999.0f;
        }
        size_t int_min = heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL);
        size_t int_blk = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
        size_t lv_in_use = lv_mem_psram_in_use();

        bool stalled = (heartbeat == last_heartbeat);
        if (stalled) {
            stall_cycles++;
        } else {
            stall_cycles = 0;
        }
        last_heartbeat = heartbeat;

        s_rtc.uptime_s = (uint32_t)(esp_timer_get_time() / 1000000);
        s_rtc.int_min = (uint32_t)int_min;
        s_rtc.heartbeat = heartbeat;

        ESP_LOGI(TAG,
                 "heartbeat=%u fps=%u lvgl=%s/%u audio_rx=%s/%u audio_tx=%s/%u audio_analysis=%s/%u "
                 "tx=%u under=%u pbr=%d muted=%d int=%u int_min=%u int_blk=%u psram=%u lv=%u "
                 "temp=%.1f stall=%u",
                 (unsigned)heartbeat, (unsigned)fps,
                 task_state_name(lvgl_state), (unsigned)(lvgl_stack * sizeof(StackType_t)),
                 task_state_name(audio_rx_state), (unsigned)(audio_rx_stack * sizeof(StackType_t)),
                 task_state_name(audio_tx_state), (unsigned)(audio_tx_stack * sizeof(StackType_t)),
                 task_state_name(audio_analysis_state), (unsigned)(audio_analysis_stack * sizeof(StackType_t)),
                 (unsigned)audio_status.tx_frames,
                 (unsigned)audio_status.tx_underruns,
                 (int)audio_status.playback_ready,
                 (int)audio_status.output_muted,
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                 (unsigned)int_min, (unsigned)int_blk,
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
                 (unsigned)lv_in_use,
                 temp_c, (unsigned)stall_cycles);

        if ((cycles % DIAG_STACK_REPORT_CYCLES) == 0) {
            log_task_stacks();
        }

        if (stall_cycles >= DIAG_STALL_WARN_CYCLES) {
            ESP_LOGW(TAG,
                     "UI STALL: heartbeat has not moved for %u s (lvgl=%s, fps=%u)",
                     (unsigned)(stall_cycles * 5), task_state_name(lvgl_state), (unsigned)fps);
        }
        if (stall_cycles >= DIAG_STALL_ABORT_CYCLES) {
            /* A controlled panic leaves a core dump with every task's stack
             * (where the LVGL task is stuck); a frozen panel leaves nothing. */
            ESP_LOGE(TAG, "UI stalled 30 s, aborting for a coredump");
            abort();
        }
    }
}

esp_err_t diag_probe_start(lv_display_t *disp)
{
    if (disp == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    diag_probe_boot_init(); /* no-op when app_main already called it */
    s_disp = disp;
    BaseType_t ok = xTaskCreatePinnedToCore(diag_task, "diag_probe", DIAG_TASK_STACK, NULL, 2,
                                            NULL, 0);
    return ok == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}
