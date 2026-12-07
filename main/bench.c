#include "bench.h"

#include <inttypes.h>
#include <string.h>

#include "app_manager.h"
#include "bsp/display.h"
#include "bsp/esp-bsp.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_lv_adapter.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "ha_client.h"
#include "organism_engine.h"

static const char *TAG = "bench";

#define BENCH_TASK_STACK 6144
#define BENCH_TASK_PRIORITY 2
#define BENCH_TASK_CORE 0
#define BENCH_HA_WAIT_MS 45000
#define BENCH_SCENE_HALF_MS 4000
#define BENCH_MOUNT_CYCLES 10
#define BENCH_PAGE_MS 8000

/* LVGL refresh statistics from display events (LVGL task context). */
typedef struct {
    uint32_t frames;       /* refresh cycles that rendered something */
    uint64_t render_us;    /* RENDER_START..RENDER_READY, includes flushes */
    uint32_t render_max_us;
    uint64_t flush_us;     /* flush callbacks (rotate + buffer switch) */
    uint32_t flush_calls;
    uint64_t inv_px;       /* invalidated pixels, before joining */
    uint32_t inv_count;
} bench_lvgl_stats_t;

static lv_display_t *s_disp;
static portMUX_TYPE s_lv_lock = portMUX_INITIALIZER_UNLOCKED;
static bench_lvgl_stats_t s_lv;
static int64_t s_render_start_us;
static int64_t s_flush_start_us;

static void display_event_cb(lv_event_t *e)
{
    const lv_event_code_t code = lv_event_get_code(e);
    const int64_t now = esp_timer_get_time();

    switch (code) {
    case LV_EVENT_RENDER_START:
        s_render_start_us = now;
        break;
    case LV_EVENT_RENDER_READY: {
        const uint32_t elapsed = (uint32_t)(now - s_render_start_us);
        portENTER_CRITICAL(&s_lv_lock);
        s_lv.frames++;
        s_lv.render_us += elapsed;
        if (elapsed > s_lv.render_max_us) {
            s_lv.render_max_us = elapsed;
        }
        portEXIT_CRITICAL(&s_lv_lock);
        break;
    }
    case LV_EVENT_FLUSH_START:
        s_flush_start_us = now;
        break;
    case LV_EVENT_FLUSH_FINISH:
        portENTER_CRITICAL(&s_lv_lock);
        s_lv.flush_us += (uint64_t)(now - s_flush_start_us);
        s_lv.flush_calls++;
        portEXIT_CRITICAL(&s_lv_lock);
        break;
    case LV_EVENT_INVALIDATE_AREA: {
        const lv_area_t *area = lv_event_get_param(e);
        if (area != NULL) {
            portENTER_CRITICAL(&s_lv_lock);
            s_lv.inv_px += (uint64_t)lv_area_get_size(area);
            s_lv.inv_count++;
            portEXIT_CRITICAL(&s_lv_lock);
        }
        break;
    }
    default:
        break;
    }
}

/*
 * Everything that touches LVGL objects runs in this LVGL timer, inside
 * lv_timer_handler() with the display lock already held. A busy page (the
 * tuner renders continuously) can hold the lock for seconds at a time, so the
 * bench task never takes it: it posts a request and waits for the timer.
 * The timer also counts as user activity so the idle screensaver never starts
 * during a bench (the synthetic organism touch bypasses the input device).
 */
static volatile int s_req_obj = -1;      /* tuner_bench_obj_t, -1 = none */
static volatile int s_req_code;          /* lv_event_code_t */
static volatile int s_req_result;        /* 0 pending, 1 sent, 2 no object */
static volatile int s_req_slider_hz = -1;
static volatile bool s_dragging;         /* fast timer while a drag runs */
static volatile uint32_t s_adapter_fps;  /* adapter's own counter, read here */
static volatile int s_preview_hz = -1;   /* slider value the preview shows */
static volatile int s_preview_points;
static volatile int s_preview_cycles;    /* upward crossings of the middle */
static volatile uint32_t s_drag_changes;  /* slider changes sent while dragging */
static volatile uint32_t s_drag_redraws;  /* ...after which the preview differed */
static uint32_t s_preview_sum;

