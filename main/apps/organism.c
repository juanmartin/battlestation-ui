#include "apps.h"

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "audio_analysis.h"
#include "audio_format.h"
#include "audio_service.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_lv_adapter.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "organism_engine.h"
#include "sdkconfig.h"
#include "settings.h"
#include "ui_theme.h"

#ifdef ORGANISM_BENCH
#include "bench.h"
#include "organism_prof.h"
#endif

static const char *TAG = "organism";

#define ORGANISM_WIDTH 1024
#define ORGANISM_HEIGHT 600
#define ORGANISM_PARTICLES 4096
#define ORGANISM_TASK_CORE 1
#define ORGANISM_TASK_PRIORITY 4
#define ORGANISM_TASK_STACK 12288
#define ORGANISM_FRAME_MS 33
/* Time-based scenes (organism_visual_time_based) follow the 60.4 Hz panel;
 * a frame that misses a refresh advances them by two ticks instead. */
#define ORGANISM_FAST_FRAME_MS 16
#define ORGANISM_HALF_TICK_US 16667
#define ORGANISM_CAPTURE_FRAMES (AUDIO_FRAME_SAMPLES * 4u)
#define ORGANISM_INPUT_PERIOD_MS 16
#define ORGANISM_LOG_INTERVAL_US 5000000
#define ORGANISM_TASK_STOP_TIMEOUT_MS 2000
/* Second core for the row passes. Priority 1: below esp_hosted/SDIO,
 * Wi-Fi, Home Assistant and every other app task on core 0, so it only
 * soaks up idle time there. The engine task never waits on it for work
 * it has not started (see helper_run). */
#define ORGANISM_HELPER_CORE 0
#define ORGANISM_HELPER_PRIORITY 1
#define ORGANISM_HELPER_STACK 4096

#define ORGANISM_BUFFER_BYTES \
    ((size_t)ORGANISM_WIDTH * (size_t)ORGANISM_HEIGHT * sizeof(uint16_t))

#define ORGANISM_DB_MIN (-80.0f)
#define ORGANISM_DB_MAX (-20.0f)
#define ORGANISM_LEVEL_DB_MIN (-50.0f)
#define ORGANISM_LEVEL_DB_MAX (-30.0f)

#if CONFIG_APP_ROTATION_180
#define ORGANISM_ROTATE_180 true
#else
#define ORGANISM_ROTATE_180 false
#endif

/* Matches the app_manager HOME button and its touch hotspot. */
#define ORGANISM_HOME_X 914
#define ORGANISM_HOME_Y 16
#define ORGANISM_HOME_W 78
#define ORGANISM_HOME_H 36
#define ORGANISM_HOME_HOTSPOT_X 900
#define ORGANISM_HOME_HOTSPOT_Y 60

#define HINT_SCALE 2
#define HINT_GLYPH_W 5
#define HINT_GLYPH_H 7
#define HINT_GAP 2
#define HINT_TEXT_H (HINT_GLYPH_H * HINT_SCALE)
#define HINT_CHAR_W (HINT_GLYPH_W * HINT_SCALE + HINT_GAP)

#define MODE_X 16
#define MODE_Y 16
#define MODE_W 132
#define MODE_H 36
#define MODE_STRIDE 140
#define MODE_COMPACT_CURRENT_X 460
#define MODE_COMPACT_CURRENT_W 288
#define PANEL_HEIGHT 264
#define PARAM_LEFT_X 16
#define PARAM_RIGHT_X 424
#define PARAM_LABEL_W 92
#define PARAM_TRACK_OFFSET 100
#define PARAM_TRACK_W 220
#define PARAM_VALUE_OFFSET 328
#define PARAM_VALUE_W 52
#define PARAM_GAIN_Y 164
#define PARAM_SPEED_Y 164
#define PARAM_TRAIL_Y 208
#define PARAM_TRACK_H 16
#define PARAM_HIT_H 36
#define SAVE_X 824
#define SAVE_Y 208
#define SAVE_W 174

#define COLOR_HINT_BG 0x0862u     /* 0x0B0F14 in RGB565 */
#define COLOR_HINT_BORDER 0x269Du /* 0x22D3EE in RGB565 */
#define COLOR_HINT_BORDER_DATA 0xE3DFu     /* 0xE879F9 magenta in RGB565 */
#define COLOR_HINT_BORDER_DATA_DIM 0x518Fu /* muted purple bevel */
#define COLOR_HINT_HIGHLIGHT 0x5AEBu       /* top bevel highlight */
#define COLOR_HINT_TEXT 0xFFFFu

_Static_assert(AUDIO_BAND_COUNT == 16u, "organism maps all 16 audio bands");
_Static_assert(AUDIO_FFT_BINS == ORGANISM_SPECTRUM_BINS * 4u,
               "organism groups four FFT bins per spectrum point");

typedef struct {
    int16_t x;
    int16_t y;
    bool active;
} organism_touch_state_t;

/* Everything the engine task owns while it runs. The task copies it at start
 * and never reads s_engine/s_disp/s_capture, so unmount can clear those
 * without the task dereferencing a stale or NULL global. */
typedef struct {
    organism_engine_t *engine;
    lv_display_t *disp;
    audio_capture_reader_t capture;
    SemaphoreHandle_t exit_sem;
    bool screensaver;
} organism_task_ctx_t;

static lv_display_t *s_disp;
static lv_timer_t *s_input_timer;
static bool s_dummy_enabled;
static bool s_screensaver;
static organism_engine_t *s_engine;
static TaskHandle_t s_task;
static SemaphoreHandle_t s_task_exit;
static audio_capture_reader_t s_capture;
static organism_task_ctx_t s_task_ctx;

/* One job at a time, published by the engine task under lock. */
typedef struct {
    portMUX_TYPE lock;
    TaskHandle_t task;
    SemaphoreHandle_t done;   /* the helper finished a job's last item */
    SemaphoreHandle_t exited; /* the helper task is leaving */
    volatile bool stop;
    volatile bool enabled;    /* bench toggle; true in normal builds */
    uint32_t generation;
    organism_job_fn job;
    void *ctx;
    int count;
    int next;
    int finished;
} organism_helper_t;

static organism_helper_t s_helper = {
    .lock = portMUX_INITIALIZER_UNLOCKED,
    .enabled = true,
};

static portMUX_TYPE s_touch_lock = portMUX_INITIALIZER_UNLOCKED;
static organism_touch_state_t s_touch;
static bool s_touch_pressed;
static bool s_control_gesture;
static bool s_panel;
static bool s_clear_history;
static int s_slider_drag;
static uint8_t s_visual;
static uint32_t s_saved_until_ms;
static organism_params_t s_params;
static int16_t s_wave_l[ORGANISM_WAVE_SAMPLES];
static int16_t s_wave_r[ORGANISM_WAVE_SAMPLES];
static uint16_t s_wave_count;

static const char *const s_visual_names[ORGANISM_VISUAL_COUNT] = {
    "DRIFT", "INK", "RIPPLE", "AURORA", "BLOOM", "SPECTRA",
    "OSCILLO", "SPECTRO", "3D SPEC", "VECTOR", "CYMATIC",
};