static void bench_lv_timer_cb(lv_timer_t *timer)
{
    /* Slow (500 ms) unless a slider drag is being simulated, so the timer
     * itself costs nothing measurable during the organism scenes. */
    lv_timer_set_period(timer, s_dragging ? 30u : 500u);
    lv_display_trigger_activity(s_disp);
    uint32_t fps = 0;
    if (esp_lv_adapter_get_fps(s_disp, &fps) == ESP_OK) { /* lock is recursive */
        s_adapter_fps = fps;
    }
    const int which = s_req_obj;
    if (which >= 0) {
        lv_obj_t *obj = tuner_bench_obj((tuner_bench_obj_t)which);
        if (obj != NULL) {
            lv_obj_send_event(obj, (lv_event_code_t)s_req_code, NULL);
        }
        s_req_obj = -1;
        s_req_result = obj != NULL ? 1 : 2;
    }
    const int hz = s_req_slider_hz;
    if (hz >= 0) {
        s_req_slider_hz = -1;
        lv_obj_t *slider = tuner_bench_obj(TUNER_BENCH_TONE_FREQ);
        if (slider != NULL) {
            lv_slider_set_value(slider, hz, LV_ANIM_OFF);
            lv_obj_send_event(slider, LV_EVENT_VALUE_CHANGED, NULL);
        }
        /* What the preview line shows right after the change event. */
        lv_obj_t *preview = tuner_bench_obj(TUNER_BENCH_TONE_PREVIEW);
        if (preview != NULL) {
            uint32_t count = 0;
            const lv_point_precise_t *pts = tuner_bench_preview(&count);
            const int n = (int)count;
            const int32_t mid = lv_obj_get_height(preview) / 2;
            int cycles = 0;
            for (int i = 1; i < n; i++) {
                /* screen y grows downwards: rising is y going below mid */
                if (pts[i - 1].y >= mid && pts[i].y < mid) {
                    cycles++;
                }
            }
            uint32_t sum = (uint32_t)n;
            for (int i = 0; i < n; i++) {
                sum = sum * 31u + (uint32_t)(int32_t)pts[i].x;
                sum = sum * 31u + (uint32_t)(int32_t)pts[i].y;
            }
            if (s_dragging) {
                s_drag_changes++;
                s_drag_redraws += sum != s_preview_sum ? 1u : 0u;
            }
            s_preview_sum = sum;
            s_preview_points = n;
            s_preview_cycles = cycles;
            s_preview_hz = hz;
        }
    }
}

static void bench_sleep(uint32_t ms)
{
    vTaskDelay(pdMS_TO_TICKS(ms));
}

static void lvgl_take(bench_lvgl_stats_t *out)
{
    portENTER_CRITICAL(&s_lv_lock);
    *out = s_lv;
    memset(&s_lv, 0, sizeof(s_lv));
    portEXIT_CRITICAL(&s_lv_lock);
}

/* Per-task CPU time over a window, from FreeRTOS run-time stats (esp_timer
 * microseconds). Logs per-core idle and the busiest tasks. */
#define CPU_MAX_TASKS 64

typedef struct {
    TaskStatus_t tasks[CPU_MAX_TASKS];
    UBaseType_t count;
    int64_t at_us;
} cpu_snapshot_t;

static cpu_snapshot_t *s_cpu_begin;
static cpu_snapshot_t *s_cpu_end;

static void cpu_take(cpu_snapshot_t *snap)
{
    if (snap == NULL) {
        return;
    }
    snap->count = uxTaskGetSystemState(snap->tasks, CPU_MAX_TASKS, NULL);
    snap->at_us = esp_timer_get_time();
}