#ifdef ORGANISM_BENCH
/* Bench build only: synthetic audio/touch input and per-phase timing. The
 * stats are written by the engine task and taken by the bench task. */
static portMUX_TYPE s_bench_lock = portMUX_INITIALIZER_UNLOCKED;
static organism_bench_stats_t s_bench_stats;
static volatile bool s_bench_audio;
static volatile bool s_bench_touch;
static int64_t s_prof_us[ORGANISM_PROF_PHASES];

int64_t organism_prof_now_us(void)
{
    return esp_timer_get_time();
}

void organism_prof_add(int phase, int64_t elapsed_us)
{
    if (phase >= 0 && phase < ORGANISM_PROF_PHASES) {
        s_prof_us[phase] += elapsed_us;
    }
}

/* sin(t * rate + offset) with the phase wrapped in double precision, so the
 * cost and the values do not drift as the bench runs for minutes. */
static float bench_osc(double t, double rate, float offset)
{
    return sinf((float)fmod(t * rate, 6.283185307179586) + offset);
}

/* Deterministic loud stimulus driven by elapsed time (in 33.3 ms units), so
 * every frame rate sees the same signal per second. */
static void bench_synthetic_audio(organism_audio_t *audio)
{
    const double t = (double)esp_timer_get_time() / 33333.333;
    audio->bass = 0.55f + 0.35f * bench_osc(t, 0.13, 0.0f);
    audio->mid = 0.50f + 0.30f * bench_osc(t, 0.071, 1.3f);
    audio->treble = 0.45f + 0.30f * bench_osc(t, 0.17, 2.1f);
    audio->level = 0.65f + 0.30f * bench_osc(t, 0.043, 0.0f);
    for (int i = 0; i < ORGANISM_AUDIO_BANDS; i++) {
        float wave = 0.55f + 0.40f * bench_osc(t, 0.031 + (double)i * 0.002, (float)i);
        audio->bands[i] = (uint8_t)(wave * 255.0f);
    }
    const float peak = 20.0f + 50.0f * (0.5f + 0.5f * bench_osc(t, 0.02, 0.0f));
    const float ripple = (float)fmod(t * 0.11, 6.283185307179586);
    for (int i = 0; i < ORGANISM_SPECTRUM_BINS; i++) {
        float d = ((float)i - peak) / 18.0f;
        float shape = 0.35f + 0.6f * expf(-d * d) +
                      0.15f * sinf(ripple + (float)i * 0.7f);
        if (shape < 0.0f) {
            shape = 0.0f;
        } else if (shape > 1.0f) {
            shape = 1.0f;
        }
        audio->spectrum[i] = (uint8_t)(shape * 255.0f);
    }
    audio->wave_count = ORGANISM_WAVE_SAMPLES;
    const float sweep = (float)fmod(t * 0.09, 6.283185307179586);
    for (int i = 0; i < ORGANISM_WAVE_SAMPLES; i++) {
        float x = (float)i / (float)ORGANISM_WAVE_SAMPLES;
        audio->wave_l[i] = (int16_t)(18000.0f * sinf(sweep + x * 12.0f));
        audio->wave_r[i] = (int16_t)(15000.0f * sinf(sweep + x * 12.0f + 0.65f));
    }
    audio->dominant_hz = 110.0f * exp2f(3.0f * (0.5f + 0.5f * bench_osc(t, 0.01, 0.0f)));
}

static void bench_synthetic_touch(organism_touch_t *touch)
{
    const float angle = (float)(esp_timer_get_time() % 4000000) *
                        (6.2831853f / 4000000.0f);
    touch->active = true;
    touch->x = (int16_t)(ORGANISM_WIDTH / 2 + (int)(300.0f * cosf(angle)));
    touch->y = (int16_t)(ORGANISM_HEIGHT / 2 + 40 + (int)(180.0f * sinf(angle)));
}

static void bench_record(int64_t period_us, int64_t audio_us, int64_t step_us,
                         int64_t controls_us, int64_t flush_us, bool error)
{
    int64_t trail_us = s_prof_us[ORGANISM_PROF_TRAIL];
    int64_t lines_us = s_prof_us[ORGANISM_PROF_LINES];
    int64_t jobs = s_prof_us[ORGANISM_PROF_JOBS];
    memset(s_prof_us, 0, sizeof(s_prof_us));
    portENTER_CRITICAL(&s_bench_lock);
    organism_bench_stats_t *st = &s_bench_stats;
    st->frames++;
    st->errors += error ? 1u : 0u;
    if (period_us > 0) {
        st->period_us += (uint64_t)period_us;
        st->periods++;
        st->periods_missed += period_us > 20000 ? 1u : 0u;
        if ((uint32_t)period_us > st->period_max_us) {
            st->period_max_us = (uint32_t)period_us;
        }
    }
    st->audio_us += (uint64_t)audio_us;
    st->step_us += (uint64_t)step_us;
    if ((uint32_t)step_us > st->step_max_us) {
        st->step_max_us = (uint32_t)step_us;
    }
    st->trail_us += (uint64_t)trail_us;
    st->lines_us += (uint64_t)lines_us;
    st->jobs += (uint32_t)jobs;
    st->controls_us += (uint64_t)controls_us;
    st->flush_us += (uint64_t)flush_us;
    if ((uint32_t)flush_us > st->flush_max_us) {
        st->flush_max_us = (uint32_t)flush_us;
    }
    portEXIT_CRITICAL(&s_bench_lock);
}

void organism_bench_take_stats(organism_bench_stats_t *out)
{
    portENTER_CRITICAL(&s_bench_lock);
    *out = s_bench_stats;
    memset(&s_bench_stats, 0, sizeof(s_bench_stats));
    portEXIT_CRITICAL(&s_bench_lock);
}

void organism_bench_set_synthetic(bool audio, bool touch)
{
    s_bench_audio = audio;
    s_bench_touch = touch;
}

void organism_bench_set_parallel(bool enabled)
{
    s_helper.enabled = enabled;
}
#endif

static const uint8_t s_font[26][HINT_GLYPH_H] = {
    { 0x0E, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11 }, /* A */
    { 0x1E, 0x11, 0x11, 0x1E, 0x11, 0x11, 0x1E }, /* B */
    { 0x0E, 0x11, 0x10, 0x10, 0x10, 0x11, 0x0E }, /* C */
    { 0x1E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x1E }, /* D */
    { 0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x1F }, /* E */
    { 0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x10 }, /* F */
    { 0x0E, 0x11, 0x10, 0x17, 0x11, 0x11, 0x0F }, /* G */
    { 0x11, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11 }, /* H */
    { 0x0E, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0E }, /* I */
    { 0x07, 0x02, 0x02, 0x02, 0x12, 0x12, 0x0C }, /* J */
    { 0x11, 0x12, 0x14, 0x18, 0x14, 0x12, 0x11 }, /* K */
    { 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x1F }, /* L */
    { 0x11, 0x1B, 0x15, 0x15, 0x11, 0x11, 0x11 }, /* M */
    { 0x11, 0x19, 0x15, 0x13, 0x11, 0x11, 0x11 }, /* N */
    { 0x0E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E }, /* O */
    { 0x1E, 0x11, 0x11, 0x1E, 0x10, 0x10, 0x10 }, /* P */
    { 0x0E, 0x11, 0x11, 0x11, 0x15, 0x12, 0x0D }, /* Q */
    { 0x1E, 0x11, 0x11, 0x1E, 0x14, 0x12, 0x11 }, /* R */
    { 0x0F, 0x10, 0x10, 0x0E, 0x01, 0x01, 0x1E }, /* S */
    { 0x1F, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04 }, /* T */
    { 0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E }, /* U */
    { 0x11, 0x11, 0x11, 0x11, 0x11, 0x0A, 0x04 }, /* V */
    { 0x11, 0x11, 0x11, 0x15, 0x15, 0x15, 0x0A }, /* W */
    { 0x11, 0x11, 0x0A, 0x04, 0x0A, 0x11, 0x11 }, /* X */
    { 0x11, 0x11, 0x0A, 0x04, 0x04, 0x04, 0x04 }, /* Y */
    { 0x1F, 0x01, 0x02, 0x04, 0x08, 0x10, 0x1F }, /* Z */
};

static const uint8_t s_digits[10][HINT_GLYPH_H] = {
    { 0x0E, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0E },
    { 0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E },
    { 0x0E, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1F },
    { 0x1E, 0x01, 0x01, 0x0E, 0x01, 0x01, 0x1E },
    { 0x02, 0x06, 0x0A, 0x12, 0x1F, 0x02, 0x02 },
    { 0x1F, 0x10, 0x10, 0x1E, 0x01, 0x01, 0x1E },
    { 0x0E, 0x10, 0x10, 0x1E, 0x11, 0x11, 0x0E },
    { 0x1F, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08 },
    { 0x0E, 0x11, 0x11, 0x0E, 0x11, 0x11, 0x0E },
    { 0x0E, 0x11, 0x11, 0x0F, 0x01, 0x01, 0x0E },
};

static void *organism_alloc(size_t size)
{
    return heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}

static void organism_free(void *ptr)
{
    heap_caps_free(ptr);
}

static float db_to_unit(float db)
{
    if (!isfinite(db)) {
        return 0.0f;
    }
    float unit = (db - ORGANISM_DB_MIN) / (ORGANISM_DB_MAX - ORGANISM_DB_MIN);
    if (unit <= 0.0f) {
        return 0.0f;
    }
    if (unit >= 1.0f) {
        return 1.0f;
    }
    return unit;
}

static float band_unit(const audio_features_t *features, int first, int last)
{
    float sum = 0.0f;
    for (int i = first; i <= last; i++) {
        sum += features->band_db[i];
    }
    return db_to_unit(sum / (float)(last - first + 1));
}

/* Particle density uses a tighter range than the band visualisation: a
 * shouted word near the board is roughly -30 dBFS, a quiet room -55 dBFS. */
static float level_to_unit(float db)
{
    if (!isfinite(db)) {
        return 0.0f;
    }
    float unit = (db - ORGANISM_LEVEL_DB_MIN) /
                 (ORGANISM_LEVEL_DB_MAX - ORGANISM_LEVEL_DB_MIN);
    if (unit <= 0.0f) {
        return 0.0f;
    }
    if (unit >= 1.0f) {
        return 1.0f;
    }
    return unit;
}

static void append_capture_audio(audio_capture_reader_t capture,
                                 organism_audio_t *audio)
{
    int16_t block[ORGANISM_CAPTURE_FRAMES * AUDIO_CHANNELS];
    size_t frames = 0;
    if (capture != NULL) {
        esp_err_t err = audio_service_capture_read(
            capture, block, ORGANISM_CAPTURE_FRAMES, 0, &frames);
        if (err != ESP_OK && err != ESP_ERR_TIMEOUT) {
            frames = 0;
        }
    }

    size_t append = frames > ORGANISM_WAVE_SAMPLES ? ORGANISM_WAVE_SAMPLES : frames;
    if (append > 0) {
        size_t offset = frames - append;
        memmove(s_wave_l, s_wave_l + append,
                (ORGANISM_WAVE_SAMPLES - append) * sizeof(*s_wave_l));
        memmove(s_wave_r, s_wave_r + append,
                (ORGANISM_WAVE_SAMPLES - append) * sizeof(*s_wave_r));
        for (size_t i = 0; i < append; i++) {
            size_t dst = ORGANISM_WAVE_SAMPLES - append + i;
            size_t src = (offset + i) * AUDIO_CHANNELS;
            s_wave_l[dst] = block[src];
            s_wave_r[dst] = block[src + 1];
        }
        s_wave_count = (uint16_t)(s_wave_count + append > ORGANISM_WAVE_SAMPLES
                                      ? ORGANISM_WAVE_SAMPLES
                                      : s_wave_count + append);
    }

    audio->wave_count = s_wave_count;
    size_t start = ORGANISM_WAVE_SAMPLES - s_wave_count;
    memcpy(audio->wave_l, s_wave_l + start,
           (size_t)s_wave_count * sizeof(*audio->wave_l));
    memcpy(audio->wave_r, s_wave_r + start,
           (size_t)s_wave_count * sizeof(*audio->wave_r));
}

static bool point_hit(const lv_point_t *point, int x, int y, int w, int h)
{
    return point->x >= x && point->x < x + w && point->y >= y &&
           point->y < y + h;
}

static int panel_scene_at(const lv_point_t *point)
{
    for (int i = 0; i < ORGANISM_VISUAL_COUNT; i++) {
        int x = MODE_X + (i % 6) * MODE_STRIDE;
        int y = 64 + (i / 6) * 44;
        if (point_hit(point, x, y, MODE_W, MODE_H)) {
            return i;
        }
    }
    return -1;
}

static void select_visual(int visual)
{
    portENTER_CRITICAL(&s_touch_lock);
    s_visual = (uint8_t)visual;
    s_saved_until_ms = 0;
    portEXIT_CRITICAL(&s_touch_lock);
    ESP_LOGI(TAG, "scene: %s", s_visual_names[visual]);
}

static void cycle_visual(int delta)
{
    int visual;
    portENTER_CRITICAL(&s_touch_lock);
    visual = ((int)s_visual + delta + ORGANISM_VISUAL_COUNT) %
             ORGANISM_VISUAL_COUNT;
    portEXIT_CRITICAL(&s_touch_lock);
    select_visual(visual);
}

#ifdef ORGANISM_BENCH
void organism_bench_select(int visual)
{
    if (visual >= 0 && visual < ORGANISM_VISUAL_COUNT) {
        select_visual(visual);
    }
}

const char *organism_bench_scene_name(int visual)
{
    return visual >= 0 && visual < ORGANISM_VISUAL_COUNT ? s_visual_names[visual] : "?";
}
#endif