static void cpu_begin(void)
{
    if (s_cpu_begin == NULL) {
        s_cpu_begin = heap_caps_calloc(1, sizeof(cpu_snapshot_t), MALLOC_CAP_SPIRAM);
        s_cpu_end = heap_caps_calloc(1, sizeof(cpu_snapshot_t), MALLOC_CAP_SPIRAM);
    }
    cpu_take(s_cpu_begin);
}

static void cpu_end(const char *what)
{
    if (s_cpu_begin == NULL || s_cpu_end == NULL) {
        return;
    }
    cpu_take(s_cpu_end);
    const double window = (double)(s_cpu_end->at_us - s_cpu_begin->at_us);
    if (window <= 0.0) {
        return;
    }
    char line[256];
    int used = 0;
    double idle[2] = { 0.0, 0.0 };
    /* top 5 non-idle tasks by share of one core */
    const char *top_name[5] = { 0 };
    double top_pct[5] = { 0 };
    const char *low_stack_name = "";
    uint32_t low_stack = UINT32_MAX; /* bytes never used, over all tasks */
    int helper_stack = -1;
    for (UBaseType_t i = 0; i < s_cpu_end->count; i++) {
        const TaskStatus_t *t = &s_cpu_end->tasks[i];
        /* ipc0/ipc1 are IDF's fixed-size IPC tasks (CONFIG_ESP_IPC_TASK_
         * STACK_SIZE); report the lowest of the rest plus the helper. */
        if (strncmp(t->pcTaskName, "ipc", 3) != 0 &&
            (uint32_t)t->usStackHighWaterMark < low_stack) {
            low_stack = (uint32_t)t->usStackHighWaterMark;
            low_stack_name = t->pcTaskName;
        }
        if (strcmp(t->pcTaskName, "organism_hlp") == 0) {
            helper_stack = (int)t->usStackHighWaterMark;
        }
        uint32_t before = 0;
        for (UBaseType_t j = 0; j < s_cpu_begin->count; j++) {
            if (s_cpu_begin->tasks[j].xHandle == t->xHandle) {
                before = (uint32_t)s_cpu_begin->tasks[j].ulRunTimeCounter;
                break;
            }
        }
        const double pct = (double)(uint32_t)((uint32_t)t->ulRunTimeCounter - before) *
                           100.0 / window;
        if (strcmp(t->pcTaskName, "IDLE0") == 0) {
            idle[0] = pct;
            continue;
        }
        if (strcmp(t->pcTaskName, "IDLE1") == 0) {
            idle[1] = pct;
            continue;
        }
        for (int k = 0; k < 5; k++) {
            if (pct > top_pct[k]) {
                for (int m = 4; m > k; m--) {
                    top_pct[m] = top_pct[m - 1];
                    top_name[m] = top_name[m - 1];
                }
                top_pct[k] = pct;
                top_name[k] = t->pcTaskName;
                break;
            }
        }
    }
    used = snprintf(line, sizeof(line), "cpu %s: idle0=%.0f%% idle1=%.0f%%", what,
                    idle[0], idle[1]);
    for (int k = 0; k < 5 && top_name[k] != NULL && used < (int)sizeof(line); k++) {
        used += snprintf(line + used, sizeof(line) - (size_t)used, " %s=%.0f%%",
                         top_name[k], top_pct[k]);
    }
    if (used < (int)sizeof(line)) {
        snprintf(line + used, sizeof(line) - (size_t)used,
                 " min_stack=%s:%u hlp_stack=%d", low_stack_name,
                 (unsigned)low_stack, helper_stack);
    }
    ESP_LOGI(TAG, "%s", line);
}