static int panel_slider_at(const lv_point_t *point)
{
    if (point->y >= PARAM_GAIN_Y && point->y < PARAM_GAIN_Y + PARAM_HIT_H &&
        point->x >= PARAM_LEFT_X + PARAM_TRACK_OFFSET - 8 &&
        point->x < PARAM_LEFT_X + PARAM_TRACK_OFFSET + PARAM_TRACK_W + 8) {
        return 0;
    }
    if (point->y >= PARAM_SPEED_Y && point->y < PARAM_SPEED_Y + PARAM_HIT_H &&
        point->x >= PARAM_RIGHT_X + PARAM_TRACK_OFFSET - 8 &&
        point->x < PARAM_RIGHT_X + PARAM_TRACK_OFFSET + PARAM_TRACK_W + 8) {
        return 1;
    }
    if (point->y >= PARAM_TRAIL_Y && point->y < PARAM_TRAIL_Y + PARAM_HIT_H &&
        point->x >= PARAM_LEFT_X + PARAM_TRACK_OFFSET - 8 &&
        point->x < PARAM_LEFT_X + PARAM_TRACK_OFFSET + PARAM_TRACK_W + 8) {
        return 2;
    }
    return -1;
}

static void adjust_slider(int slider, int x)
{
    if (slider < 0 || slider > 2) {
        return;
    }
    int group_x = slider == 1 ? PARAM_RIGHT_X : PARAM_LEFT_X;
    int offset = x - group_x - PARAM_TRACK_OFFSET;
    if (offset < 0) {
        offset = 0;
    } else if (offset > PARAM_TRACK_W - 1) {
        offset = PARAM_TRACK_W - 1;
    }
    int low = slider == 0 ? 25 : (slider == 1 ? 10 : 0);
    int high = slider == 0 ? 400 : (slider == 1 ? 200 : 95);
    int value = low + (high - low) * offset / (PARAM_TRACK_W - 1);

    portENTER_CRITICAL(&s_touch_lock);
    if (slider == 0) {
        s_params.gain = value;
    } else if (slider == 1) {
        s_params.speed = value;
    } else {
        s_params.trail = value;
    }
    s_saved_until_ms = 0;
    portEXIT_CRITICAL(&s_touch_lock);
}

static void save_visual_params(void)
{
    const app_settings_t *current = settings_get();
    if (current == NULL) {
        ESP_LOGW(TAG, "settings unavailable; Organism changes are not saved");
        return;
    }
    app_settings_t updated = *current;
    portENTER_CRITICAL(&s_touch_lock);
    updated.organism_visual = s_visual;
    updated.organism_gain = s_params.gain;
    updated.organism_speed = s_params.speed;
    updated.organism_trail = s_params.trail;
    portEXIT_CRITICAL(&s_touch_lock);

    esp_err_t err = settings_update(&updated);
    if (err == ESP_OK) {
        err = settings_save();
    }
    if (err == ESP_OK) {
        portENTER_CRITICAL(&s_touch_lock);
        s_saved_until_ms = (uint32_t)(esp_timer_get_time() / 1000) + 2000u;
        portEXIT_CRITICAL(&s_touch_lock);
        ESP_LOGI(TAG, "saved scene=%d gain=%d speed=%d trail=%d",
                 updated.organism_visual, updated.organism_gain,
                 updated.organism_speed, updated.organism_trail);
    } else {
        ESP_LOGE(TAG, "could not save Organism settings: %s", esp_err_to_name(err));
    }
}

static void input_timer_cb(lv_timer_t *timer)
{
    (void)timer;

    lv_indev_t *indev = NULL;
    for (indev = lv_indev_get_next(NULL); indev != NULL;
         indev = lv_indev_get_next(indev)) {
        if (lv_indev_get_type(indev) == LV_INDEV_TYPE_POINTER) {
            break;
        }
    }
    if (indev == NULL) {
        return;
    }

    lv_point_t point = { 0, 0 };
    lv_indev_get_point(indev, &point);
    const bool raw_pressed =
        lv_indev_get_state(indev) == LV_INDEV_STATE_PRESSED;
    const bool was_pressed = s_touch_pressed;
    s_touch_pressed = raw_pressed;

    if (s_screensaver) {
        if (raw_pressed != was_pressed) {
            app_manager_idle_touch(raw_pressed);
        }
        portENTER_CRITICAL(&s_touch_lock);
        s_touch.active = false;
        portEXIT_CRITICAL(&s_touch_lock);
        return;
    }

    if (!raw_pressed) {
        s_control_gesture = false;
        s_slider_drag = -1;
    } else if (!was_pressed) {
        s_control_gesture = true;
        if (point.x > ORGANISM_HOME_HOTSPOT_X &&
            point.y < ORGANISM_HOME_HOTSPOT_Y) {
            app_manager_request("launcher");
        } else if (point_hit(&point, MODE_X, MODE_Y, MODE_W, MODE_H)) {
            portENTER_CRITICAL(&s_touch_lock);
            s_panel = !s_panel;
            s_clear_history = true;
            portEXIT_CRITICAL(&s_touch_lock);
        } else if (s_panel) {
            int scene = panel_scene_at(&point);
            int slider = panel_slider_at(&point);
            if (scene >= 0) {
                select_visual(scene);
            } else if (point_hit(&point, SAVE_X, SAVE_Y, SAVE_W, MODE_H)) {
                save_visual_params();
            } else if (slider >= 0) {
                s_slider_drag = slider;
                adjust_slider(slider, point.x);
            } else if (point.y >= PANEL_HEIGHT) {
                portENTER_CRITICAL(&s_touch_lock);
                s_panel = false;
                s_clear_history = true;
                portEXIT_CRITICAL(&s_touch_lock);
            }
        } else if (point.y < ORGANISM_HOME_HOTSPOT_Y) {
            if (point_hit(&point, MODE_X + MODE_STRIDE, MODE_Y,
                          MODE_W, MODE_H)) {
                cycle_visual(-1);
            } else if (point_hit(&point, MODE_X + MODE_STRIDE * 2, MODE_Y,
                                 MODE_W, MODE_H)) {
                cycle_visual(1);
            }
        } else {
            s_control_gesture = false;
        }
    } else if (s_panel && s_slider_drag >= 0) {
        adjust_slider(s_slider_drag, point.x);
    }

    const bool pressed = raw_pressed && !s_control_gesture;
    if (pressed && !was_pressed) {
        ESP_LOGI(TAG, "touch down %d,%d scene=%s", (int)point.x, (int)point.y,
                 s_visual_names[s_visual]);
    }

    portENTER_CRITICAL(&s_touch_lock);
    if (pressed) {
        s_touch.x = (int16_t)point.x;
        s_touch.y = (int16_t)point.y;
    }
    s_touch.active = pressed;
    portEXIT_CRITICAL(&s_touch_lock);
}

/*
 * The adapter normally rotates LVGL's logical output into the panel
 * framebuffer. Dummy draw bypasses that step, so the application must write
 * the physical buffer itself. The panel runs at 180 degrees on this board.
 */
static inline void hint_put(uint16_t *dst, int x, int y, uint16_t color)
{
    if (x < 0 || x >= ORGANISM_WIDTH || y < 0 || y >= ORGANISM_HEIGHT) {
        return;
    }
#if CONFIG_APP_ROTATION_180
    dst[(size_t)(ORGANISM_HEIGHT - 1 - y) * ORGANISM_WIDTH +
        (size_t)(ORGANISM_WIDTH - 1 - x)] = color;
#else
    dst[(size_t)y * ORGANISM_WIDTH + (size_t)x] = color;
#endif
}

static void hint_fill(uint16_t *dst, int x, int y, int w, int h, uint16_t color)
{
    for (int row = 0; row < h; row++) {
        for (int col = 0; col < w; col++) {
            hint_put(dst, x + col, y + row, color);
        }
    }
}