static void log_memory(const char *what)
{
    ESP_LOGI(TAG, "mem %s: int=%u int_min=%u psram=%u", what,
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
}

static double ms(uint64_t sum_us, uint32_t count)
{
    return count != 0 ? (double)sum_us / (double)count / 1000.0 : 0.0;
}

static bool s_window_parallel = true;

static void organism_window(const char *scene, bool touch, uint32_t window_ms)
{
    organism_bench_stats_t st;
    organism_bench_take_stats(&st);
    cpu_begin();
    bench_sleep(window_ms);
    organism_bench_take_stats(&st);
    cpu_end(scene);

    const double fps = st.period_us != 0
                           ? (double)st.periods * 1000000.0 / (double)st.period_us
                           : 0.0;
    const double step = ms(st.step_us, st.frames);
    const double trail = ms(st.trail_us, st.frames);
    ESP_LOGI(TAG,
             "scene=%s touch=%d par=%d fps=%.1f frames=%u period_ms=%.1f/%.1f "
             "step_ms=%.1f/%.1f trail_ms=%.1f draw_ms=%.1f controls_ms=%.2f "
             "copy_ms=0.0 flush_ms=%.1f/%.1f audio_ms=%.2f errors=%u "
             "lines_ms=%.1f w0_bands=%.1f over20=%u",
             scene, touch ? 1 : 0, s_window_parallel ? 1 : 0, fps,
             (unsigned)st.frames,
             ms(st.period_us, st.periods), (double)st.period_max_us / 1000.0,
             step, (double)st.step_max_us / 1000.0, trail, step - trail,
             ms(st.controls_us, st.frames), ms(st.flush_us, st.frames),
             (double)st.flush_max_us / 1000.0, ms(st.audio_us, st.frames),
             (unsigned)st.errors, ms(st.lines_us, st.frames),
             st.frames ? (double)st.jobs / st.frames : 0.0,
             (unsigned)st.periods_missed);
}

static void lvgl_window(const char *page, uint32_t window_ms,
                        void (*tick)(uint32_t elapsed_ms))
{
    bench_lvgl_stats_t st;
    lvgl_take(&st);
    cpu_begin();
    const int64_t start_us = esp_timer_get_time();
    uint32_t adapter_sum = 0;
    uint32_t adapter_max = 0;
    uint32_t adapter_n = 0;
    uint32_t elapsed_ms = 0;
    uint32_t iteration = 0;
    while (elapsed_ms < window_ms) {
        if (tick != NULL) {
            tick(elapsed_ms);
        }
        vTaskDelay(pdMS_TO_TICKS(40));
        elapsed_ms = (uint32_t)((esp_timer_get_time() - start_us) / 1000);
        if (++iteration % 12u == 0u) { /* about every 0.5 s */
            const uint32_t fps = s_adapter_fps;
            adapter_sum += fps;
            adapter_n++;
            if (fps > adapter_max) {
                adapter_max = fps;
            }
        }
    }
    lvgl_take(&st);
    cpu_end(page);
    const double seconds = (double)(esp_timer_get_time() - start_us) / 1000000.0;
    const double render = ms(st.render_us, st.frames);
    const double flush = ms(st.flush_us, st.frames);
    ESP_LOGI(TAG,
             "lvgl page=%s fps=%.1f frames=%u render_ms=%.1f/%.1f "
             "(draw=%.1f flush=%.1f) inv_kpx_per_frame=%.1f inv_per_frame=%.1f "
             "adapter_fps=%.1f/%u",
             page, (double)st.frames / seconds, (unsigned)st.frames, render,
             (double)st.render_max_us / 1000.0, render - flush, flush,
             st.frames ? (double)st.inv_px / 1000.0 / st.frames : 0.0,
             st.frames ? (double)st.inv_count / st.frames : 0.0,
             adapter_n ? (double)adapter_sum / adapter_n : 0.0,
             (unsigned)adapter_max);
}

static bool send_event(tuner_bench_obj_t which, lv_event_code_t code)
{
    const int64_t start = esp_timer_get_time();
    s_req_result = 0;
    s_req_code = (int)code;
    s_req_obj = (int)which;
    while (s_req_result == 0 && esp_timer_get_time() - start < 10000000) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    const int result = s_req_result;
    ESP_LOGI(TAG, "event %d -> obj %d: %s after %u ms", (int)code, (int)which,
             result == 1 ? "sent" : (result == 2 ? "no object" : "TIMEOUT"),
             (unsigned)((esp_timer_get_time() - start) / 1000));
    return result == 1;
}

/* Drags the tone frequency slider 40 -> 1200 -> 40 Hz every 4 s. */
static void tone_drag_tick(uint32_t elapsed_ms)
{
    const uint32_t phase = elapsed_ms % 4000u;
    const uint32_t up = phase < 2000u ? phase : 4000u - phase;
    s_req_slider_hz = 40 + (int)(up * (1200u - 40u) / 2000u);
}

/* ---- PSRAM bandwidth micro-bench (full 1024x600 RGB565 frames) ---- */

#define MEM_PIXELS (1024u * 600u)
#define MEM_BYTES (MEM_PIXELS * 2u)
#define MEM_REPEAT 5

typedef void (*mem_kernel_t)(uint16_t *dst, const uint16_t *src, size_t begin,
                             size_t end);

static uint16_t s_lut_a[32];
static uint16_t s_lut_b[64];
static uint16_t s_lut_c[32];
static volatile uint32_t s_mem_sink;

static void k_write32(uint16_t *dst, const uint16_t *src, size_t begin, size_t end)
{
    (void)src;
    uint32_t *d = (uint32_t *)dst;
    for (size_t i = begin / 2; i < end / 2; i++) {
        d[i] = 0x10821082u;
    }
}

static void k_read32(uint16_t *dst, const uint16_t *src, size_t begin, size_t end)
{
    (void)dst;
    const uint32_t *s32 = (const uint32_t *)src;
    uint32_t sum = 0;
    for (size_t i = begin / 2; i < end / 2; i++) {
        sum += s32[i];
    }
    s_mem_sink += sum;
}

static void k_fade32(uint16_t *dst, const uint16_t *src, size_t begin, size_t end)
{
    const uint32_t *s32 = (const uint32_t *)src;
    uint32_t *d32 = (uint32_t *)dst;
    for (size_t i = begin / 2; i < end / 2; i++) {
        d32[i] = (s32[i] >> 1) & 0x7BEF7BEFu;
    }
}

static void k_lut(uint16_t *dst, const uint16_t *src, size_t begin, size_t end)
{
    const uint32_t *s32 = (const uint32_t *)src;
    uint32_t *d32 = (uint32_t *)dst;
    for (size_t i = begin / 2; i < end / 2; i++) {
        uint32_t p = s32[i];
        uint32_t lo = (uint32_t)s_lut_a[(p >> 11) & 31u] + s_lut_b[(p >> 5) & 63u] +
                      s_lut_c[p & 31u];
        uint32_t hi = (uint32_t)s_lut_a[(p >> 27) & 31u] + s_lut_b[(p >> 21) & 63u] +
                      s_lut_c[(p >> 16) & 31u];
        d32[i] = lo | (hi << 16);
    }
}

typedef struct {
    mem_kernel_t kernel;
    uint16_t *dst;
    const uint16_t *src;
    size_t begin;
    size_t end;
    TaskHandle_t caller;
} mem_job_t;

static mem_job_t s_mem_job;
static TaskHandle_t s_mem_helper;

static void mem_helper_task(void *arg)
{
    (void)arg;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        if (s_mem_job.kernel == NULL) {
            break;
        }
        s_mem_job.kernel(s_mem_job.dst, s_mem_job.src, s_mem_job.begin, s_mem_job.end);
        xTaskNotifyGive(s_mem_job.caller);
    }
    xTaskNotifyGive(s_mem_job.caller);
    vTaskDelete(NULL);
}