static void draw_text(uint16_t *dst, const char *text, int x, int y,
                      int width, uint16_t color)
{
    int length = (int)strlen(text);
    int text_width = length * HINT_CHAR_W - HINT_GAP;
    int text_x = x + (width - text_width) / 2;
    int text_y = y + (MODE_H - HINT_TEXT_H) / 2;

    for (int glyph = 0; glyph < length; glyph++) {
        const uint8_t *bitmap = NULL;
        if (text[glyph] >= 'A' && text[glyph] <= 'Z') {
            bitmap = s_font[text[glyph] - 'A'];
        } else if (text[glyph] >= '0' && text[glyph] <= '9') {
            bitmap = s_digits[text[glyph] - '0'];
        }
        if (bitmap == NULL) {
            continue;
        }
        int glyph_x = text_x + glyph * HINT_CHAR_W;
        for (int row = 0; row < HINT_GLYPH_H; row++) {
            uint8_t bits = bitmap[row];
            for (int col = 0; col < HINT_GLYPH_W; col++) {
                if ((bits & (1u << (HINT_GLYPH_W - 1 - col))) != 0) {
                    hint_fill(dst, glyph_x + col * HINT_SCALE,
                              text_y + row * HINT_SCALE,
                              HINT_SCALE, HINT_SCALE, color);
                }
            }
        }
    }
}

static void draw_badge(uint16_t *dst, const char *text, int x, int y,
                       int width, bool selected, bool data_scene)
{
    uint16_t border;
    if (selected) {
        border = data_scene ? COLOR_HINT_BORDER_DATA : COLOR_HINT_BORDER;
    } else if (data_scene) {
        border = COLOR_HINT_BORDER_DATA_DIM;
    } else {
        border = 0x3186u;
    }
    uint16_t foreground = selected ? COLOR_HINT_TEXT : 0x9CF3u;

    /* 2 px bevel: paint the border without the four corner pixels, then the
     * dark interior and a subtle top highlight line. */
    hint_fill(dst, x + 1, y, width - 2, 2, border);
    hint_fill(dst, x + 1, y + MODE_H - 2, width - 2, 2, border);
    hint_fill(dst, x, y + 1, 2, MODE_H - 2, border);
    hint_fill(dst, x + width - 2, y + 1, 2, MODE_H - 2, border);
    hint_fill(dst, x + 1, y + 1, width - 2, MODE_H - 2, COLOR_HINT_BG);
    hint_fill(dst, x + 2, y + 2, width - 4, 1, COLOR_HINT_HIGHLIGHT);
    draw_text(dst, text, x, y, width, foreground);
}

static bool data_scene_index(int visual)
{
    return visual >= 6;
}

static void draw_slider(uint16_t *dst, const char *label, int value,
                        int low, int high, int group_x, int y)
{
    char value_text[12];
    snprintf(value_text, sizeof(value_text), "%d", value);
    draw_text(dst, label, group_x, y, PARAM_LABEL_W, COLOR_HINT_TEXT);
    draw_text(dst, value_text, group_x + PARAM_VALUE_OFFSET, y,
              PARAM_VALUE_W, COLOR_HINT_TEXT);

    int x = group_x + PARAM_TRACK_OFFSET;
    int track_y = y + (PARAM_HIT_H - PARAM_TRACK_H) / 2;
    int filled = (value - low) * PARAM_TRACK_W / (high - low + 1);
    hint_fill(dst, x - 1, track_y - 1, PARAM_TRACK_W + 2,
              PARAM_TRACK_H + 2, 0x3186u);
    hint_fill(dst, x, track_y, PARAM_TRACK_W, PARAM_TRACK_H, 0x0841u);
    if (filled > 0) {
        hint_fill(dst, x, track_y, filled, PARAM_TRACK_H, COLOR_HINT_BORDER);
    }
    int thumb_x = x + filled - 3;
    if (thumb_x < x - 3) {
        thumb_x = x - 3;
    } else if (thumb_x > x + PARAM_TRACK_W - 3) {
        thumb_x = x + PARAM_TRACK_W - 3;
    }
    hint_fill(dst, thumb_x, track_y - 3, 6, PARAM_TRACK_H + 6,
              COLOR_HINT_TEXT);
}

static void draw_controls(uint16_t *dst, organism_visual_t visual,
                          bool panel, const organism_params_t *params,
                          bool saved)
{
    if (panel) {
        hint_fill(dst, 0, 0, ORGANISM_WIDTH, PANEL_HEIGHT, COLOR_HINT_BG);
        draw_badge(dst, "HIDE", MODE_X, MODE_Y, MODE_W, false, false);
        draw_badge(dst, s_visual_names[visual], MODE_X + MODE_STRIDE, MODE_Y,
                   580, true, data_scene_index((int)visual));
        for (int i = 0; i < ORGANISM_VISUAL_COUNT; i++) {
            draw_badge(dst, s_visual_names[i],
                       MODE_X + (i % 6) * MODE_STRIDE, 64 + (i / 6) * 44,
                       MODE_W, i == (int)visual, data_scene_index(i));
        }
        draw_slider(dst, "GAIN", params->gain, 25, 400,
                    PARAM_LEFT_X, PARAM_GAIN_Y);
        draw_slider(dst, "SPEED", params->speed, 10, 200,
                    PARAM_RIGHT_X, PARAM_SPEED_Y);
        draw_slider(dst, "TRAIL", params->trail, 0, 95,
                    PARAM_LEFT_X, PARAM_TRAIL_Y);
        draw_badge(dst, saved ? "SAVED" : "SAVE", SAVE_X, SAVE_Y,
                   SAVE_W, saved, false);
    } else {
        draw_badge(dst, "PANEL", MODE_X, MODE_Y, MODE_W, false, false);
        draw_badge(dst, "PREV", MODE_X + MODE_STRIDE, MODE_Y, MODE_W, false,
                   false);
        draw_badge(dst, "NEXT", MODE_X + MODE_STRIDE * 2, MODE_Y, MODE_W, false,
                   false);
        draw_badge(dst, s_visual_names[visual], MODE_COMPACT_CURRENT_X, MODE_Y,
                   MODE_COMPACT_CURRENT_W, true, data_scene_index((int)visual));
    }
    draw_badge(dst, "HOME", ORGANISM_HOME_X, ORGANISM_HOME_Y,
               ORGANISM_HOME_W, false, false);
}

_Static_assert(ORGANISM_HOME_Y == MODE_Y && ORGANISM_HOME_H == MODE_H,
               "the HOME badge shares the compact bar's rows");

/* Logical rows draw_controls() writes: the whole panel, or the one bar of
 * badges (HOME included) in compact mode. */
static void controls_rows(bool panel, int *first_row, int *end_row)
{
    *first_row = panel ? 0 : MODE_Y;
    *end_row = panel ? PANEL_HEIGHT : MODE_Y + MODE_H;
}