static void mem_case(const char *name, mem_kernel_t kernel, uint16_t *dst,
                     const uint16_t *src, bool dual)
{
    uint64_t total = 0;
    uint32_t best = UINT32_MAX;
    for (int r = 0; r < MEM_REPEAT; r++) {
        const int64_t t0 = esp_timer_get_time();
        if (dual) {
            s_mem_job = (mem_job_t){ kernel, dst, src, 0, MEM_PIXELS / 2,
                                     xTaskGetCurrentTaskHandle() };
            xTaskNotifyGive(s_mem_helper);
            kernel(dst, src, MEM_PIXELS / 2, MEM_PIXELS);
            ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        } else {
            kernel(dst, src, 0, MEM_PIXELS);
        }
        const uint32_t elapsed = (uint32_t)(esp_timer_get_time() - t0);
        total += elapsed;
        if (elapsed < best) {
            best = elapsed;
        }
        vTaskDelay(1);
    }
    ESP_LOGI(TAG, "mem %-10s %s avg=%.2f ms best=%.2f ms", name,
             dual ? "2core" : "1core", (double)total / MEM_REPEAT / 1000.0,
             (double)best / 1000.0);
}

/* Runs on core 1 (the organism core) with a helper on core 0. */
static void mem_bench_task(void *arg)
{
    TaskHandle_t parent = (TaskHandle_t)arg;
    uint16_t *a = heap_caps_aligned_alloc(128, MEM_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    uint16_t *b = heap_caps_aligned_alloc(128, MEM_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (a != NULL && b != NULL &&
        xTaskCreatePinnedToCore(mem_helper_task, "mem_helper", 3072, NULL, 3,
                                &s_mem_helper, 0) == pdPASS) {
        for (int i = 0; i < 32; i++) {
            s_lut_a[i] = (uint16_t)((i * 60 / 100) << 11);
            s_lut_c[i] = (uint16_t)(i * 60 / 100);
        }
        for (int i = 0; i < 64; i++) {
            s_lut_b[i] = (uint16_t)((i * 60 / 100) << 5);
        }
        memset(a, 0x5A, MEM_BYTES);
        const int64_t t0 = esp_timer_get_time();
        memset(b, 0, MEM_BYTES);
        ESP_LOGI(TAG, "mem memset     1core %.2f ms",
                 (double)(esp_timer_get_time() - t0) / 1000.0);
        const int64_t t1 = esp_timer_get_time();
        memcpy(b, a, MEM_BYTES);
        ESP_LOGI(TAG, "mem memcpy     1core %.2f ms",
                 (double)(esp_timer_get_time() - t1) / 1000.0);
        for (int dual = 0; dual < 2; dual++) {
            mem_case("write32", k_write32, b, a, dual != 0);
            mem_case("read32", k_read32, b, a, dual != 0);
            mem_case("fade32", k_fade32, b, a, dual != 0);
            mem_case("lut-trail", k_lut, b, a, dual != 0);
        }
        s_mem_job.kernel = NULL;
        s_mem_job.caller = xTaskGetCurrentTaskHandle();
        xTaskNotifyGive(s_mem_helper);
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    } else {
        ESP_LOGW(TAG, "mem bench: allocation failed");
    }
    heap_caps_free(a);
    heap_caps_free(b);
    xTaskNotifyGive(parent);
    vTaskDelete(NULL);
}

static void mem_bench(void)
{
    if (xTaskCreatePinnedToCore(mem_bench_task, "mem_bench", 4096,
                                xTaskGetCurrentTaskHandle(), 4, NULL, 1) == pdPASS) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    }
}

/* Through the app manager's own LVGL timer, so a busy page holding the
 * display lock cannot stall the bench. */
static void switch_app(const char *id)
{
    const int64_t start = esp_timer_get_time();
    esp_err_t err = app_manager_request(id);
    while (err == ESP_OK && strcmp(app_manager_current(), id) != 0) {
        if (esp_timer_get_time() - start > 10000000) {
            err = ESP_ERR_TIMEOUT;
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(5));
    }
    ESP_LOGI(TAG, "switch %s: %s in %u ms", id, esp_err_to_name(err),
             (unsigned)((esp_timer_get_time() - start) / 1000));
}

static void bench_task(void *arg)
{
    (void)arg;

    const int64_t wait_start = esp_timer_get_time();
    while (ha_client_state() != HA_CONNECTED &&
           esp_timer_get_time() - wait_start < (int64_t)BENCH_HA_WAIT_MS * 1000) {
        vTaskDelay(pdMS_TO_TICKS(250)); /* waiting for HA */
    }
    ESP_LOGI(TAG, "start: ha=%s after %u ms",
             ha_client_state() == HA_CONNECTED ? "connected" : "NOT connected",
             (unsigned)((esp_timer_get_time() - wait_start) / 1000));
    bench_sleep(3000);
    log_memory("start");
    mem_bench();

    /* 1. Every scene, synthetic loud audio: 4 s untouched, 4 s touched. */
    organism_bench_set_synthetic(true, false);
    switch_app("organism");
    bench_sleep(500);
    for (int scene = 0; scene < ORGANISM_VISUAL_COUNT; scene++) {
        organism_bench_set_synthetic(true, false);
        organism_bench_select(scene);
        organism_bench_set_parallel(false); /* one core, for comparison */
        bench_sleep(300);
        s_window_parallel = false;
        organism_window(organism_bench_scene_name(scene), false,
                        BENCH_SCENE_HALF_MS / 2);
        organism_bench_set_parallel(true);
        s_window_parallel = true;
        bench_sleep(100);
        organism_window(organism_bench_scene_name(scene), false,
                        BENCH_SCENE_HALF_MS);
        organism_bench_set_synthetic(true, true);
        organism_window(organism_bench_scene_name(scene), true,
                        BENCH_SCENE_HALF_MS);
    }
    organism_bench_set_synthetic(true, false);
    log_memory("scenes");

    /* 1b. 60 fps probe: the lightest sound scenes with a 16 ms cap (the
     * content runs fast; only whether frames make each refresh counts). */
    static const int probe[] = {
        ORGANISM_VISUAL_SPECTROGRAM, ORGANISM_VISUAL_SPECTRA,
        ORGANISM_VISUAL_CYMATICS,
    };
    s_window_parallel = true;
    organism_bench_set_parallel(true);
    for (size_t i = 0; i < sizeof(probe) / sizeof(probe[0]); i++) {
        char name[32];
        snprintf(name, sizeof(name), "%s@16ms",
                 organism_bench_scene_name(probe[i]));
        organism_bench_set_synthetic(true, false);
        organism_bench_select(probe[i]);
        organism_bench_set_frame_ms(16);
        bench_sleep(300);
        organism_window(name, false, BENCH_SCENE_HALF_MS);
        organism_bench_set_synthetic(true, true);
        organism_window(name, true, BENCH_SCENE_HALF_MS);
    }
    organism_bench_set_frame_ms(0);
    organism_bench_set_synthetic(true, false);

    /* 2. Mount/unmount loop on heavy scenes (exercises the stop path). */
    static const int heavy[] = {
        ORGANISM_VISUAL_CYMATICS, ORGANISM_VISUAL_SPECTROGRAM_3D,
        ORGANISM_VISUAL_VECTORSCOPE, ORGANISM_VISUAL_DRIFT,
        ORGANISM_VISUAL_SPECTROGRAM,
    };
    for (int cycle = 0; cycle < BENCH_MOUNT_CYCLES; cycle++) {
        switch_app("launcher");
        bench_sleep(600);
        switch_app("organism");
        organism_bench_select(heavy[cycle % (int)(sizeof(heavy) / sizeof(heavy[0]))]);
        bench_sleep(1500);
        ESP_LOGI(TAG, "mount cycle %d/%d int=%u int_min=%u psram=%u", cycle + 1,
                 BENCH_MOUNT_CYCLES,
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                 (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL),
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    }
    organism_bench_set_synthetic(false, false);
    switch_app("launcher");
    bench_sleep(1000);
    log_memory("mount loop");

    /* 3. Tuner waveform page: quiet room, then with the tone generator as
     * the signal (the microphones pick it up). The signal window is short
     * because the unmodified build starves IDLE1 with a loud signal on this
     * page (task watchdog after 5 s); the soak at the end checks that. */
    switch_app("tuner");
    bench_sleep(500);
    lvgl_window("tuner-quiet", BENCH_PAGE_MS / 2, NULL);
    send_event(TUNER_BENCH_TONE_PLAY, LV_EVENT_CLICKED);
    bench_sleep(300);
    lvgl_window("tuner-signal", 3000, NULL);
    /* Where the page's render time goes (same signal). */
    static const char *const variant_names[] = {
        "tuner-signal-nowave", "tuner-signal-squarecaps", "tuner-signal-64pts",
    };
    for (int v = 1; v <= 3; v++) {
        tuner_bench_set_variant(v);
        bench_sleep(300);
        lvgl_window(variant_names[v - 1], 2500, NULL);
    }
    tuner_bench_set_variant(0);
    send_event(TUNER_BENCH_TONE_PLAY, LV_EVENT_CLICKED);
    bench_sleep(1500);

    /* 4. Tone generator page, tone on, while the frequency slider is dragged. */
    send_event(TUNER_BENCH_TAB_TONE, LV_EVENT_CLICKED);
    bench_sleep(500);
    send_event(TUNER_BENCH_TONE_PLAY, LV_EVENT_CLICKED);
    s_drag_changes = 0;
    s_drag_redraws = 0;
    s_dragging = true;
    lvgl_window("tone", BENCH_PAGE_MS, tone_drag_tick);
    s_dragging = false;
    ESP_LOGI(TAG, "tone drag: slider changes=%u preview changed after %u",
             (unsigned)s_drag_changes, (unsigned)s_drag_redraws);
    /* The preview's cycle count must follow the slider. */
    static const int preview_hz[] = { 40, 110, 440, 1200 };
    for (size_t i = 0; i < sizeof(preview_hz) / sizeof(preview_hz[0]); i++) {
        s_preview_hz = -1;
        s_req_slider_hz = preview_hz[i];
        for (int wait = 0; wait < 50 && s_preview_hz != preview_hz[i]; wait++) {
            bench_sleep(20);
        }
        ESP_LOGI(TAG, "tone preview: hz=%d points=%d cycles=%d", s_preview_hz,
                 s_preview_points, s_preview_cycles);
    }
    send_event(TUNER_BENCH_TONE_PLAY, LV_EVENT_CLICKED);
    bench_sleep(300);
    switch_app("launcher");
    bench_sleep(1000);

    /* 5. Idle launcher for reference. */
    lvgl_window("launcher-idle", BENCH_PAGE_MS / 2, NULL);
    log_memory("pages");

    /* 6. Soak: tuner page with signal for 12 s (watchdog check). */
    switch_app("tuner");
    bench_sleep(500);
    send_event(TUNER_BENCH_TONE_PLAY, LV_EVENT_CLICKED);
    lvgl_window("tuner-signal-soak", 12000, NULL);
    send_event(TUNER_BENCH_TONE_PLAY, LV_EVENT_CLICKED);
    bench_sleep(300);
    switch_app("launcher");
    bench_sleep(1000);
    log_memory("done");
    ESP_LOGI(TAG, "done");
    vTaskDelete(NULL);
}

void bench_start(lv_display_t *disp)
{
    s_disp = disp;
    if (bsp_display_lock(-1)) {
        lv_display_add_event_cb(disp, display_event_cb, LV_EVENT_ALL, NULL);
        lv_timer_create(bench_lv_timer_cb, 500, NULL);
        bsp_display_unlock();
    }
    BaseType_t ok = xTaskCreatePinnedToCore(bench_task, "bench", BENCH_TASK_STACK,
                                            NULL, BENCH_TASK_PRIORITY, NULL,
                                            BENCH_TASK_CORE);
    ESP_LOGI(TAG, "bench build: task %s", ok == pdPASS ? "started" : "FAILED");
}