static void engine_task(void *arg)
{
    const organism_task_ctx_t ctx = *(const organism_task_ctx_t *)arg;
    uint16_t *last = NULL;

    TickType_t last_wake = xTaskGetTickCount();
    TickType_t period = pdMS_TO_TICKS(ORGANISM_FRAME_MS);
    int64_t prev_frame_us = 0;
    uint32_t frames = 0;
    uint32_t interval_frames = 0;
    uint32_t interval_errors = 0;
    uint64_t step_sum = 0;
    uint64_t copy_sum = 0;
    uint64_t flush_sum = 0;
    float last_level = 0.0f;
    organism_visual_t visual = ORGANISM_VISUAL_DRIFT;
    int64_t logged_us = esp_timer_get_time();
    for (;;) {
        if (ulTaskNotifyTake(pdTRUE, 0) > 0) {
            break;
        }

        TickType_t frame_start_ticks = xTaskGetTickCount();
        if (ctx.screensaver && app_manager_idle_display_off()) {
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }
        const int64_t frame_us = esp_timer_get_time();
        const int64_t frame_dt_us = prev_frame_us != 0 ? frame_us - prev_frame_us : 0;
        prev_frame_us = frame_us;
#ifdef ORGANISM_BENCH
        const int64_t bench_start_us = frame_us;
        const int64_t bench_period_us = frame_dt_us;
#endif

        organism_audio_t audio = { 0 };
        audio_features_t features;
        if (audio_analysis_get_features(&features) == ESP_OK) {
            audio.bass = band_unit(&features, 0, 3);
            audio.mid = band_unit(&features, 4, 9);
            audio.treble = band_unit(&features, 10, 15);
            audio.level = level_to_unit(features.levels.dbfs_avg);
            for (int i = 0; i < AUDIO_BAND_COUNT; i++) {
                audio.bands[i] =
                    (uint8_t)(db_to_unit(features.band_db[i]) * 255.0f + 0.5f);
            }
            for (int i = 0; i < ORGANISM_SPECTRUM_BINS; i++) {
                float sum = 0.0f;
                for (int j = 0; j < 4; j++) {
                    sum += features.spectrum_db[i * 4 + j];
                }
                audio.spectrum[i] =
                    (uint8_t)(db_to_unit(sum * 0.25f) * 255.0f + 0.5f);
            }

            int strongest = 1;
            for (int i = 2; i < AUDIO_FFT_BINS; i++) {
                if (features.spectrum_db[i] > features.spectrum_db[strongest]) {
                    strongest = i;
                }
            }
            if (features.spectrum_db[strongest] > -65.0f) {
                float offset = 0.0f;
                if (strongest + 1 < AUDIO_FFT_BINS) {
                    float left = features.spectrum_db[strongest - 1];
                    float center = features.spectrum_db[strongest];
                    float right = features.spectrum_db[strongest + 1];
                    float denominator = left - 2.0f * center + right;
                    if (fabsf(denominator) > 0.0001f) {
                        offset = 0.5f * (left - right) / denominator;
                        offset = fmaxf(-0.5f, fminf(0.5f, offset));
                    }
                }
                audio.dominant_hz = ((float)strongest + offset) * features.bin_hz;
            }
        }
        append_capture_audio(ctx.capture, &audio);
#ifdef ORGANISM_BENCH
        if (s_bench_audio) {
            bench_synthetic_audio(&audio);
        }
#endif
        organism_engine_set_audio(ctx.engine, &audio);
        last_level = audio.level;

        organism_touch_t touch;
        organism_params_t params;
        uint8_t requested_visual;
        bool panel;
        bool clear_history;
        uint32_t saved_until;
        portENTER_CRITICAL(&s_touch_lock);
        touch.x = s_touch.x;
        touch.y = s_touch.y;
        touch.active = s_touch.active;
        requested_visual = s_visual;
        params = s_params;
        panel = s_panel;
        clear_history = s_clear_history;
        s_clear_history = false;
        saved_until = s_saved_until_ms;
        portEXIT_CRITICAL(&s_touch_lock);
#ifdef ORGANISM_BENCH
        if (s_bench_touch) {
            bench_synthetic_touch(&touch);
        }
#endif
        if (requested_visual < ORGANISM_VISUAL_COUNT) {
            organism_engine_set_visual(ctx.engine,
                                       (organism_visual_t)requested_visual);
            visual = (organism_visual_t)requested_visual;
        }
        /* Time-based scenes advance by the real frame time (rounded to
         * 1/60 s); the rest step once per 30 fps frame. */
        const bool time_based = organism_visual_time_based(visual);
        int half_ticks = 2;
        if (time_based && frame_dt_us > 0) {
            half_ticks = (int)((frame_dt_us + ORGANISM_HALF_TICK_US / 2) /
                               ORGANISM_HALF_TICK_US);
        }
        organism_engine_set_half_ticks(ctx.engine, half_ticks);
        period = pdMS_TO_TICKS(time_based ? ORGANISM_FAST_FRAME_MS
                                          : ORGANISM_FRAME_MS);

        organism_engine_set_params(ctx.engine, &params);
        organism_engine_set_touch(ctx.engine, &touch);

        int64_t step_start_us = esp_timer_get_time();
        void *dst = esp_lv_adapter_dummy_draw_get_free_buf(ctx.disp);
        int64_t step_done_us = step_start_us;
        int64_t copy_done_us = step_start_us;
        int64_t flush_done_us = step_start_us;
#ifdef ORGANISM_BENCH
        int64_t bench_engine_done_us = step_start_us;
        bool bench_error = false;
#endif

        if (dst != NULL && dst != last) {
            organism_engine_step_into(ctx.engine, (uint16_t *)dst,
                                      clear_history ? NULL : last);
#ifdef ORGANISM_BENCH
            bench_engine_done_us = esp_timer_get_time();
#endif
            if (!ctx.screensaver) {
                bool saved =
                    saved_until > (uint32_t)(esp_timer_get_time() / 1000);
                draw_controls((uint16_t *)dst, visual, panel, &params, saved);
                int first_row;
                int end_row;
                controls_rows(panel, &first_row, &end_row);
                organism_engine_mark_overlay(ctx.engine, (uint16_t *)dst,
                                             first_row, end_row);
            }
            step_done_us = esp_timer_get_time();
            copy_done_us = step_done_us;

            esp_err_t err = esp_lv_adapter_dummy_draw_flush_buf(ctx.disp, dst);
            flush_done_us = esp_timer_get_time();
            if (err == ESP_OK) {
                last = (uint16_t *)dst;
            } else {
                interval_errors++;
#ifdef ORGANISM_BENCH
                bench_error = true;
#endif
            }
        } else {
            interval_errors++;
#ifdef ORGANISM_BENCH
            bench_error = true;
#endif
        }
#ifdef ORGANISM_BENCH
        bench_record(bench_period_us, step_start_us - bench_start_us,
                     bench_engine_done_us - step_start_us,
                     step_done_us - bench_engine_done_us,
                     flush_done_us - copy_done_us, bench_error);
#endif

        step_sum += (uint64_t)(step_done_us - step_start_us);
        copy_sum += (uint64_t)(copy_done_us - step_done_us);
        flush_sum += (uint64_t)(flush_done_us - copy_done_us);
        frames++;
        interval_frames++;

        int64_t now_us = esp_timer_get_time();
        int64_t elapsed_us = now_us - logged_us;
        if (elapsed_us >= ORGANISM_LOG_INTERVAL_US) {
            const float fps = (float)interval_frames * 1000000.0f /
                              (float)elapsed_us;
            const unsigned step_avg =
                (unsigned)(step_sum / (interval_frames ? interval_frames : 1u));
            const unsigned copy_avg =
                (unsigned)(copy_sum / (interval_frames ? interval_frames : 1u));
            const unsigned flush_avg =
                (unsigned)(flush_sum / (interval_frames ? interval_frames : 1u));

            ESP_LOGI(TAG,
                     "fps=%.1f step_us=%u copy_us=%u flush_us=%u "
                     "scene=%s level=%.2f frame=%u errors=%u",
                     fps, step_avg, copy_avg, flush_avg,
                     s_visual_names[visual], last_level,
                     (unsigned)frames, (unsigned)interval_errors);

            logged_us = now_us;
            interval_frames = 0;
            interval_errors = 0;
            step_sum = 0;
            copy_sum = 0;
            flush_sum = 0;
        }

        /* vTaskDelayUntil returns immediately after an overrun. Reset the
         * cadence and give IDLE1 one tick in that case so the task watchdog
         * is fed even if a frame takes much longer than 33 ms. */
        if ((xTaskGetTickCount() - frame_start_ticks) >= period) {
            vTaskDelay(1);
            last_wake = xTaskGetTickCount();
        } else {
            vTaskDelayUntil(&last_wake, period);
        }
    }

    if (ctx.exit_sem != NULL) {
        xSemaphoreGive(ctx.exit_sem);
    }
    vTaskDelete(NULL);
}

/* Claim the next item of job generation `generation`, if any is left. */
static bool helper_claim(uint32_t generation, int *index)
{
    bool claimed = false;
    portENTER_CRITICAL(&s_helper.lock);
    if (s_helper.generation == generation && s_helper.job != NULL &&
        s_helper.next < s_helper.count) {
        *index = s_helper.next++;
        claimed = true;
    }
    portEXIT_CRITICAL(&s_helper.lock);
    return claimed;
}

/* Count one finished item; true for whoever finished the job's last one. */
static bool helper_finish(void)
{
    portENTER_CRITICAL(&s_helper.lock);
    const bool last = ++s_helper.finished == s_helper.count;
    portEXIT_CRITICAL(&s_helper.lock);
    return last;
}

static void helper_task(void *arg)
{
    (void)arg;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        if (s_helper.stop) {
            break;
        }
        portENTER_CRITICAL(&s_helper.lock);
        const uint32_t generation = s_helper.generation;
        const organism_job_fn job = s_helper.job;
        void *ctx = s_helper.ctx;
        portEXIT_CRITICAL(&s_helper.lock);
        /* A late wake-up finds the job fully claimed (or a newer
         * generation) and goes back to sleep. */
        int index;
        while (job != NULL && helper_claim(generation, &index)) {
            job(ctx, index, 1);
            if (helper_finish()) {
                xSemaphoreGive(s_helper.done);
            }
        }
    }
    xSemaphoreGive(s_helper.exited);
    vTaskDelete(NULL);
}

/*
 * organism_parallel_t runner. The engine task claims items too, so if core
 * 0 is busy it simply does the whole job itself; it only blocks for items
 * the helper has already started.
 */
static void helper_run(void *user, organism_job_fn job, void *ctx, int count)
{
    (void)user;
    if (!s_helper.enabled || s_helper.task == NULL || count < 2) {
        for (int i = 0; i < count; i++) {
            job(ctx, i, 0);
        }
        return;
    }
    portENTER_CRITICAL(&s_helper.lock);
    const uint32_t generation = ++s_helper.generation;
    s_helper.job = job;
    s_helper.ctx = ctx;
    s_helper.count = count;
    s_helper.next = 0;
    s_helper.finished = 0;
    portEXIT_CRITICAL(&s_helper.lock);
    xTaskNotifyGive(s_helper.task);

    bool finished_last = false;
    int index;
    while (helper_claim(generation, &index)) {
        job(ctx, index, 0);
        finished_last = helper_finish();
    }
    if (!finished_last) {
        xSemaphoreTake(s_helper.done, portMAX_DELAY);
    }
    portENTER_CRITICAL(&s_helper.lock);
    s_helper.job = NULL;
    portEXIT_CRITICAL(&s_helper.lock);
}

static void start_helper(void)
{
    s_helper.stop = false;
    s_helper.job = NULL;
    s_helper.done = xSemaphoreCreateBinary();
    s_helper.exited = xSemaphoreCreateBinary();
    if (s_helper.done == NULL || s_helper.exited == NULL ||
        xTaskCreatePinnedToCore(helper_task, "organism_hlp",
                                ORGANISM_HELPER_STACK, NULL,
                                ORGANISM_HELPER_PRIORITY, &s_helper.task,
                                ORGANISM_HELPER_CORE) != pdPASS) {
        s_helper.task = NULL;
        ESP_LOGW(TAG, "helper task unavailable; rendering on one core");
    }
}

/* Only called with the engine task stopped (or never started), so the
 * helper is idle; join it before anything it could touch is freed. */
static void stop_helper(void)
{
    if (s_helper.task != NULL) {
        s_helper.stop = true;
        xTaskNotifyGive(s_helper.task);
        const bool exited =
            xSemaphoreTake(s_helper.exited,
                           pdMS_TO_TICKS(ORGANISM_TASK_STOP_TIMEOUT_MS)) == pdTRUE;
        s_helper.task = NULL;
        if (!exited) {
            ESP_LOGE(TAG, "helper task did not stop within %d ms; aborting",
                     ORGANISM_TASK_STOP_TIMEOUT_MS);
            abort();
        }
    }
    if (s_helper.done != NULL) {
        vSemaphoreDelete(s_helper.done);
        s_helper.done = NULL;
    }
    if (s_helper.exited != NULL) {
        vSemaphoreDelete(s_helper.exited);
        s_helper.exited = NULL;
    }
}

static void free_canvas(void)
{
    stop_helper();
    if (s_capture != NULL) {
        audio_service_capture_close(s_capture);
        s_capture = NULL;
    }
    if (s_engine != NULL) {
        organism_engine_destroy(s_engine);
        s_engine = NULL;
    }
    if (s_task_exit != NULL) {
        vSemaphoreDelete(s_task_exit);
        s_task_exit = NULL;
    }
}

static void release_input_timer(void)
{
    if (s_input_timer != NULL) {
        lv_timer_delete(s_input_timer);
        s_input_timer = NULL;
    }
    s_touch_pressed = false;
}

static void stop_task(void)
{
    if (s_task == NULL) {
        return;
    }

    xTaskNotifyGive(s_task);
    bool exited = s_task_exit != NULL &&
                  xSemaphoreTake(s_task_exit,
                                 pdMS_TO_TICKS(ORGANISM_TASK_STOP_TIMEOUT_MS)) == pdTRUE;
    s_task = NULL;
    if (!exited) {
        /* A task that keeps running keeps dummy draw on: the next app is
         * invisible and the next screensaver mount deadlocks the LVGL task.
         * Reboot with a core dump that shows where the engine task is stuck. */
        ESP_LOGE(TAG, "engine task did not stop within %d ms; aborting",
                 ORGANISM_TASK_STOP_TIMEOUT_MS);
        abort();
    }
}

static void show_error(lv_obj_t *parent, const char *text)
{
    lv_obj_t *label = ui_theme_label(parent, text, &lv_font_montserrat_20,
                                     0xF87171, 60, 60);
    lv_obj_set_width(label, ORGANISM_WIDTH - 120);
    lv_label_set_long_mode(label, LV_LABEL_LONG_WRAP);
}

static esp_err_t mount_failed(lv_obj_t *parent, const char *text, esp_err_t err)
{
    release_input_timer();

    if (s_dummy_enabled && s_disp != NULL) {
        esp_err_t disable_err = esp_lv_adapter_set_dummy_draw(s_disp, false);
        if (disable_err != ESP_OK) {
            ESP_LOGE(TAG, "dummy draw disable failed: %s",
                     esp_err_to_name(disable_err));
        }
        s_dummy_enabled = false;
    }

    free_canvas();
    ESP_LOGE(TAG, "%s", text);
    show_error(parent, text);
    return err;
}

static esp_err_t organism_mount_common(lv_obj_t *parent, bool screensaver)
{
    if (parent == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    s_screensaver = screensaver;
    s_disp = lv_display_get_default();
    if (s_disp == NULL) {
        ESP_LOGE(TAG, "no display");
        show_error(parent, "Organism needs a display");
        return ESP_ERR_NOT_FOUND;
    }

    organism_engine_config_t cfg = {
        .width = ORGANISM_WIDTH,
        .height = ORGANISM_HEIGHT,
        .particle_count = ORGANISM_PARTICLES,
        .buffers = { NULL, NULL, NULL },
        .alloc = organism_alloc,
        .free = organism_free,
        .seed = (uint32_t)esp_timer_get_time(),
        .rotate_180 = ORGANISM_ROTATE_180,
        .parallel = { helper_run, NULL },
    };
    start_helper();
    s_engine = organism_engine_create(&cfg);
    if (s_engine == NULL) {
        return mount_failed(parent, "Organism engine could not start",
                            ESP_ERR_NO_MEM);
    }

    s_task_exit = xSemaphoreCreateBinary();
    if (s_task_exit == NULL) {
        return mount_failed(parent, "Organism engine could not start",
                            ESP_ERR_NO_MEM);
    }

    esp_err_t err = esp_lv_adapter_set_dummy_draw(s_disp, true);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "dummy draw enable failed: %s", esp_err_to_name(err));
        /* Best effort: leave the display in a usable state for the launcher. */
        esp_err_t disable_err = esp_lv_adapter_set_dummy_draw(s_disp, false);
        if (disable_err != ESP_OK) {
            ESP_LOGE(TAG, "dummy draw rollback failed: %s",
                     esp_err_to_name(disable_err));
        }
        return mount_failed(parent, "Organism display mode failed", err);
    }
    s_dummy_enabled = true;

    uint8_t selected_visual = ORGANISM_VISUAL_DRIFT;
    organism_params_t params = { 100, 100, 60 };
    const app_settings_t *saved = settings_get();
    if (saved != NULL) {
        if (saved->organism_visual >= 0 &&
            saved->organism_visual < ORGANISM_VISUAL_COUNT) {
            selected_visual = (uint8_t)saved->organism_visual;
        }
        params.gain = saved->organism_gain;
        params.speed = saved->organism_speed;
        params.trail = saved->organism_trail;
    }
    if (screensaver) {
        selected_visual = (uint8_t)(esp_random() % ORGANISM_VISUAL_COUNT);
    }

    portENTER_CRITICAL(&s_touch_lock);
    s_touch.active = false;
    s_touch.x = 0;
    s_touch.y = 0;
    s_visual = selected_visual;
    s_params = params;
    s_saved_until_ms = 0;
    s_panel = false;
    s_clear_history = false;
    portEXIT_CRITICAL(&s_touch_lock);
    s_touch_pressed = false;
    s_control_gesture = false;
    s_slider_drag = -1;
    s_wave_count = 0;
    memset(s_wave_l, 0, sizeof(s_wave_l));
    memset(s_wave_r, 0, sizeof(s_wave_r));

    audio_capture_config_t capture_cfg = {
        .name = "organism",
        .ring_ms = 120,
    };
    esp_err_t capture_err = audio_service_capture_open(&capture_cfg, &s_capture);
    if (capture_err != ESP_OK) {
        s_capture = NULL;
        ESP_LOGW(TAG, "PCM capture unavailable: %s; using feature data only",
                 esp_err_to_name(capture_err));
    }

    /* Poll the indev directly instead of relying on object hit-testing: the
     * LVGL tree is not rendered in dummy-draw mode and the engine only needs
     * the raw pressed state and point. This also catches drags. */
    s_input_timer = lv_timer_create(input_timer_cb, ORGANISM_INPUT_PERIOD_MS,
                                    NULL);
    if (s_input_timer == NULL) {
        return mount_failed(parent, "Organism input could not start",
                            ESP_ERR_NO_MEM);
    }

    s_task_ctx = (organism_task_ctx_t){
        .engine = s_engine,
        .disp = s_disp,
        .capture = s_capture,
        .exit_sem = s_task_exit,
        .screensaver = screensaver,
    };
    BaseType_t created = xTaskCreatePinnedToCore(engine_task, "organism",
                                                 ORGANISM_TASK_STACK, &s_task_ctx,
                                                 ORGANISM_TASK_PRIORITY, &s_task,
                                                 ORGANISM_TASK_CORE);
    if (created != pdPASS) {
        s_task = NULL;
        return mount_failed(parent, "Organism engine task could not start",
                            ESP_ERR_NO_MEM);
    }

    ESP_LOGI(TAG, "mounted: %dx%d dummy draw, %u KB per buffer, %d particles%s",
             ORGANISM_WIDTH, ORGANISM_HEIGHT,
             (unsigned)(ORGANISM_BUFFER_BYTES / 1024u), ORGANISM_PARTICLES,
             screensaver ? " (screensaver)" : "");
    return ESP_OK;
}

esp_err_t organism_mount(lv_obj_t *parent)
{
    return organism_mount_common(parent, false);
}

static esp_err_t screensaver_mount(lv_obj_t *parent)
{
    return organism_mount_common(parent, true);
}

void organism_unmount(void)
{
    release_input_timer();

    /* Returns only once the engine task has exited (it aborts otherwise), so
     * the engine, capture reader and exit semaphore are ours to free. */
    stop_task();
    if (s_dummy_enabled && s_disp != NULL) {
        esp_err_t err = esp_lv_adapter_set_dummy_draw(s_disp, false);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "dummy draw disable failed: %s", esp_err_to_name(err));
        }
        s_dummy_enabled = false;
    }

    free_canvas();

    s_screensaver = false;
    s_disp = NULL;
}

const app_desc_t organism_app = {
    .id = "organism",
    .title = "Organism",
    .description = "Eleven generative and audio visuals with a saved control panel.",
    .mount = organism_mount,
    .unmount = organism_unmount,
};

const app_desc_t screensaver_app = {
    .id = "screensaver",
    .title = "Screensaver",
    .description = "Random full-screen Organism visual.",
    .mount = screensaver_mount,
    .unmount = organism_unmount,
};
