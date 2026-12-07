#include "apps.h"
#include "dashboard_internal.h"

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#include "audio_analysis.h"
#include "audio_format.h"
#include "audio_service.h"
#include "bsp/display.h"
#include "bsp/esp-bsp.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "ha_client.h"
#include "sdkconfig.h"
#include "settings.h"
#include "time_service.h"
#include "ui_theme.h"
#include "wifi_probe.h"

static const char *TAG = "dashboard";

#define COLOR_BG UI_COLOR_BG
#define COLOR_TEXT UI_COLOR_TEXT
#define COLOR_MUTED UI_COLOR_MUTED
#define COLOR_DIM UI_COLOR_DIM
#define COLOR_ACCENT UI_COLOR_CYAN
#define COLOR_GREEN UI_COLOR_GREEN
#define COLOR_AMBER UI_COLOR_AMBER
#define COLOR_RED UI_COLOR_RED

/* ~7.5 live updates per second while a slider is under the finger. The HA
 * client coalesces whatever a full drag queues, so only the freshest value is
 * ever POSTed. */
#define REALTIME_SLIDER_INTERVAL_MS 130u
/* Firmware-driven animation HTTP cadence; Tuya Local sockets stay happy.
 * COLOR CYCLE is software-faded: the ESP32 interpolates RGB through the chosen
 * colors and pushes small steps at this cadence (the HA worker coalesces a
 * burst into the freshest command). The bulbs ignore the HA `transition`
 * hint, so the fade is done here for a smooth, continuous gradient. */
#define LOCAL_FX_MIC_SEND_MS 300u
#define LOCAL_FX_CYCLE_STEP_MS 120u
/* A real beat must clear the rolling average and wait for this hold. */
#define LOCAL_FX_BEAT_HOLD_MS 900u
#define MIC_SENSITIVITY_DEFAULT 55
#define MIC_GATE_DBFS (-46.0f)
/* Default cycle palette: warm amber, cool ice, orange, green, purple. */
#define CYCLE_MASK_DEFAULT 0xB5u
/* Color-cycle fade duration (one color-to-color transition) in ms. */
#define CYCLE_FADE_MS_DEFAULT 2500

/* Eight quick colors: the Color cycle / Mic rhythm palette (light colours,
 * not theme; CARD_QUICK_COLORS is in dashboard_internal.h). */
static const uint8_t k_quick_palette[CARD_QUICK_COLORS][3] = {
    {255, 180, 107}, /* Warm Amber */
    {255, 244, 229}, /* Pure White */
    {185, 220, 255}, /* Cool Ice   */
    {255, 36, 36},   /* Red        */
    {255, 145, 20},  /* Orange     */
    {32, 235, 90},   /* Green      */
    {34, 211, 238},  /* Cyan       */
    {210, 60, 255},  /* Purple     */
};

/* Room tiles: fixed names (the HA friendly names can be long) and the member
 * line under each name. */
static const char *const k_room_names[HA_LIGHT_COUNT] = {
    "Quincho", "Living", "Cuarto", "DJ",
};
static const char *const k_room_members[HA_LIGHT_COUNT] = {
    "4 bondis", "2 veladores", "Bedroom", "Living room",
};

/* Quick timer button context: an action id plus a signed minute/second value. */
#define TIMER_CTX(kind, value) \
    ((void *)(intptr_t)((((uint32_t)(kind)) << 8) | ((uint32_t)(uint8_t)(value))))
#define TIMER_CTX_KIND(value) ((int)(intptr_t)(value) >> 8)
#define TIMER_CTX_VALUE(value) ((int)(int8_t)((int)(intptr_t)(value) & 0xff))

#define KITCHEN_TIMER_DEFAULT_SEC 300
#define KITCHEN_TIMER_MIN_SEC 10
#define KITCHEN_TIMER_MAX_SEC 3599
#define KITCHEN_RING_MS 20000u

typedef struct {
    bool running;
    bool ringing;
    int duration_sec;  /* configured total seconds */
    int remaining_sec; /* last countdown value rendered */
    int alarm_volume_pct; /* 20..100, applied while the bell rings */
    int64_t target_us; /* esp_timer_get_time() deadline when running */
    uint32_t ring_until_ms;
    audio_playback_source_t alarm_src;
    bool alarm_lane_open;
    uint32_t alarm_phase;
} kitchen_timer_t;

#define TIMER_PERIOD_MS 100
/* Audio stays at 10 Hz. HA pushes should reach the labels in well under 1 s;
 * clock and Wi-Fi do not need to run that often. */
#define HA_TICK_DIVIDER 5u
#define SLOW_TICK_DIVIDER 10u

typedef struct {
    lv_obj_t *time;
    lv_obj_t *date;
    lv_obj_t *tz;
    lv_obj_t *sync_pill;
    lv_obj_t *sync_label;
    lv_obj_t *timer_display;
    lv_obj_t *timer_pill;
    lv_obj_t *timer_pill_label;
    lv_obj_t *timer_bar;
    lv_obj_t *timer_action_btn;
    lv_obj_t *timer_action_label;
    lv_obj_t *timer_reset_btn;
    lv_obj_t *timer_vol_slider;
    lv_obj_t *timer_vol_label;
    lv_obj_t *timer_test_btn;
} clock_detail_ui_t;

typedef struct {
    lv_obj_t *icon;
    lv_obj_t *value;
    lv_obj_t *entity;
    lv_obj_t *condition;
    lv_obj_t *pill;
    lv_obj_t *pill_label;
    lv_obj_t *humidity;
    lv_obj_t *wind;
    lv_obj_t *pressure;
    lv_obj_t *hourly_note;
    lv_obj_t *hourly_time[HA_FORECAST_HOURLY_COUNT];
    lv_obj_t *hourly_icon[HA_FORECAST_HOURLY_COUNT];
    lv_obj_t *hourly_temp[HA_FORECAST_HOURLY_COUNT];
    lv_obj_t *hourly_sub[HA_FORECAST_HOURLY_COUNT];
    lv_obj_t *daily_day[HA_FORECAST_DAILY_COUNT];
    lv_obj_t *daily_icon[HA_FORECAST_DAILY_COUNT];
    lv_obj_t *daily_hi[HA_FORECAST_DAILY_COUNT];
    lv_obj_t *daily_lo[HA_FORECAST_DAILY_COUNT];
} weather_detail_ui_t;

typedef struct {
    lv_obj_t *wifi;
    lv_obj_t *bars;
    lv_obj_t *ip;
    lv_obj_t *rssi;
    lv_obj_t *retries;
    lv_obj_t *heap;
    lv_obj_t *heap_bar;
    lv_obj_t *dbfs_l;
    lv_obj_t *dbfs_r;
    lv_obj_t *dbfs_avg;
    lv_obj_t *dbfs_peak;
    lv_obj_t *bar_l;
    lv_obj_t *bar_r;
} status_detail_ui_t;

typedef struct {
    lv_obj_t *dash;   /* dashboard root: home, Apps sheet, toast, details */
    lv_obj_t *detail;
    screen_id_t screen; /* SCREEN_HOME while no screen is open */

    clock_detail_ui_t clock_detail;
    weather_detail_ui_t weather_detail;
    status_detail_ui_t status_detail;
} dashboard_ui_t;

static dashboard_ui_t s_ui;
static light_ui_t s_lights[HA_LIGHT_COUNT];
static sublight_t s_sublights[HA_SUBLIGHT_COUNT];
static lv_timer_t *s_timer;
static uint32_t s_ticks;
/* The display is off with the dashboard mounted (dash_ui_paused). */
static bool s_ui_paused;
static char s_weather_condition[32] = "cloudy";
/* Last condition rendered in each mini forecast icon; the icons are only
 * redrawn when the condition changes instead of twice a second. */
static char s_hourly_cond[HA_FORECAST_HOURLY_COUNT][24];
static char s_daily_cond[HA_FORECAST_DAILY_COUNT][24];

/* Deferred detail open/close. LVGL async calls run outside the event callback,
 * so a BACK button or a card is never deleted while its own callback runs. */
static bool s_async_pending;
static bool s_open_requested;
static bool s_close_requested;
static bool s_replace_requested;
static int s_requested_kind;

/* Quick timer state lives outside the dashboard UI tree: the countdown task and
 * the alarm keep running when the dashboard is unmounted and the user is in
 * another app. */
static portMUX_TYPE s_kitchen_lock = portMUX_INITIALIZER_UNLOCKED;
static kitchen_timer_t s_kitchen_timer = {
    .duration_sec = KITCHEN_TIMER_DEFAULT_SEC,
    .remaining_sec = KITCHEN_TIMER_DEFAULT_SEC,
    .alarm_volume_pct = 90,
};
static bool s_kitchen_task_started;

/* Scene ring (section 5.3): the scene applied last, until a manual change.
 * Purely visual; nothing is persisted. */
static int s_active_scene = -1;
static bool s_scene_applying;


static int dbfs_to_percent(float dbfs)
{
    if (dbfs <= -96.0f) {
        return 0;
    }
    if (dbfs >= 0.0f) {
        return 100;
    }
    return (int)((dbfs + 96.0f) * 100.0f / 96.0f);
}

static uint32_t tint(uint32_t hex, uint32_t div)
{
    const uint32_t r = ((hex >> 16) & 0xffu) / div;
    const uint32_t g = ((hex >> 8) & 0xffu) / div;
    const uint32_t b = (hex & 0xffu) / div;
    return (r << 16) | (g << 8) | b;
}

static const char *wifi_state_text(wifi_probe_state_t state)
{
    switch (state) {
    case WIFI_PROBE_UNPROVISIONED:
        return "unprovisioned";
    case WIFI_PROBE_INITIALIZING:
        return "initializing C6...";
    case WIFI_PROBE_CONNECTING:
        return "connecting...";
    case WIFI_PROBE_CONNECTED:
        return "connected";
    case WIFI_PROBE_FAILED:
        return "failed";
    default:
        return "unknown";
    }
}

static uint32_t wifi_state_color(wifi_probe_state_t state)
{
    switch (state) {
    case WIFI_PROBE_CONNECTED:
        return COLOR_GREEN;
    case WIFI_PROBE_CONNECTING:
    case WIFI_PROBE_INITIALIZING:
        return COLOR_AMBER;
    case WIFI_PROBE_FAILED:
        return COLOR_RED;
    default:
        return COLOR_MUTED;
    }
}

/* lv_label_set_text() always reallocates and re-lays-out, even for identical
 * text. The forecast view refreshes dozens of labels twice a second, so only
 * write when the text actually changes. */
void label_set_if_changed(lv_obj_t *label, const char *text)
{
    if (label == NULL || text == NULL) {
        return;
    }
    const char *current = lv_label_get_text(label);
    if (current != NULL && strcmp(current, text) == 0) {
        return;
    }
    lv_label_set_text(label, text);
}

static lv_obj_t *make_button(lv_obj_t *parent, const char *text, int x, int y,
                             int w, int h, const lv_font_t *font,
                             lv_event_cb_t cb, void *user_data,
                             lv_obj_t **out_label)
{
    /* Plain container instead of ui_theme_card(): a button needs no card
     * gradient, shadow or 16 px radius, and this saves four style properties
     * per button across the whole dashboard. */
    lv_obj_t *btn = lv_obj_create(parent);
    lv_obj_set_pos(btn, x, y);
    lv_obj_set_size(btn, w, h);
    lv_obj_remove_flag(btn, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(btn, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_bg_color(btn, lv_color_hex(UI_COLOR_ELEVATED), 0);
    lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
    /* Buttons stay flat; the card gradient is for cards. */
    lv_obj_set_style_bg_grad_dir(btn, LV_GRAD_DIR_NONE, 0);
    /* Buttons stay flat (no blur shadow) so dozens of them stay cheap. */
    lv_obj_set_style_shadow_width(btn, 0, 0);
    lv_obj_set_style_bg_color(btn, lv_color_hex(UI_COLOR_PRESSED),
                              LV_STATE_PRESSED);
    lv_obj_set_style_border_width(btn, 1, 0);
    lv_obj_set_style_border_color(btn, lv_color_hex(UI_COLOR_BORDER_HI), 0);
    lv_obj_set_style_radius(btn, 10, 0);
    lv_obj_set_style_pad_all(btn, 0, 0);

    lv_obj_t *label = ui_theme_label(btn, text, font, COLOR_TEXT, 0, 0);
    lv_obj_center(label);

    if (out_label != NULL) {
        *out_label = label;
    }
    if (cb != NULL) {
        lv_obj_add_event_cb(btn, cb, LV_EVENT_CLICKED, user_data);
    }
    return btn;
}

static lv_obj_t *make_slider(lv_obj_t *parent, int x, int y, int w, int h,
                             int min, int max, int value, lv_event_cb_t cb,
                             void *user_data)
{
    lv_obj_t *slider = lv_slider_create(parent);
    lv_obj_set_pos(slider, x, y);
    lv_obj_set_size(slider, w, h);
    lv_slider_set_range(slider, min, max);
    lv_slider_set_value(slider, value, LV_ANIM_OFF);
    lv_obj_set_style_bg_color(slider, lv_color_hex(COLOR_BG), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(slider, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_radius(slider, 6, LV_PART_MAIN);
    lv_obj_set_style_bg_color(slider, lv_color_hex(COLOR_ACCENT),
                              LV_PART_INDICATOR);
    lv_obj_set_style_radius(slider, 6, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(slider, lv_color_hex(COLOR_TEXT), LV_PART_KNOB);
    lv_obj_set_style_radius(slider, LV_RADIUS_CIRCLE, LV_PART_KNOB);
    lv_obj_set_style_pad_all(slider, 3, LV_PART_KNOB);
    lv_obj_remove_flag(slider, LV_OBJ_FLAG_SCROLLABLE);
    if (cb != NULL) {
        /* Dragging only updates the local preview; the command is sent once on
         * release so a slider drag cannot flood the HA command queue. */
        lv_obj_add_event_cb(slider, cb, LV_EVENT_VALUE_CHANGED, user_data);
        lv_obj_add_event_cb(slider, cb, LV_EVENT_RELEASED, user_data);
    }
    return slider;
}

/* ui_theme_card() without its shadow (U6): the shadow cache is off, so
 * every shadow costs a 2-3 KB blur buffer on each redraw. */
static lv_obj_t *dash_card(lv_obj_t *parent, int x, int y, int w, int h)
{
    lv_obj_t *card = ui_theme_card(parent, x, y, w, h);
    lv_obj_set_style_shadow_width(card, 0, 0);
    return card;
}

static lv_obj_t *make_panel(lv_obj_t *parent, int x, int y, int w, int h,
                            uint32_t bg)
{
    lv_obj_t *panel = lv_obj_create(parent);
    lv_obj_set_pos(panel, x, y);
    lv_obj_set_size(panel, w, h);
    lv_obj_remove_flag(panel, LV_OBJ_FLAG_SCROLLABLE);
    /* Sub-panels must not swallow taps: a press inside a card has to reach the
     * card itself (which opens the detail view). */
    lv_obj_remove_flag(panel, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(panel, LV_OBJ_FLAG_EVENT_BUBBLE);
    lv_obj_set_style_bg_color(panel, lv_color_hex(bg), 0);
    lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(panel, 1, 0);
    lv_obj_set_style_border_color(panel, lv_color_hex(UI_COLOR_BORDER), 0);
    lv_obj_set_style_radius(panel, 10, 0);
    lv_obj_set_style_shadow_width(panel, 0, 0); /* U6 */
    lv_obj_set_style_pad_all(panel, 0, 0);
    return panel;
}

static lv_obj_t *make_meter(lv_obj_t *parent, int x, int y, int w, int h,
                            uint32_t color)
{
    lv_obj_t *bar = lv_bar_create(parent);
    lv_obj_set_pos(bar, x, y);
    lv_obj_set_size(bar, w, h);
    lv_bar_set_range(bar, 0, 100);
    lv_bar_set_value(bar, 0, LV_ANIM_OFF);
    lv_obj_remove_flag(bar, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_bg_color(bar, lv_color_hex(COLOR_BG), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_radius(bar, h / 2, LV_PART_MAIN);
    lv_obj_set_style_bg_color(bar, lv_color_hex(color), LV_PART_INDICATOR);
    lv_obj_set_style_radius(bar, h / 2, LV_PART_INDICATOR);
    return bar;
}

/* ------------------------------------------------------------------------- */
/* Quick timer & audible speaker alarm                                       */
/* ------------------------------------------------------------------------- */

void format_countdown(int seconds, char *out, size_t size)
{
    if (seconds < 0) {
        seconds = 0;
    }
    if (seconds >= 3600) {
        snprintf(out, size, "%d:%02d:%02d", seconds / 3600,
                 (seconds / 60) % 60, seconds % 60);
    } else {
        snprintf(out, size, "%02d:%02d", seconds / 60, seconds % 60);
    }
}

void kitchen_timer_snapshot(kitchen_timer_view_t *out)
{
    portENTER_CRITICAL(&s_kitchen_lock);
    out->running = s_kitchen_timer.running;
    out->ringing = s_kitchen_timer.ringing;
    out->duration_sec = s_kitchen_timer.duration_sec;
    out->remaining_sec = s_kitchen_timer.remaining_sec;
    portEXIT_CRITICAL(&s_kitchen_lock);
}

static bool kitchen_timer_is_ringing(void)
{
    portENTER_CRITICAL(&s_kitchen_lock);
    const bool ringing = s_kitchen_timer.ringing;
    portEXIT_CRITICAL(&s_kitchen_lock);
    return ringing;
}

/* Caller holds s_kitchen_lock. */
static int kitchen_timer_remaining_locked(void)
{
    if (!s_kitchen_timer.running) {
        return s_kitchen_timer.remaining_sec;
    }
    const int64_t left_us = s_kitchen_timer.target_us - esp_timer_get_time();
    int remaining = (int)((left_us + 999999) / 1000000);
    if (remaining < 0) {
        remaining = 0;
    }
    return remaining;
}

static void kitchen_timer_set_duration(int seconds)
{
    if (seconds < KITCHEN_TIMER_MIN_SEC) {
        seconds = KITCHEN_TIMER_MIN_SEC;
    } else if (seconds > KITCHEN_TIMER_MAX_SEC) {
        seconds = KITCHEN_TIMER_MAX_SEC;
    }
    portENTER_CRITICAL(&s_kitchen_lock);
    s_kitchen_timer.duration_sec = seconds;
    s_kitchen_timer.remaining_sec = seconds;
    s_kitchen_timer.running = false;
    portEXIT_CRITICAL(&s_kitchen_lock);
}

static void kitchen_timer_adjust(int delta_sec)
{
    portENTER_CRITICAL(&s_kitchen_lock);
    const int remaining = kitchen_timer_remaining_locked();
    int duration = s_kitchen_timer.duration_sec + delta_sec;
    if (duration < KITCHEN_TIMER_MIN_SEC) {
        duration = KITCHEN_TIMER_MIN_SEC;
    } else if (duration > KITCHEN_TIMER_MAX_SEC) {
        duration = KITCHEN_TIMER_MAX_SEC;
    }
    int next = remaining + delta_sec;
    if (next < 0) {
        next = 0;
    } else if (next > duration) {
        next = duration;
    }
    s_kitchen_timer.duration_sec = duration;
    s_kitchen_timer.remaining_sec = next;
    if (s_kitchen_timer.running) {
        s_kitchen_timer.target_us =
            esp_timer_get_time() + (int64_t)next * 1000000;
    }
    portEXIT_CRITICAL(&s_kitchen_lock);
}

static void kitchen_timer_start(void)
{
    portENTER_CRITICAL(&s_kitchen_lock);
    if (s_kitchen_timer.remaining_sec <= 0) {
        s_kitchen_timer.remaining_sec = s_kitchen_timer.duration_sec > 0
                                            ? s_kitchen_timer.duration_sec
                                            : KITCHEN_TIMER_DEFAULT_SEC;
        s_kitchen_timer.duration_sec = s_kitchen_timer.remaining_sec;
    }
    s_kitchen_timer.ringing = false;
    s_kitchen_timer.running = true;
    s_kitchen_timer.target_us =
        esp_timer_get_time() + (int64_t)s_kitchen_timer.remaining_sec * 1000000;
    portEXIT_CRITICAL(&s_kitchen_lock);
}

static void kitchen_timer_pause(void)
{
    portENTER_CRITICAL(&s_kitchen_lock);
    if (s_kitchen_timer.running) {
        s_kitchen_timer.remaining_sec = kitchen_timer_remaining_locked();
        s_kitchen_timer.running = false;
    }
    portEXIT_CRITICAL(&s_kitchen_lock);
}

static void kitchen_timer_reset(void)
{
    portENTER_CRITICAL(&s_kitchen_lock);
    s_kitchen_timer.running = false;
    s_kitchen_timer.ringing = false;
    s_kitchen_timer.remaining_sec = s_kitchen_timer.duration_sec;
    portEXIT_CRITICAL(&s_kitchen_lock);
}

static void kitchen_timer_clear(void)
{
    portENTER_CRITICAL(&s_kitchen_lock);
    s_kitchen_timer.running = false;
    s_kitchen_timer.ringing = false;
    s_kitchen_timer.duration_sec = 0;
    s_kitchen_timer.remaining_sec = 0;
    portEXIT_CRITICAL(&s_kitchen_lock);
}

void kitchen_timer_stop_alarm(void)
{
    portENTER_CRITICAL(&s_kitchen_lock);
    s_kitchen_timer.ringing = false;
    portEXIT_CRITICAL(&s_kitchen_lock);
}

/* Live timer status on the top-bar chip and in the Clock + Timer detail. */
static int s_timer_action_state = -1;

static void update_kitchen_timer_ui(void)
{
    kitchen_timer_view_t view;
    kitchen_timer_snapshot(&view);

    /* Top-bar timer chip (its text changes at most once a second). */
    home_update_timer(&view);

    if (s_ui.clock_detail.timer_display != NULL) {
        char display[16];
        format_countdown(view.remaining_sec, display, sizeof(display));
        label_set_if_changed(s_ui.clock_detail.timer_display, display);
    }
    if (s_ui.clock_detail.timer_pill != NULL) {
        const char *status = view.ringing ? "RINGING!"
                              : view.running ? "RUNNING"
                                             : "READY";
        const uint32_t pill = view.ringing ? COLOR_RED
                               : view.running ? COLOR_AMBER
                                              : COLOR_GREEN;
        const char *current =
            s_ui.clock_detail.timer_pill_label != NULL
                ? lv_label_get_text(s_ui.clock_detail.timer_pill_label)
                : NULL;
        if (current == NULL || strcmp(current, status) != 0) {
            ui_theme_pill_set(s_ui.clock_detail.timer_pill,
                              s_ui.clock_detail.timer_pill_label, status,
                              tint(pill, 5), pill, pill);
        }
    }
    if (s_ui.clock_detail.timer_bar != NULL) {
        const int duration = view.duration_sec > 0 ? view.duration_sec : 1;
        int elapsed = duration - view.remaining_sec;
        if (elapsed < 0) {
            elapsed = 0;
        } else if (elapsed > duration) {
            elapsed = duration;
        }
        lv_bar_set_range(s_ui.clock_detail.timer_bar, 0, duration);
        if (lv_bar_get_value(s_ui.clock_detail.timer_bar) != elapsed) {
            lv_bar_set_value(s_ui.clock_detail.timer_bar, elapsed, LV_ANIM_OFF);
        }
    }

    const int action = view.ringing ? 2 : (view.running ? 1 : 0);
    if (action != s_timer_action_state) {
        s_timer_action_state = action;
        if (s_ui.clock_detail.timer_action_label != NULL) {
            lv_label_set_text(s_ui.clock_detail.timer_action_label,
                              action == 2 ? "STOP ALARM"
                                          : (action == 1 ? "PAUSE" : "START"));
        }
        if (s_ui.clock_detail.timer_action_btn != NULL) {
            const uint32_t fill = action == 2 ? COLOR_RED
                                  : action == 1 ? COLOR_AMBER
                                                : COLOR_GREEN;
            lv_obj_set_style_bg_color(s_ui.clock_detail.timer_action_btn,
                                      lv_color_hex(fill), 0);
            lv_obj_set_style_bg_grad_color(s_ui.clock_detail.timer_action_btn,
                                           lv_color_hex(fill), 0);
            lv_obj_set_style_border_color(s_ui.clock_detail.timer_action_btn,
                                          lv_color_hex(fill), 0);
            if (s_ui.clock_detail.timer_action_label != NULL) {
                lv_obj_set_style_text_color(
                    s_ui.clock_detail.timer_action_label,
                    lv_color_hex(UI_COLOR_BG), 0);
            }
        }
        /* F11: TEST BELL only while the timer is idle. */
        if (s_ui.clock_detail.timer_test_btn != NULL) {
            ui3_set_clickable(s_ui.clock_detail.timer_test_btn, action == 0);
            ui3_set_opa(s_ui.clock_detail.timer_test_btn,
                        action == 0 ? LV_OPA_COVER : LV_OPA_50);
        }
    }
}

/* Beep-beep-beep ... pause ... dual-tone chime on the notification lane. */
#define KITCHEN_ALARM_TWO_PI 6.2831853f
#define KITCHEN_ALARM_PERIOD_MS 1800u
#define KITCHEN_ALARM_BEEP_MS 140u
/* About -6 dBFS peak (the soft-clipped tone peaks near 0.92) at the lane's
 * unity gain. 24000 with the old +6 dB lane gain hard-clipped (U4). */
#define KITCHEN_ALARM_AMPLITUDE 16000.0f

static void kitchen_timer_alarm(void)
{
    audio_service_status_t status = {0};
    bool was_muted = true;
    if (audio_service_get_status(&status) == ESP_OK) {
        was_muted = status.output_muted;
    }

    /* Ring at the user's alarm volume, then put the speaker volume back. */
    int prev_vol = 60;
    const bool have_prev_vol =
        audio_service_get_output_volume(&prev_vol) == ESP_OK;
    int alarm_vol;
    portENTER_CRITICAL(&s_kitchen_lock);
    alarm_vol = s_kitchen_timer.alarm_volume_pct;
    portEXIT_CRITICAL(&s_kitchen_lock);
    if (alarm_vol < 20) {
        alarm_vol = 20;
    } else if (alarm_vol > 100) {
        alarm_vol = 100;
    }
    (void)audio_service_set_output_volume(alarm_vol);

    audio_playback_config_t cfg = {
        .name = "kitchen_alarm",
        .priority = AUDIO_PRIO_NOTIFICATION,
        .ring_ms = 80,
        .channels = 1,
        .gain_db = 0.0f,
    };
    audio_playback_source_t src = NULL;
    if (audio_service_playback_open(&cfg, &src) != ESP_OK) {
        ESP_LOGW(TAG, "alarm lane open failed");
        if (have_prev_vol) {
            (void)audio_service_set_output_volume(prev_vol);
        }
        kitchen_timer_stop_alarm();
        return;
    }
    (void)audio_service_playback_set_active(src, true);
    (void)audio_service_set_output_muted(false);

    portENTER_CRITICAL(&s_kitchen_lock);
    s_kitchen_timer.alarm_src = src;
    s_kitchen_timer.alarm_lane_open = true;
    s_kitchen_timer.alarm_phase = 0;
    portEXIT_CRITICAL(&s_kitchen_lock);

    ESP_LOGI(TAG, "kitchen timer ringing (ES8311 chime, volume %d%%)",
             alarm_vol);

    const uint32_t samples_per_ms = AUDIO_SAMPLE_RATE_HZ / 1000u;
    const uint32_t period_samples = KITCHEN_ALARM_PERIOD_MS * samples_per_ms;
    const uint32_t beep_samples = KITCHEN_ALARM_BEEP_MS * samples_per_ms;
    const uint32_t beep_start[3] = { 0u, 220u * samples_per_ms,
                                     440u * samples_per_ms };
    int16_t block[AUDIO_FRAME_SAMPLES];
    TickType_t last_wake = xTaskGetTickCount();

    while (kitchen_timer_is_ringing()) {
        const uint32_t now = lv_tick_get();
        uint32_t ring_until;
        portENTER_CRITICAL(&s_kitchen_lock);
        ring_until = s_kitchen_timer.ring_until_ms;
        portEXIT_CRITICAL(&s_kitchen_lock);
        if ((int32_t)(now - ring_until) >= 0) {
            kitchen_timer_stop_alarm();
            break;
        }

        const uint32_t base = s_kitchen_timer.alarm_phase;
        for (size_t i = 0; i < AUDIO_FRAME_SAMPLES; i++) {
            const uint32_t smp = (base + (uint32_t)i) % period_samples;
            const uint32_t t_ms = smp / samples_per_ms;
            float value = 0.0f;

            for (int b = 0; b < 3; b++) {
                if (t_ms >= beep_start[b] / samples_per_ms &&
                    t_ms < (beep_start[b] + beep_samples) / samples_per_ms) {
                    const uint32_t pos = smp - beep_start[b];
                    const float window =
                        sinf(3.14159265f * (float)pos / (float)beep_samples);
                    const float phase =
                        KITCHEN_ALARM_TWO_PI * (float)smp /
                        (float)AUDIO_SAMPLE_RATE_HZ;
                    /* Rich 880 Hz bell plus its 1760 Hz octave, softly
                     * clipped so it cuts through room noise. */
                    float tone = 0.65f * sinf(phase * 880.0f) +
                                 0.35f * sinf(phase * 1760.0f);
                    if (tone > 0.9f) {
                        tone = 0.9f + (tone - 0.9f) * 0.2f;
                    } else if (tone < -0.9f) {
                        tone = -0.9f + (tone + 0.9f) * 0.2f;
                    }
                    value = tone * window;
                    break;
                }
            }
            block[i] = (int16_t)lrintf(value * KITCHEN_ALARM_AMPLITUDE);
        }

        size_t written = 0;
        (void)audio_service_playback_write(src, block, AUDIO_FRAME_SAMPLES, 50,
                                           &written);
        portENTER_CRITICAL(&s_kitchen_lock);
        s_kitchen_timer.alarm_phase = base + AUDIO_FRAME_SAMPLES;
        portEXIT_CRITICAL(&s_kitchen_lock);
        vTaskDelayUntil(&last_wake, pdMS_TO_TICKS(AUDIO_FRAME_MS));
    }

    (void)audio_service_playback_set_active(src, false);
    if (was_muted) {
        (void)audio_service_set_output_muted(true);
    }
    (void)audio_service_playback_close(src);
    if (have_prev_vol) {
        (void)audio_service_set_output_volume(prev_vol);
    }

    portENTER_CRITICAL(&s_kitchen_lock);
    s_kitchen_timer.alarm_src = NULL;
    s_kitchen_timer.alarm_lane_open = false;
    portEXIT_CRITICAL(&s_kitchen_lock);

    ESP_LOGI(TAG, "kitchen timer alarm stopped");
}

/* The countdown and the alarm must outlive the dashboard view (and app
 * switches), so they run in their own task. It only touches timer state and
 * the audio service; the LVGL timer renders whatever it publishes. */
static void kitchen_timer_task(void *arg)
{
    (void)arg;

    for (;;) {
        bool running;
        bool ringing;
        int64_t target_us;

        portENTER_CRITICAL(&s_kitchen_lock);
        running = s_kitchen_timer.running;
        ringing = s_kitchen_timer.ringing;
        target_us = s_kitchen_timer.target_us;
        portEXIT_CRITICAL(&s_kitchen_lock);

        if (running) {
            const int64_t left_us = target_us - esp_timer_get_time();
            int remaining = (int)((left_us + 999999) / 1000000);
            if (remaining < 0) {
                remaining = 0;
            }
            portENTER_CRITICAL(&s_kitchen_lock);
            s_kitchen_timer.remaining_sec = remaining;
            if (remaining <= 0) {
                s_kitchen_timer.running = false;
                s_kitchen_timer.ringing = true;
                s_kitchen_timer.ring_until_ms = lv_tick_get() + KITCHEN_RING_MS;
            }
            const bool finished = s_kitchen_timer.ringing;
            portEXIT_CRITICAL(&s_kitchen_lock);
            if (finished) {
                ESP_LOGI(TAG, "kitchen timer finished");
            } else {
                vTaskDelay(pdMS_TO_TICKS(100));
            }
        } else if (ringing) {
            kitchen_timer_alarm();
        } else {
            vTaskDelay(pdMS_TO_TICKS(200));
        }
    }
}

static void kitchen_timer_ensure_task(void)
{
    if (s_kitchen_task_started) {
        return;
    }
    /* U3: 8 KB for the alarm synth's frame buffer and logging; priority 5
     * is above the Organism task and still below audio. */
    if (xTaskCreatePinnedToCore(kitchen_timer_task, "kitchen_timer", 8192, NULL,
                                5, NULL, 1) == pdPASS) {
        s_kitchen_task_started = true;
    } else {
        ESP_LOGE(TAG, "kitchen timer task creation failed");
    }
}

static void timer_preset_cb(lv_event_t *e)
{
    const int packed = (int)(intptr_t)lv_event_get_user_data(e);
    const int kind = TIMER_CTX_KIND(packed);
    const int minutes = TIMER_CTX_VALUE(packed);
    if (kind == 0) {
        kitchen_timer_adjust(minutes * 60);
    } else {
        kitchen_timer_set_duration(minutes * 60);
    }
    update_kitchen_timer_ui();
}

static void timer_fine_cb(lv_event_t *e)
{
    const int packed = (int)(intptr_t)lv_event_get_user_data(e);
    const int delta = TIMER_CTX_VALUE(packed);
    if (delta == 0) {
        kitchen_timer_clear();
    } else {
        kitchen_timer_adjust(delta);
    }
    update_kitchen_timer_ui();
}

static void timer_action_cb(lv_event_t *e)
{
    (void)e;
    kitchen_timer_view_t view;
    kitchen_timer_snapshot(&view);
    if (view.ringing) {
        kitchen_timer_stop_alarm();
    } else if (view.running) {
        kitchen_timer_pause();
    } else {
        kitchen_timer_ensure_task();
        kitchen_timer_start();
    }
    update_kitchen_timer_ui();
}

static void timer_reset_cb(lv_event_t *e)
{
    (void)e;
    kitchen_timer_reset();
    update_kitchen_timer_ui();
}

static void timer_vol_slider_cb(lv_event_t *e)
{
    lv_obj_t *slider = lv_event_get_target(e);
    int value = (int)lv_slider_get_value(slider);
    if (value < 20) {
        value = 20;
    } else if (value > 100) {
        value = 100;
    }

    portENTER_CRITICAL(&s_kitchen_lock);
    s_kitchen_timer.alarm_volume_pct = value;
    portEXIT_CRITICAL(&s_kitchen_lock);

    if (s_ui.clock_detail.timer_vol_label != NULL) {
        lv_label_set_text_fmt(s_ui.clock_detail.timer_vol_label, "%d%%", value);
    }
    /* F10: only the alarm level is stored; the speaker volume stays. TEST
     * BELL is how to hear it. */
}

/* F11: disabled while the timer runs or rings (it would end the countdown). */
static void timer_test_bell_cb(lv_event_t *e)
{
    (void)e;
    kitchen_timer_view_t view;
    kitchen_timer_snapshot(&view);
    if (view.running || view.ringing) {
        return;
    }
    kitchen_timer_ensure_task();
    portENTER_CRITICAL(&s_kitchen_lock);
    s_kitchen_timer.running = false;
    s_kitchen_timer.ringing = true;
    s_kitchen_timer.ring_until_ms = lv_tick_get() + 4000u;
    portEXIT_CRITICAL(&s_kitchen_lock);
    update_kitchen_timer_ui();
}

/* ------------------------------------------------------------------------- */
/* Header, clock, weather and status                                         */
/* ------------------------------------------------------------------------- */

static void update_header(void)
{
    home_update_header();
}

static void update_clock(void)
{
    struct tm now;
    const bool synced = time_service_get_local(&now);
    char full_date[64];
    char detail_time[16];

    if (synced) {
        strftime(full_date, sizeof(full_date), "%A, %d %B %Y", &now);
        strftime(detail_time, sizeof(detail_time), "%H:%M:%S", &now);
    } else {
        snprintf(full_date, sizeof(full_date), "waiting for NTP");
        snprintf(detail_time, sizeof(detail_time), "--:--:--");
    }

    if (s_ui.clock_detail.time != NULL) {
        lv_label_set_text(s_ui.clock_detail.time, detail_time);
    }
    if (s_ui.clock_detail.date != NULL) {
        lv_label_set_text(s_ui.clock_detail.date, full_date);
    }
    if (s_ui.clock_detail.tz != NULL) {
        lv_label_set_text_fmt(s_ui.clock_detail.tz, "TZ: %s",
                              CONFIG_APP_TIMEZONE);
    }
    if (s_ui.clock_detail.sync_pill != NULL) {
        const uint32_t color = synced ? COLOR_GREEN : COLOR_AMBER;
        ui_theme_pill_set(s_ui.clock_detail.sync_pill,
                          s_ui.clock_detail.sync_label,
                          synced ? "NTP SYNCED" : "WAIT NTP", tint(color, 5),
                          color, color);
    }
}

static bool weather_configured(const char **entity_out)
{
    const char *entity = ha_client_weather_entity();
    const bool configured = entity != NULL && entity[0] != '\0';

    if (entity_out != NULL) {
        *entity_out = configured ? entity : "entity not set";
    }
    return configured;
}

/* Synthesize today's curve when the integration only exposes daily data. */
static void hourly_diurnal_slot(const ha_weather_t *weather, int index,
                                char *time_text, size_t time_size,
                                char *temp_text, size_t temp_size,
                                char *sub_text, size_t sub_size,
                                const char **condition_out)
{
    struct tm now;
    int hour = 12;
    if (time_service_get_local(&now)) {
        hour = now.tm_hour;
    }
    hour = (hour + (index + 1) * 3) % 24;
    snprintf(time_text, time_size, "%02d:00", hour);

    float high = weather->temperature_c + 3.0f;
    float low = weather->temperature_c - 3.0f;
    if (weather->daily_count > 0) {
        high = weather->daily[0].temp_high_c;
        low = weather->daily[0].has_low ? weather->daily[0].temp_low_c
                                        : high - 6.0f;
    }
    if (low > high) {
        const float swap = low;
        low = high;
        high = swap;
    }
    /* Coolest around 03:00, warmest around 15:00. */
    const float phase = ((float)hour - 3.0f) / 24.0f * 6.2831853f;
    const float frac = (1.0f - cosf(phase)) * 0.5f;

    const char *condition =
        weather->condition[0] ? weather->condition : "cloudy";
    snprintf(temp_text, temp_size, "%.0f°C", low + (high - low) * frac);
    strlcpy(sub_text, condition, sub_size);
    if (condition_out != NULL) {
        *condition_out = condition;
    }
}

static void update_weather(void)
{
    const char *entity;
    const bool configured = weather_configured(&entity);
    ha_weather_t weather = {0};
    const bool available = configured && ha_client_get_weather(&weather);
    const ha_state_t ha_state = ha_client_state();
    char value[16];
    const char *pill_text;
    uint32_t pill_color;

    if (available) {
        snprintf(value, sizeof(value), "%.0f°C", weather.temperature_c);
    } else {
        snprintf(value, sizeof(value), "--");
    }

    const char *condition;
    if (available) {
        condition = weather.condition[0] ? weather.condition : "unknown";
    } else if (configured) {
        condition = "Waiting for HA";
    } else {
        condition = "Not configured";
    }

    if (available && weather.condition[0] != '\0') {
        snprintf(s_weather_condition, sizeof(s_weather_condition), "%s",
                 weather.condition);
    } else {
        snprintf(s_weather_condition, sizeof(s_weather_condition), "cloudy");
    }

    if (ha_state == HA_CONNECTED) {
        pill_text = "HA ONLINE";
        pill_color = COLOR_GREEN;
    } else if (ha_state == HA_CONNECTING) {
        pill_text = "HA SYNC";
        pill_color = COLOR_AMBER;
    } else {
        pill_text = "HA OFFLINE";
        pill_color = COLOR_RED;
    }

    home_update_weather(configured, available, &weather);
    /* 14.2: the hero loops with lv_anim; set() re-arms only on a change of
     * condition or motion gate (R4), so calling it every refresh is free. */
    if (s_ui.weather_detail.icon != NULL) {
        ui_theme_weather_icon_set(s_ui.weather_detail.icon,
                                  s_weather_condition, ui3_motion_on());
    }

    if (s_ui.weather_detail.value != NULL) {
        lv_label_set_text(s_ui.weather_detail.value, value);
    }
    if (s_ui.weather_detail.entity != NULL) {
        lv_label_set_text_fmt(s_ui.weather_detail.entity, "Entity: %s", entity);
    }
    if (s_ui.weather_detail.condition != NULL) {
        lv_label_set_text(s_ui.weather_detail.condition, condition);
    }
    if (s_ui.weather_detail.pill != NULL) {
        ui_theme_pill_set(s_ui.weather_detail.pill,
                          s_ui.weather_detail.pill_label, pill_text,
                          tint(pill_color, 5), pill_color, pill_color);
    }
    if (s_ui.weather_detail.humidity != NULL) {
        char hum[16];
        if (available && weather.humidity_pct >= 0) {
            snprintf(hum, sizeof(hum), "%d%%", weather.humidity_pct);
        } else {
            strlcpy(hum, "--", sizeof(hum));
        }
        label_set_if_changed(s_ui.weather_detail.humidity, hum);
    }
    if (s_ui.weather_detail.wind != NULL) {
        char wind[20];
        if (available && weather.wind_speed >= 0.0f) {
            snprintf(wind, sizeof(wind), "%.0f km/h", weather.wind_speed);
        } else {
            strlcpy(wind, "--", sizeof(wind));
        }
        label_set_if_changed(s_ui.weather_detail.wind, wind);
    }
    if (s_ui.weather_detail.pressure != NULL) {
        char press[20];
        if (available && weather.pressure_hpa >= 0.0f) {
            snprintf(press, sizeof(press), "%.0f hPa", weather.pressure_hpa);
        } else {
            strlcpy(press, "--", sizeof(press));
        }
        label_set_if_changed(s_ui.weather_detail.pressure, press);
    }
    if (s_ui.weather_detail.hourly_note != NULL) {
        label_set_if_changed(s_ui.weather_detail.hourly_note,
                             (available && weather.hourly_count > 0)
                                 ? "Every 3 hours (18h span)"
                                 : "Today's diurnal curve");
    }

    for (int i = 0; i < HA_FORECAST_HOURLY_COUNT; i++) {
        char time_text[12] = "--:--";
        char temp_text[16] = "--";
        char sub_text[28] = "--";
        const char *condition = "cloudy";

        if (available && i < weather.hourly_count &&
            weather.hourly[i].valid) {
            const ha_forecast_item_t *item = &weather.hourly[i];
            strlcpy(time_text, item->label, sizeof(time_text));
            snprintf(temp_text, sizeof(temp_text), "%.0f°C",
                     item->temp_high_c);
            if (item->precip_pct > 0) {
                snprintf(sub_text, sizeof(sub_text), "%d%% rain",
                         item->precip_pct);
            } else {
                strlcpy(sub_text,
                        item->condition[0] ? item->condition : "--",
                        sizeof(sub_text));
            }
            condition = item->condition[0] ? item->condition : "cloudy";
        } else if (available) {
            hourly_diurnal_slot(&weather, i, time_text, sizeof(time_text),
                                temp_text, sizeof(temp_text), sub_text,
                                sizeof(sub_text), &condition);
        }

        label_set_if_changed(s_ui.weather_detail.hourly_time[i], time_text);
        label_set_if_changed(s_ui.weather_detail.hourly_temp[i], temp_text);
        label_set_if_changed(s_ui.weather_detail.hourly_sub[i], sub_text);
        if (s_ui.weather_detail.hourly_icon[i] != NULL &&
            strcmp(s_hourly_cond[i], condition) != 0) {
            strlcpy(s_hourly_cond[i], condition, sizeof(s_hourly_cond[i]));
            ui_theme_weather_icon_set(s_ui.weather_detail.hourly_icon[i],
                                      condition, false);
        }
    }

    for (int i = 0; i < HA_FORECAST_DAILY_COUNT; i++) {
        char day_text[12];
        char hi_text[16] = "--";
        char lo_text[20] = "--";
        const char *condition = "cloudy";

        strlcpy(day_text, i == 0 ? "TODAY" : "--", sizeof(day_text));
        if (available && i < weather.daily_count && weather.daily[i].valid) {
            const ha_forecast_item_t *item = &weather.daily[i];
            if (item->label[0] != '\0') {
                strlcpy(day_text, item->label, sizeof(day_text));
            }
            snprintf(hi_text, sizeof(hi_text), "%.0f°C", item->temp_high_c);
            if (item->has_low) {
                snprintf(lo_text, sizeof(lo_text), "Low %.0f°C",
                         item->temp_low_c);
            } else if (item->precip_pct > 0) {
                snprintf(lo_text, sizeof(lo_text), "%d%% rain",
                         item->precip_pct);
            } else {
                strlcpy(lo_text,
                        item->condition[0] ? item->condition : "--",
                        sizeof(lo_text));
            }
            condition = item->condition[0] ? item->condition : "cloudy";
        }

        label_set_if_changed(s_ui.weather_detail.daily_day[i], day_text);
        label_set_if_changed(s_ui.weather_detail.daily_hi[i], hi_text);
        label_set_if_changed(s_ui.weather_detail.daily_lo[i], lo_text);
        if (s_ui.weather_detail.daily_icon[i] != NULL &&
            strcmp(s_daily_cond[i], condition) != 0) {
            strlcpy(s_daily_cond[i], condition, sizeof(s_daily_cond[i]));
            ui_theme_weather_icon_set(s_ui.weather_detail.daily_icon[i],
                                      condition, false);
        }
    }
}

static void update_status_network(void)
{
    wifi_probe_snapshot_t w;
    wifi_probe_get(&w);

    const char *state = wifi_state_text(w.state);
    const uint32_t color = wifi_state_color(w.state);
    const int rssi = w.state == WIFI_PROBE_CONNECTED ? w.rssi : 0;

    home_update_network(w.state == WIFI_PROBE_CONNECTED, rssi);

    if (s_ui.status_detail.wifi != NULL) {
        lv_label_set_text(s_ui.status_detail.wifi, state);
        lv_obj_set_style_text_color(s_ui.status_detail.wifi, lv_color_hex(color),
                                    0);
    }
    if (s_ui.status_detail.bars != NULL) {
        ui_theme_wifi_bars_set(s_ui.status_detail.bars,
                               w.state == WIFI_PROBE_CONNECTED, rssi);
    }
    if (s_ui.status_detail.ip != NULL) {
        lv_label_set_text_fmt(s_ui.status_detail.ip, "IP: %s",
                              w.ip[0] ? w.ip : "---");
    }
    if (s_ui.status_detail.rssi != NULL) {
        lv_label_set_text_fmt(s_ui.status_detail.rssi, "RSSI: %d dBm", rssi);
        lv_obj_set_style_text_color(
            s_ui.status_detail.rssi,
            lv_color_hex(wifi_state_color(w.state)), 0);
    }
    if (s_ui.status_detail.retries != NULL) {
        lv_label_set_text_fmt(s_ui.status_detail.retries, "Retries: %u",
                              (unsigned)w.retries);
    }

    const unsigned int_kb =
        (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024);
    const unsigned psram_kb =
        (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024);
    if (s_ui.status_detail.heap != NULL) {
        lv_label_set_text_fmt(s_ui.status_detail.heap,
                              "Internal %u KB  /  PSRAM %u KB", int_kb,
                              psram_kb);
    }
    if (s_ui.status_detail.heap_bar != NULL) {
        int percent = (int)(int_kb / 4u);
        if (percent > 100) {
            percent = 100;
        }
        lv_bar_set_value(s_ui.status_detail.heap_bar, percent, LV_ANIM_OFF);
    }
}

static void update_status_audio(void)
{
    /* Only the status detail shows audio levels; skip the copy otherwise. */
    if (s_ui.status_detail.bar_l == NULL) {
        return;
    }

    audio_levels_t a = {0};
    const bool running = (audio_analysis_get_levels(&a) == ESP_OK) && a.running;
    if (s_ui.status_detail.bar_l != NULL) {
        lv_bar_set_value(s_ui.status_detail.bar_l,
                         running ? dbfs_to_percent(a.dbfs_l) : 0, LV_ANIM_OFF);
    }
    if (s_ui.status_detail.bar_r != NULL) {
        lv_bar_set_value(s_ui.status_detail.bar_r,
                         running ? dbfs_to_percent(a.dbfs_r) : 0, LV_ANIM_OFF);
    }
    if (s_ui.status_detail.dbfs_l != NULL) {
        if (running) {
            lv_label_set_text_fmt(s_ui.status_detail.dbfs_l, "%.1f dBFS",
                                  a.dbfs_l);
        } else {
            lv_label_set_text(s_ui.status_detail.dbfs_l, "-- dBFS");
        }
    }
    if (s_ui.status_detail.dbfs_r != NULL) {
        if (running) {
            lv_label_set_text_fmt(s_ui.status_detail.dbfs_r, "%.1f dBFS",
                                  a.dbfs_r);
        } else {
            lv_label_set_text(s_ui.status_detail.dbfs_r, "-- dBFS");
        }
    }
    if (s_ui.status_detail.dbfs_avg != NULL) {
        if (running) {
            lv_label_set_text_fmt(s_ui.status_detail.dbfs_avg, "%.1f dBFS",
                                  a.dbfs_avg);
        } else {
            lv_label_set_text(s_ui.status_detail.dbfs_avg, "-- dBFS");
        }
    }
    if (s_ui.status_detail.dbfs_peak != NULL) {
        if (running) {
            lv_label_set_text_fmt(s_ui.status_detail.dbfs_peak, "%.1f dBFS",
                                  a.peak_dbfs);
        } else {
            lv_label_set_text(s_ui.status_detail.dbfs_peak, "-- dBFS");
        }
    }
}

/* ------------------------------------------------------------------------- */
/* Lights                                                                    */
/* ------------------------------------------------------------------------- */

bool light_supports_rgb(const light_ui_t *light)
{
    return (light->color_modes &
            (HA_COLOR_MODE_HS | HA_COLOR_MODE_RGB | HA_COLOR_MODE_XY |
             HA_COLOR_MODE_RGBW | HA_COLOR_MODE_RGBWW)) != 0;
}

bool light_supports_temp(const light_ui_t *light)
{
    return (light->color_modes & HA_COLOR_MODE_COLOR_TEMP) != 0 &&
           light->max_color_temp_k > light->min_color_temp_k;
}

void light_active_rgb(const light_ui_t *light, uint8_t out_rgb[3])
{
    /* A light in color_temp mode shows its Kelvin, as the White tab does
     * (HA's rgb_color for it, or a stale colour, would not). */
    if (light->color_mode == HA_COLOR_MODE_COLOR_TEMP &&
        light_supports_temp(light)) {
        ui_theme_kelvin_to_rgb(light->color_temp_k, out_rgb);
        return;
    }
    const bool rgb_set =
        light_supports_rgb(light) &&
        (light->rgb[0] > 8 || light->rgb[1] > 8 || light->rgb[2] > 8);

    if (rgb_set) {
        memcpy(out_rgb, light->rgb, 3);
        return;
    }
    if (light_supports_temp(light)) {
        ui_theme_kelvin_to_rgb(light->color_temp_k, out_rgb);
        return;
    }
    out_rgb[0] = 255;
    out_rgb[1] = 226;
    out_rgb[2] = 180;
}

/* The names bulbs report for "no effect" (ha_client already maps none,
 * off and null to ""). */
static bool effect_is_none(const char *effect)
{
    if (effect[0] == '\0') {
        return true;
    }
    static const char *const k_none[] = {"none", "off", "null", "solid",
                                         "unknown"};
    for (size_t i = 0; i < sizeof(k_none) / sizeof(k_none[0]); i++) {
        if (strcasecmp(effect, k_none[i]) == 0) {
            return true;
        }
    }
    return false;
}

bool light_bulb_effect_active(const light_ui_t *light)
{
    return light->on && !effect_is_none(light->effect);
}

static void rgb_to_hsv(const uint8_t rgb[3], int *hue, int *sat)
{
    const float r = (float)rgb[0] / 255.0f;
    const float g = (float)rgb[1] / 255.0f;
    const float b = (float)rgb[2] / 255.0f;
    const float max = fmaxf(fmaxf(r, g), b);
    const float min = fminf(fminf(r, g), b);
    const float delta = max - min;
    float h = 0.0f;

    if (delta > 0.0001f) {
        if (max == r) {
            h = 60.0f * fmodf((g - b) / delta, 6.0f);
        } else if (max == g) {
            h = 60.0f * (((b - r) / delta) + 2.0f);
        } else {
            h = 60.0f * (((r - g) / delta) + 4.0f);
        }
    }
    if (h < 0.0f) {
        h += 360.0f;
    }
    if (hue != NULL) {
        *hue = (int)(h + 0.5f) % 360;
    }
    if (sat != NULL) {
        *sat = (int)((max > 0.0001f ? delta / max : 0.0f) * 100.0f + 0.5f);
    }
}

int cycle_mask_count(uint8_t mask)
{
    int count = 0;
    for (int i = 0; i < CARD_QUICK_COLORS; i++) {
        if ((mask & (1u << i)) != 0) {
            count++;
        }
    }
    return count;
}

/* Next selected palette slot at or after `from + 1`, wrapping around. */
static int cycle_next_index(uint8_t mask, int from)
{
    if (cycle_mask_count(mask) == 0) {
        return 0;
    }
    for (int k = 1; k <= CARD_QUICK_COLORS; k++) {
        const int idx = (from + k + CARD_QUICK_COLORS) % CARD_QUICK_COLORS;
        if ((mask & (1u << idx)) != 0) {
            return idx;
        }
    }
    return from;
}

void light_refresh(light_ui_t *light)
{
    home_tile_render(light->index);
    room_render(light->index);
}

/* ---- Pending fields (F5) -------------------------------------------------- */

#define PEND_WINDOW_MS 5000u
/* A realtime drag send keeps its window (F4). */
#define PEND_REALTIME_MS 2500u
/* A no-op command (HA already reported the sent value, so it sends no
 * event) clears this long after the last send. */
#define PEND_SETTLE_MS 600u

static int iabs(int v)
{
    return v < 0 ? -v : v;
}

/* HA reports rgb_color at full value, so colours compare at full value. */
static bool rgb_close(const uint8_t a[3], const uint8_t b[3])
{
    const int ma = a[0] > a[1] ? (a[0] > a[2] ? a[0] : a[2])
                               : (a[1] > a[2] ? a[1] : a[2]);
    const int mb = b[0] > b[1] ? (b[0] > b[2] ? b[0] : b[2])
                               : (b[1] > b[2] ? b[1] : b[2]);
    for (int c = 0; c < 3; c++) {
        const int fa = ma > 0 ? a[c] * 255 / ma : 0;
        const int fb = mb > 0 ? b[c] * 255 / mb : 0;
        if (iabs(fa - fb) > 8) {
            return false;
        }
    }
    return true;
}

static void pend_arm(pend_t *p, uint8_t bits, uint32_t window_ms)
{
    const uint32_t now = lv_tick_get();
    const uint32_t until = now + window_ms;
    if (p->mask == 0 || (int32_t)(until - p->until_ms) > 0) {
        p->until_ms = until;
    }
    p->mask |= bits;
    p->sent_ms = now;
}

/* The bits whose sent value HA's report `r` carries. */
static uint8_t pend_matches(const pend_t *p, const ha_light_report_t *r)
{
    uint8_t ok = 0;
    if (r->on == p->on) {
        ok |= PEND_POWER;
    }
    if (r->on && r->brightness >= 0 &&
        iabs(r->brightness - p->brightness) <= 3) {
        ok |= PEND_BRI;
    }
    if (r->color_temp_k > 0 && iabs(r->color_temp_k - p->kelvin) <= 100) {
        ok |= PEND_TEMP;
    }
    if (rgb_close(r->rgb, p->rgb)) {
        ok |= PEND_RGB;
    }
    if (strcasecmp(r->effect, p->effect) == 0 ||
        (effect_is_none(r->effect) && effect_is_none(p->effect))) {
        ok |= PEND_EFFECT;
    }
    if (r->script_running == p->script) {
        ok |= PEND_SCRIPT;
    }
    return ok;
}

static uint32_t pend_report_seq(const ha_light_state_t *s, int bit)
{
    return (1u << bit) == PEND_SCRIPT ? s->script_report_seq : s->report_seq;
}

/* Stamp the bits about to be sent with HA's report counters now (only a
 * later report confirms them) and keep `noop` for each: every send of the
 * bit in this pending episode carried the value HA last reported. */
static void pend_stamp(pend_t *p, uint8_t bits, const ha_light_state_t *s)
{
    const uint8_t was = p->mask;
    const uint8_t same = pend_matches(p, &s->reported);
    p->noop = (uint8_t)((p->noop & was & ~bits) |
                        (p->noop & was & bits & same) |
                        (bits & ~was & same));
    for (int b = 0; b < PEND_BIT_COUNT; b++) {
        if ((bits & (1u << b)) != 0) {
            p->seq[b] = pend_report_seq(s, b);
        }
    }
}

/* Clear the bits HA confirms, or all of them once the window ran out.
 * Only HA's own reports count (s->reported, s->report_seq), never the
 * optimistic values ha_client writes after a POST:
 *   - a report after the bit's send that carries the sent value clears it;
 *   - a report after the send with another value is a stale echo (an
 *     earlier drag position): the bit stays and the pull does not adopt it;
 *   - a no-op bit (HA already had the value, so it sends no event) clears
 *     PEND_SETTLE_MS after the last send if HA still reports that value.
 * A scene script runs and ends on its own, possibly between two pulls: any
 * report of the script after its start settles that bit. */
static void pend_settle(pend_t *p, const ha_light_state_t *s, uint32_t now)
{
    if (p->mask == 0) {
        return;
    }
    if ((int32_t)(now - p->until_ms) >= 0) {
        p->mask = 0;
        return;
    }
    const uint8_t match = pend_matches(p, &s->reported);
    uint8_t fresh = 0;
    for (int b = 0; b < PEND_BIT_COUNT; b++) {
        if ((p->mask & (1u << b)) != 0 && pend_report_seq(s, b) != p->seq[b]) {
            fresh |= (uint8_t)(1u << b);
        }
    }
    uint8_t ok = match & fresh;
    if (p->script && p->script_mode == (uint8_t)HA_SCRIPT_SCENE) {
        ok |= fresh & PEND_SCRIPT;
    }
    if ((uint32_t)(now - p->sent_ms) >= PEND_SETTLE_MS) {
        ok |= match & p->noop;
    }
    p->mask &= (uint8_t)~ok;
}

/* Record what a command sent (the caller already set the optimistic state). */
static void light_pend(light_ui_t *light, uint8_t bits, uint32_t window_ms)
{
    pend_t *p = &light->pend;
    ha_light_state_t state;
    memset(&state, 0, sizeof(state));
    (void)ha_client_get_light(light->index, &state);
    /* A report already in (the echo of the previous send) confirms what
     * it matches first: restamping would wait for a newer one that an
     * unchanged value never gets. */
    pend_settle(p, &state, lv_tick_get());
    if ((bits & PEND_POWER) != 0) {
        p->on = light->on;
    }
    if ((bits & PEND_BRI) != 0) {
        p->brightness = light->brightness;
    }
    if ((bits & PEND_TEMP) != 0) {
        p->kelvin = light->color_temp_k;
    }
    if ((bits & PEND_RGB) != 0) {
        memcpy(p->rgb, light->rgb, sizeof(p->rgb));
    }
    if ((bits & PEND_EFFECT) != 0) {
        strlcpy(p->effect, light->effect, sizeof(p->effect));
    }
    if ((bits & PEND_SCRIPT) != 0) {
        p->script = light->script_running;
        p->script_mode = (uint8_t)light->script_mode;
    }
    pend_stamp(p, bits, &state);
    if ((bits & PEND_BRI) != 0) {
        light->bri_restore = false; /* the user's level went out */
    }
    pend_arm(p, bits, window_ms);
    light->pending = true;
}

/* Any manual color action leaves the firmware animation. The bulb is left
 * at the FX's last level (Mic rhythm pulses it, and ha_client keeps that as
 * the light's brightness), so the next command restores the user's level
 * explicitly (bri_restore). */
static void light_stop_local_fx(light_ui_t *light)
{
    if (light->local_fx == LOCAL_FX_NONE) {
        return;
    }
    light->local_fx = LOCAL_FX_NONE;
    light->mic_env = 0.0f;
    light->mic_ref_db = 0.0f;
    light->bri_restore = true;
}

/* White / colour commands: with the user's level after a local FX
 * (bri_restore, PEND_BRI), else at the light's current level. */
static esp_err_t light_send_temp(const light_ui_t *light, int kelvin)
{
    return light->bri_restore
               ? ha_client_set_light_temp_brightness(light->index, kelvin,
                                                     light->brightness)
               : ha_client_set_light_temp(light->index, kelvin);
}

static esp_err_t light_send_rgb(const light_ui_t *light)
{
    return light->bri_restore
               ? ha_client_set_light_rgb_brightness(
                     light->index, light->rgb[0], light->rgb[1],
                     light->rgb[2], light->brightness)
               : ha_client_set_light_rgb(light->index, light->rgb[0],
                                         light->rgb[1], light->rgb[2]);
}

static uint8_t light_restore_bits(const light_ui_t *light)
{
    return light->bri_restore ? PEND_BRI : 0;
}

bool light_fx_drives(const light_ui_t *light)
{
    return light->local_fx != LOCAL_FX_NONE || light->script_running ||
           light_bulb_effect_active(light);
}

/* Switch a running HA fx script off (optimistic, PEND_SCRIPT). */
static void light_script_off(light_ui_t *light)
{
    if (light->script_running &&
        ha_client_stop_script(light->index) == ESP_OK) {
        light->script_running = false;
        light_pend(light, PEND_SCRIPT, PEND_WINDOW_MS);
    }
}

/* F6: a manual White/Color change or a bulb effect leaves every running
 * animation, the firmware FX and the HA script. */
static void light_leave_fx(light_ui_t *light)
{
    light_stop_local_fx(light);
    light_script_off(light);
}

/* F3: HA saw the light go off from outside (wall switch, HA, another app).
 * The FX engine re-sends on=true every 120-300 ms, faster than the pull, so
 * only this counter can tell; the off is adopted even over a pending on. */
static void light_external_off(light_ui_t *light)
{
    light_stop_local_fx(light);
    light->on = false;
    light->pend.mask &= (uint8_t)~(PEND_POWER | PEND_BRI);
}

static void light_pull(light_ui_t *light)
{
    ha_light_state_t state;
    const uint32_t now = lv_tick_get();
    const bool got = ha_client_get_light(light->index, &state);

    if (got) {
        if (light->off_seq_valid && state.external_off_seq != light->off_seq) {
            light_external_off(light);
        }
        light->off_seq = state.external_off_seq;
        light->off_seq_valid = true;
        if (!state.available) {
            /* F3: an unavailable light cannot follow the animation. */
            light_stop_local_fx(light);
        }
    }

    if (got && state.available) {
        light->remote_valid = true;
        light->remote_on = state.on;

        if (state.name[0] != '\0') {
            strlcpy(light->name, state.name, sizeof(light->name));
        }
        if (state.color_modes != 0) {
            light->color_modes = state.color_modes;
        }
        if (state.min_color_temp_k > 0) {
            light->min_color_temp_k = state.min_color_temp_k;
        }
        if (state.max_color_temp_k > 0) {
            light->max_color_temp_k = state.max_color_temp_k;
        }
        light->effect_count = state.effect_count;
        memcpy(light->effects, state.effects, sizeof(light->effects));
        light->script_available = state.script_available;

        pend_settle(&light->pend, &state, now);
        const uint8_t mask = light->pend.mask;
        if ((mask & PEND_SCRIPT) == 0) {
            light->script_running = state.script_running;
            light->script_mode = state.script_mode;
        }

        /* Per field (F5); nothing while a finger drags or the firmware FX
         * owns the colour and level. */
        if (!light->dragging && light->local_fx == LOCAL_FX_NONE) {
            if ((mask & PEND_POWER) == 0) {
                light->on = state.on;
            }
            /* After a local FX the light's level in HA is the FX's last
             * one; while the panel has it off, keep the user's level for
             * the next power-on (bri_restore). */
            if ((mask & PEND_BRI) == 0 &&
                !(light->bri_restore && !light->on)) {
                light->brightness = state.brightness;
            }
            if ((mask & PEND_TEMP) == 0 && state.color_temp_k > 0) {
                light->color_temp_k = state.color_temp_k;
            }
            if ((mask & PEND_RGB) == 0) {
                memcpy(light->rgb, state.rgb, sizeof(light->rgb));
                /* hue/sat follow the adopted color (moved here from the
                 * v2.3 detail styling, section 8.1). */
                rgb_to_hsv(light->rgb, &light->hue, &light->sat);
            }
            if ((mask & (PEND_TEMP | PEND_RGB)) == 0 && state.color_mode != 0) {
                light->color_mode = state.color_mode;
            }
            if ((mask & PEND_EFFECT) == 0) {
                strlcpy(light->effect, state.effect, sizeof(light->effect));
            }
        }
    } else {
        light->remote_valid = false;
        if ((int32_t)(now - light->pend.until_ms) >= 0) {
            light->pend.mask = 0;
        }
    }
    light->pending = light->pend.mask != 0;
}

/* A command went to the HA queue: its bits stay pending for the window. */
static void light_command_queued(light_ui_t *light, esp_err_t err,
                                 uint8_t bits)
{
    if (err == ESP_OK) {
        light_pend(light, bits, PEND_WINDOW_MS);
    }
    /* Any manual light change clears the scene selection ring (8.5). */
    if (!s_scene_applying) {
        s_active_scene = -1;
    }
}

/* Throttled live slider update: at most one command every 130 ms while the
 * finger moves. The HA worker then coalesces a whole drag into one POST. */
static bool light_realtime_due(light_ui_t *light)
{
    const uint32_t now = lv_tick_get();
    if ((uint32_t)(now - light->last_realtime_send_ms) <
        REALTIME_SLIDER_INTERVAL_MS) {
        return false;
    }
    light->last_realtime_send_ms = now;
    return true;
}

/* F4: a drag send stays pending for 2.5 s, so stale WebSocket echoes from
 * an earlier position cannot jump the slider or color backwards. */
static void light_realtime_sent(light_ui_t *light, esp_err_t err,
                                uint8_t bits)
{
    if (err == ESP_OK) {
        light_pend(light, bits, PEND_REALTIME_MS);
    }
}

void light_toggle_power(light_ui_t *light)
{
    light->on = !light->on;
    if (!light->on) {
        /* As All off (F1): an animation would only switch it back on. */
        light_leave_fx(light);
    } else if (light->brightness * 100 < 5 * 255) {
        /* A tile dragged to the bottom keeps a near-zero level; power on
         * at a usable 60 % instead of an invisible glow. */
        light->brightness = 153;
    }
    /* Queued by the HA client; this call never performs HTTP on the LVGL task. */
    light_command_queued(light,
                         ha_client_set_light(light->index, light->on,
                                             light->brightness),
                         light->on ? PEND_POWER | PEND_BRI : PEND_POWER);
}

void light_set_brightness_pct(light_ui_t *light, int pct, bool commit)
{
    if (pct < 0) {
        pct = 0;
    } else if (pct > 100) {
        pct = 100;
    }

    const bool on = pct > 0;
    if (on) {
        const int level = pct * 255 / 100;
        light->brightness = level < 1 ? 1 : level;
    } else {
        /* 0 means off (F2). The last level is kept for the next power-on;
         * an animation would only switch the bulb back on. */
        light_leave_fx(light);
    }
    light->on = on;

    if (on && light->local_fx != LOCAL_FX_NONE) {
        /* Brightness never stops a running FX: the slider sets its base,
         * which the engine uses from its next step. The FX owns the level
         * HA reports (Mic rhythm pulses it), so nothing goes pending; the
         * base is sent once now so a quiet room still sees the change. */
        const bool due = commit || light_realtime_due(light);
        if (commit) {
            light->last_realtime_send_ms = lv_tick_get();
        }
        if (due) {
            (void)ha_client_set_light(light->index, true, light->brightness);
        }
        if (!s_scene_applying) {
            s_active_scene = -1;
        }
        return;
    }

    const int bri = on ? light->brightness : 0;
    const uint8_t bits = on ? PEND_POWER | PEND_BRI : PEND_POWER;
    if (commit) {
        light->last_realtime_send_ms = lv_tick_get();
        light_command_queued(light, ha_client_set_light(light->index, on, bri),
                             bits);
    } else if (light_realtime_due(light)) {
        light_realtime_sent(light, ha_client_set_light(light->index, on, bri),
                            bits);
    }
}

/* White at a Kelvin value (moved from the v2.3 temperature slider). */
void light_set_kelvin(light_ui_t *light, int kelvin, bool commit)
{
    const int min_k =
        light->min_color_temp_k > 0 ? light->min_color_temp_k : 2700;
    const int max_k =
        light->max_color_temp_k > min_k ? light->max_color_temp_k : 6500;
    if (kelvin < min_k) {
        kelvin = min_k;
    } else if (kelvin > max_k) {
        kelvin = max_k;
    }

    light_leave_fx(light);
    light->color_temp_k = kelvin;
    light->color_mode = HA_COLOR_MODE_COLOR_TEMP;
    ui_theme_kelvin_to_rgb(kelvin, light->rgb);
    /* hue/sat follow, or the Color tab and pick_tab() read a stale hue. */
    rgb_to_hsv(light->rgb, &light->hue, &light->sat);
    light->effect[0] = '\0';
    light->on = true;
    const uint8_t bits =
        PEND_POWER | PEND_TEMP | PEND_EFFECT | light_restore_bits(light);
    if (commit) {
        light->last_realtime_send_ms = lv_tick_get();
        light_command_queued(light, light_send_temp(light, kelvin), bits);
    } else if (light_realtime_due(light)) {
        light_realtime_sent(light, light_send_temp(light, kelvin), bits);
    }
}

/* Full-saturation color at a hue (moved from the v2.3 HSV sliders). */
void light_set_hue(light_ui_t *light, int hue, bool commit)
{
    if (hue < 0) {
        hue = 0;
    } else if (hue > 359) {
        hue = 359;
    }

    light_leave_fx(light);
    light->hue = hue;
    light->sat = 100;
    const lv_color_t c = lv_color_hsv_to_rgb((uint16_t)hue, 100, 100);
    light->rgb[0] = c.red;
    light->rgb[1] = c.green;
    light->rgb[2] = c.blue;
    light->color_mode = HA_COLOR_MODE_RGB;
    light->effect[0] = '\0';
    light->on = true;
    const uint8_t bits =
        PEND_POWER | PEND_RGB | PEND_EFFECT | light_restore_bits(light);
    if (commit) {
        light->last_realtime_send_ms = lv_tick_get();
        light_command_queued(light, light_send_rgb(light), bits);
    } else if (light_realtime_due(light)) {
        light_realtime_sent(light, light_send_rgb(light), bits);
    }
}

/* Built-in bulb effect (moved from the v2.3 EFFECT buttons). No "none"
 * effect name is portable, so ending one sends the steady state instead.
 * PEND_EFFECT keeps the old effect name from flashing back for a tick. */
void light_bulb_effect(light_ui_t *light, const char *effect, bool white)
{
    light_leave_fx(light);
    light->on = true;
    if (effect != NULL && effect[0] != '\0') {
        if (light->bri_restore) {
            /* The effect command takes the light's current level, so the
             * user's level goes first (one slot ahead in the queue). */
            light_command_queued(light,
                                 ha_client_set_light(light->index, true,
                                                     light->brightness),
                                 PEND_POWER | PEND_BRI);
        }
        strlcpy(light->effect, effect, sizeof(light->effect));
        light_command_queued(
            light, ha_client_set_light_effect(light->index, light->effect),
            PEND_POWER | PEND_EFFECT);
        return;
    }

    light->effect[0] = '\0';
    if (white && light_supports_temp(light)) {
        light->color_mode = HA_COLOR_MODE_COLOR_TEMP;
        light_command_queued(light,
                             light_send_temp(light, light->color_temp_k),
                             PEND_POWER | PEND_TEMP | PEND_EFFECT |
                                 light_restore_bits(light));
    } else if (light_supports_rgb(light)) {
        light->color_mode = HA_COLOR_MODE_RGB;
        light_command_queued(light, light_send_rgb(light),
                             PEND_POWER | PEND_RGB | PEND_EFFECT |
                                 light_restore_bits(light));
    } else {
        light_command_queued(light,
                             ha_client_set_light(light->index, true,
                                                 light->brightness),
                             PEND_POWER | PEND_BRI);
    }
}

/* HA fx script (moved from the v2.3 SCENE button). PEND_SCRIPT keeps the
 * optimistic state until HA reports it (F7). */
void light_script_start(light_ui_t *light, ha_script_mode_t mode)
{
    light_stop_local_fx(light);
    s_active_scene = -1;
    if (light->script_running && light->script_mode == mode) {
        return;
    }
    if (ha_client_run_script(light->index, mode) == ESP_OK) {
        light->script_running = true;
        light->script_mode = mode;
        light_pend(light, PEND_SCRIPT, PEND_WINDOW_MS);
    }
}

void light_script_stop(light_ui_t *light)
{
    s_active_scene = -1;
    light_script_off(light);
}

/* Start a firmware animation (shared by the FX buttons and the scenes). The
 * user's brightness stays; only a light that is off or at 0 starts at 200. */
static void light_start_local_fx(light_ui_t *light, local_fx_mode_t mode)
{
    /* The engine owns colour and level from now on (the pull adopts
     * neither during an FX): a bit armed just before (a scene's colour)
     * could never match and would hide the FX pill behind "Sending...". */
    light->pend.mask &= (uint8_t)~(PEND_BRI | PEND_TEMP | PEND_RGB |
                                   PEND_EFFECT);
    light->pending = light->pend.mask != 0;
    if (!light->on || light->brightness <= 0) {
        light->brightness = 200;
    }
    light->local_fx = mode;
    light->on = true;
    light->color_mode = HA_COLOR_MODE_RGB;
    light->effect[0] = '\0';
    light->mic_env = 0.0f;
    light->mic_ref_db = 0.0f;
    light->last_fx_send_ms = 0;
    light->last_beat_ms = 0;
    if (light->cycle_fade_ms <= 0) {
        light->cycle_fade_ms = CYCLE_FADE_MS_DEFAULT;
    }
    if (mode == LOCAL_FX_RAINBOW) {
        memcpy(light->cycle_from_rgb, light->rgb, sizeof(light->rgb));
        light->cycle_step = cycle_next_index(light->cycle_mask, -1);
        memcpy(light->cycle_to_rgb, k_quick_palette[light->cycle_step],
               sizeof(light->cycle_to_rgb));
        light->cycle_fade_start_ms = lv_tick_get();
    }
    /* A running HA fx script would fight the local animation for the same
     * bulb, so switch it off first. */
    light_script_off(light);
}

fx_row_t light_fx_row(const light_ui_t *light)
{
    if (light->local_fx == LOCAL_FX_RAINBOW) {
        return FX_ROW_CYCLE;
    }
    if (light->local_fx == LOCAL_FX_MIC_RHYTHM) {
        return FX_ROW_MIC;
    }
    if (light->script_running) {
        return FX_ROW_HA;
    }
    if (light_bulb_effect_active(light)) {
        return FX_ROW_BULB;
    }
    return FX_ROW_OFF;
}

/* Effects panel rows, like the v2.3 SMART FX / SCENE / EFFECT buttons. */
void light_fx_select(light_ui_t *light, fx_row_t row, bool white)
{
    s_active_scene = -1;
    switch (row) {
    case FX_ROW_CYCLE:
    case FX_ROW_MIC: {
        const local_fx_mode_t mode =
            row == FX_ROW_CYCLE ? LOCAL_FX_RAINBOW : LOCAL_FX_MIC_RHYTHM;
        if (light->local_fx != mode) {
            light_start_local_fx(light, mode);
        }
        break;
    }
    case FX_ROW_HA:
        if (!light->script_running) {
            light_script_start(light, HA_SCRIPT_SCENE);
        }
        break;
    case FX_ROW_BULB:
        if (!light_bulb_effect_active(light) && light->effect_count > 0 &&
            light->effects[0][0] != '\0') {
            light_bulb_effect(light, light->effects[0], white);
        }
        break;
    default:
        light_stop_local_fx(light);
        light_script_stop(light);
        /* Off on a light that is on always sends the steady White/Color
         * state: some integrations report effect null while an effect
         * still runs, and the command is idempotent. */
        if (light->on) {
            light_bulb_effect(light, NULL, white);
        }
        break;
    }
}

/* Toggle one palette color in/out of the cycle (minimum two remain). */
bool light_cycle_toggle(light_ui_t *light, int chip)
{
    if (chip < 0 || chip >= CARD_QUICK_COLORS) {
        return false;
    }
    const uint8_t bit = (uint8_t)(1u << chip);
    if ((light->cycle_mask & bit) != 0) {
        if (cycle_mask_count(light->cycle_mask) <= 2) {
            return false; /* at least two colors must stay selected */
        }
        light->cycle_mask &= (uint8_t)~bit;
    } else {
        light->cycle_mask |= bit;
    }
    light->cycle_step = cycle_next_index(light->cycle_mask, -1);
    return true;
}

void light_set_cycle_fade(light_ui_t *light, int ms)
{
    if (ms < CYCLE_FADE_MS_MIN) {
        ms = CYCLE_FADE_MS_MIN;
    } else if (ms > CYCLE_FADE_MS_MAX) {
        ms = CYCLE_FADE_MS_MAX;
    }
    light->cycle_fade_ms = ms;
}

void light_set_mic_sensitivity(light_ui_t *light, int pct)
{
    if (pct < MIC_SENSITIVITY_MIN) {
        pct = MIC_SENSITIVITY_MIN;
    } else if (pct > MIC_SENSITIVITY_MAX) {
        pct = MIC_SENSITIVITY_MAX;
    }
    light->mic_sensitivity = pct;
}

const uint8_t *dash_cycle_rgb(int i)
{
    if (i < 0 || i >= CARD_QUICK_COLORS) {
        i = 0;
    }
    return k_quick_palette[i];
}

/* -55 .. -12 dBFS -> 0 .. 1 loudness for color and brightness mapping. */
static float dbfs_to_loudness(float dbfs)
{
    float level = (dbfs + 55.0f) / 43.0f;
    if (level < 0.0f) {
        level = 0.0f;
    } else if (level > 1.0f) {
        level = 1.0f;
    }
    return level;
}

/* MIC RHYTHM pulses around the user's level (0.6x quiet .. 1.4x loud)
 * instead of replacing it, so the brightness slider still sets how bright
 * the room is. While a finger drags it, base already is the dragged value. */
static int mic_level(int base, float loudness)
{
    const int level = (int)((float)base * (0.6f + 0.8f * loudness) + 0.5f);
    return level < 1 ? 1 : level > 255 ? 255 : level;
}

/* 10 Hz preview, throttled HA writes. Runs from the dashboard LVGL timer. */
static void update_local_light_fx(void)
{
    /* U5: only the levels snapshot, not the 2.2 KB feature struct. */
    audio_levels_t levels;

    bool any_mic = false;
    for (int i = 0; i < HA_LIGHT_COUNT; i++) {
        if (s_lights[i].local_fx == LOCAL_FX_MIC_RHYTHM) {
            any_mic = true;
            break;
        }
    }
    const bool have_audio = any_mic &&
                            audio_analysis_get_levels(&levels) == ESP_OK &&
                            levels.running;

    for (int i = 0; i < HA_LIGHT_COUNT; i++) {
        light_ui_t *light = &s_lights[i];
        if (light->local_fx == LOCAL_FX_NONE) {
            continue;
        }

        const uint32_t now = lv_tick_get();
        bool sent = false;

        if (light->local_fx == LOCAL_FX_MIC_RHYTHM) {
            const float avg = have_audio ? levels.dbfs_avg : -96.0f;
            if (light->mic_ref_db == 0.0f) {
                light->mic_ref_db = avg;
            }
            /* Fast attack, slow decay envelope for transient detection. */
            if (avg > light->mic_env) {
                light->mic_env = avg;
            } else {
                light->mic_env += (avg - light->mic_env) * 0.15f;
            }

            /* Sensitivity raises/lowers the noise gate and lowers the margin
             * over the rolling average. Quiet rooms send no packets at all. */
            const float sens = (float)light->mic_sensitivity;
            const float gate = MIC_GATE_DBFS + (55.0f - sens) * 0.3f;
            const float margin = 6.0f - sens * 0.04f;
            const bool held = (uint32_t)(now - light->last_beat_ms) >=
                              LOCAL_FX_BEAT_HOLD_MS;
            const bool beat = have_audio && avg > gate && held &&
                              (light->mic_env - light->mic_ref_db) > margin;

            if (beat) {
                light->last_beat_ms = now;
                light->cycle_step = cycle_next_index(light->cycle_mask,
                                                    light->cycle_step);
                memcpy(light->rgb, k_quick_palette[light->cycle_step],
                       sizeof(light->rgb));
                rgb_to_hsv(light->rgb, &light->hue, &light->sat);
                if ((uint32_t)(now - light->last_fx_send_ms) >=
                    LOCAL_FX_MIC_SEND_MS) {
                    light->last_fx_send_ms = now;
                    (void)ha_client_set_light_rgb_transition(
                        light->index, light->rgb[0], light->rgb[1],
                        light->rgb[2],
                        mic_level(light->brightness,
                                  dbfs_to_loudness(light->mic_env)),
                        1);
                    sent = true;
                }
            }
            light->mic_ref_db += (avg - light->mic_ref_db) * 0.1f;
        } else { /* LOCAL_FX_RAINBOW == COLOR CYCLE */
            /* Software crossfade: interpolate RGB from the previous color to
             * the next and push small steps so the bulb glides smoothly through
             * the whole gradient (the bulbs ignore HA's `transition` hint). */
            const uint32_t fade_ms = light->cycle_fade_ms > 0
                                         ? (uint32_t)light->cycle_fade_ms
                                         : (uint32_t)CYCLE_FADE_MS_DEFAULT;
            if (light->cycle_fade_start_ms == 0 ||
                (uint32_t)(now - light->cycle_fade_start_ms) >= fade_ms) {
                memcpy(light->cycle_from_rgb, light->cycle_to_rgb,
                       sizeof(light->cycle_from_rgb));
                light->cycle_step =
                    cycle_next_index(light->cycle_mask, light->cycle_step);
                memcpy(light->cycle_to_rgb, k_quick_palette[light->cycle_step],
                       sizeof(light->cycle_to_rgb));
                light->cycle_fade_start_ms = now;
            }

            const uint32_t elapsed =
                (uint32_t)(now - light->cycle_fade_start_ms);
            float t = fade_ms > 0 ? (float)elapsed / (float)fade_ms : 1.0f;
            if (t > 1.0f) {
                t = 1.0f;
            }
            for (int c = 0; c < 3; c++) {
                light->rgb[c] = (uint8_t)(
                    (float)light->cycle_from_rgb[c] +
                    ((float)light->cycle_to_rgb[c] -
                     (float)light->cycle_from_rgb[c]) *
                        t +
                    0.5f);
            }
            rgb_to_hsv(light->rgb, &light->hue, &light->sat);

            if ((uint32_t)(now - light->last_fx_send_ms) >=
                LOCAL_FX_CYCLE_STEP_MS) {
                light->last_fx_send_ms = now;
                /* The user's level, unchanged (no floor). */
                (void)ha_client_set_light_rgb_transition(
                    light->index, light->rgb[0], light->rgb[1], light->rgb[2],
                    light->brightness, 0);
                sent = true;
            }
        }

        light->on = true;

        /* 10 Hz local preview; the HA echo is ignored while the animation is
         * active (see light_pull()). */
        if (sent) {
            home_tile_render(i);
            room_render(i);
        }
    }
}

static void sublight_pull(sublight_t *sub);

static void update_lights(void)
{
    for (int i = 0; i < HA_LIGHT_COUNT; i++) {
        light_pull(&s_lights[i]);
        light_refresh(&s_lights[i]);
    }
    for (int i = 0; i < HA_SUBLIGHT_COUNT; i++) {
        sublight_pull(&s_sublights[i]);
        room_render_bulb(i);
    }
}

/* F1: everything that would switch a light back on stops first, the
 * firmware FX and a running HA script. */
void dash_all_off(void)
{
    for (int i = 0; i < HA_LIGHT_COUNT; i++) {
        light_ui_t *light = &s_lights[i];
        light_leave_fx(light);
        light->on = false;
        light_command_queued(light,
                             ha_client_set_light(i, false, light->brightness),
                             PEND_POWER);
        light_refresh(light);
    }
}

/* ------------------------------------------------------------------------- */
/* Scenes (docs/UI_V3_SPEC.md section 7)                                     */
/* ------------------------------------------------------------------------- */

/* USER-EDITABLE: the five home scenes. Rooms in tile order (Quincho, Living,
 * Cuarto, DJ). Per room: on, brightness %, Kelvin (white) or 0 + hue (full
 * saturation color), and an optional firmware animation started after the
 * color. The names must stay short enough for a 185 px button. */
#define SCENE_OFF {false, 0, 0, 0, LOCAL_FX_NONE}
#define SCENE_WHITE(pct, k) {true, (pct), (k), 0, LOCAL_FX_NONE}
#define SCENE_HUE(pct, h) {true, (pct), 0, (h), LOCAL_FX_NONE}
#define SCENE_HUE_FX(pct, h, fx) {true, (pct), 0, (h), (fx)}

static const dash_scene_t k_scenes[DASH_SCENE_COUNT] = {
    {"Bright",
     {SCENE_WHITE(100, 4000), SCENE_WHITE(100, 4000), SCENE_WHITE(100, 4000),
      SCENE_WHITE(100, 4000)}},
    {"Asado",
     {SCENE_WHITE(100, 2700), SCENE_WHITE(50, 2700), SCENE_OFF, SCENE_OFF}},
    {"Movie",
     {SCENE_OFF, SCENE_WHITE(15, 2700), SCENE_OFF, SCENE_HUE(20, 250)}},
    {"Party",
     {SCENE_HUE_FX(80, 320, LOCAL_FX_RAINBOW), SCENE_HUE(60, 275), SCENE_OFF,
      SCENE_HUE_FX(100, 188, LOCAL_FX_MIC_RHYTHM)}},
    {"Night",
     {SCENE_OFF, SCENE_OFF, SCENE_WHITE(8, 2700), SCENE_OFF}},
};

const dash_scene_t *dash_scene(int k)
{
    if (k < 0 || k >= DASH_SCENE_COUNT) {
        return NULL;
    }
    return &k_scenes[k];
}

int dash_active_scene(void)
{
    return s_active_scene;
}

/* Every command goes through the HA worker queue; nothing blocks here. */
void dash_scene_apply(int k)
{
    const dash_scene_t *scene = dash_scene(k);
    if (scene == NULL) {
        return;
    }

    s_scene_applying = true;
    for (int i = 0; i < HA_LIGHT_COUNT; i++) {
        light_ui_t *light = &s_lights[i];
        const dash_scene_room_t *room = &scene->room[i];

        /* F1: a room the scene turns off, or gives another colour, leaves
         * its HA script; the local FX stops unless the scene keeps it. */
        if (!room->on || light->local_fx != room->fx) {
            light_stop_local_fx(light);
        }
        light_script_off(light);
        if (!room->on) {
            light->on = false;
            light_command_queued(
                light, ha_client_set_light(i, false, light->brightness),
                PEND_POWER);
            light_refresh(light);
            continue;
        }

        const int bri = room->pct * 255 / 100;
        light->brightness = bri < 1 ? 1 : bri;
        light->on = true;
        light->effect[0] = '\0';

        /* Colour and level go in one command, so a light that is off never
         * comes on at its old state first. */
        esp_err_t err;
        uint8_t bits = PEND_POWER | PEND_BRI;
        if (room->kelvin > 0) {
            light->color_temp_k = room->kelvin;
            ui_theme_kelvin_to_rgb(light->color_temp_k, light->rgb);
            rgb_to_hsv(light->rgb, &light->hue, &light->sat);
            if (light_supports_temp(light)) {
                light->color_mode = HA_COLOR_MODE_COLOR_TEMP;
                err = ha_client_set_light_temp_brightness(
                    i, light->color_temp_k, light->brightness);
                bits |= PEND_TEMP | PEND_EFFECT;
            } else if (light_supports_rgb(light)) {
                light->color_mode = HA_COLOR_MODE_RGB;
                err = ha_client_set_light_rgb_brightness(
                    i, light->rgb[0], light->rgb[1], light->rgb[2],
                    light->brightness);
                bits |= PEND_RGB | PEND_EFFECT;
            } else {
                err = ha_client_set_light(i, true, light->brightness);
            }
        } else {
            const lv_color_t c =
                lv_color_hsv_to_rgb((uint16_t)room->hue, 100, 100);
            light->rgb[0] = c.red;
            light->rgb[1] = c.green;
            light->rgb[2] = c.blue;
            light->hue = room->hue;
            light->sat = 100;
            if (light_supports_rgb(light)) {
                light->color_mode = HA_COLOR_MODE_RGB;
                err = ha_client_set_light_rgb_brightness(
                    i, light->rgb[0], light->rgb[1], light->rgb[2],
                    light->brightness);
                bits |= PEND_RGB | PEND_EFFECT;
            } else {
                err = ha_client_set_light(i, true, light->brightness);
            }
        }
        light_command_queued(light, err, bits);

        if (room->fx != LOCAL_FX_NONE && light->local_fx != room->fx) {
            light_start_local_fx(light, room->fx);
        }
        light_refresh(light);
    }
    s_scene_applying = false;
    s_active_scene = k;
}

light_ui_t *dash_light(int index)
{
    if (index < 0 || index >= HA_LIGHT_COUNT) {
        return NULL;
    }
    return &s_lights[index];
}

const char *dash_room_name(int index)
{
    return (index >= 0 && index < HA_LIGHT_COUNT) ? k_room_names[index] : "";
}

const char *dash_room_members(int index)
{
    return (index >= 0 && index < HA_LIGHT_COUNT) ? k_room_members[index] : "";
}

static void diagnostics_clicked_cb(lv_event_t *e)
{
    (void)e;
    const esp_err_t err = app_manager_request("diagnostics");
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "diagnostics request failed: %s", esp_err_to_name(err));
    }
}

static void back_clicked_cb(lv_event_t *e)
{
    (void)e;
    detail_request_close();
}

/* ------------------------------------------------------------------------- */
/* Detail views                                                              */
/* ------------------------------------------------------------------------- */

static void add_detail_header(lv_obj_t *detail, const char *title)
{
    make_button(detail, LV_SYMBOL_LEFT, 28, 16, 56, 42, &lv_font_montserrat_20,
                back_clicked_cb, NULL, NULL);
    ui_theme_label(detail, title, &lv_font_montserrat_28, COLOR_TEXT, 100, 22);
}

static void build_clock_detail(lv_obj_t *detail)
{
    lv_obj_t *card = dash_card(detail, 28, 76, 968, 504);
    ui_theme_accent_bar(card, UI_COLOR_CYAN);

    /* Left column: local time & NTP. */
    lv_obj_t *left = make_panel(card, 24, 16, 430, 472, UI_COLOR_CARD_ALT);
    ui_theme_label(left, "LOCAL TIME & NTP", &lv_font_montserrat_14,
                   COLOR_ACCENT, 20, 14);
    s_ui.clock_detail.time = ui_theme_label(left, "--:--:--",
                                            &lv_font_montserrat_48, COLOR_TEXT,
                                            20, 46);
    s_ui.clock_detail.date = ui_theme_label(left, "waiting for NTP",
                                            &lv_font_montserrat_20, COLOR_TEXT,
                                            20, 140);
    lv_obj_set_width(s_ui.clock_detail.date, 390);
    lv_label_set_long_mode(s_ui.clock_detail.date, LV_LABEL_LONG_WRAP);
    s_ui.clock_detail.tz = ui_theme_label(left, "TZ: " CONFIG_APP_TIMEZONE,
                                          &lv_font_montserrat_20, COLOR_MUTED,
                                          20, 196);
    s_ui.clock_detail.sync_pill = ui_theme_pill(
        left, "WAIT NTP", tint(COLOR_AMBER, 5), COLOR_AMBER, COLOR_AMBER, 20,
        234, 26, &s_ui.clock_detail.sync_label);
    lv_obj_t *ntp_note = ui_theme_label(
        left,
        "SNTP polls pool.ntp.org. The dashboard shows 'not synced' until\n"
        "the system clock is valid; it never displays 1970.",
        &lv_font_montserrat_14, COLOR_DIM, 20, 296);
    lv_obj_set_width(ntp_note, 390);
    lv_label_set_long_mode(ntp_note, LV_LABEL_LONG_WRAP);

    /* Right column: configurable quick timer & speaker alarm. */
    lv_obj_t *right = make_panel(card, 474, 16, 470, 472, UI_COLOR_CARD_ALT);
    ui_theme_label(right, "QUICK TIMER  /  ALARM", &lv_font_montserrat_14,
                   COLOR_ACCENT, 20, 14);
    s_ui.clock_detail.timer_display =
        ui_theme_label(right, "05:00", &lv_font_montserrat_48, COLOR_TEXT, 20,
                       34);
    s_ui.clock_detail.timer_pill = ui_theme_pill(
        right, "READY", tint(COLOR_GREEN, 5), COLOR_GREEN, COLOR_GREEN, 320, 44,
        24, &s_ui.clock_detail.timer_pill_label);
    s_ui.clock_detail.timer_bar =
        make_meter(right, 20, 94, 430, 10, COLOR_AMBER);

    static const int add_minutes[4] = { 1, 5, 10, 15 };
    for (int i = 0; i < 4; i++) {
        char label[12];
        snprintf(label, sizeof(label), "+%d MIN", add_minutes[i]);
        make_button(right, label, 20 + i * 110, 116, 100, 40,
                    &lv_font_montserrat_14, timer_preset_cb,
                    TIMER_CTX(0, add_minutes[i]), NULL);
    }

    static const int set_minutes[4] = { 1, 3, 5, 10 };
    for (int i = 0; i < 4; i++) {
        char label[12];
        snprintf(label, sizeof(label), "%d MIN", set_minutes[i]);
        make_button(right, label, 20 + i * 110, 164, 100, 40,
                    &lv_font_montserrat_14, timer_preset_cb,
                    TIMER_CTX(1, set_minutes[i]), NULL);
    }

    make_button(right, "-30s", 20, 212, 136, 38, &lv_font_montserrat_14,
                timer_fine_cb, TIMER_CTX(0, -30), NULL);
    make_button(right, "+30s", 166, 212, 136, 38, &lv_font_montserrat_14,
                timer_fine_cb, TIMER_CTX(0, 30), NULL);
    make_button(right, "CLEAR", 312, 212, 136, 38, &lv_font_montserrat_14,
                timer_fine_cb, TIMER_CTX(0, 0), NULL);

    /* Row 4: audible alarm level, applied live to the speaker. */
    ui_theme_label(right, "ALARM VOLUME", &lv_font_montserrat_14, COLOR_DIM, 20,
                   260);
    int alarm_volume;
    portENTER_CRITICAL(&s_kitchen_lock);
    alarm_volume = s_kitchen_timer.alarm_volume_pct;
    portEXIT_CRITICAL(&s_kitchen_lock);
    if (alarm_volume < 20) {
        alarm_volume = 20;
    } else if (alarm_volume > 100) {
        alarm_volume = 100;
    }
    s_ui.clock_detail.timer_vol_label =
        ui_theme_label(right, "90%", &lv_font_montserrat_14, COLOR_ACCENT, 350,
                       260);
    lv_obj_set_width(s_ui.clock_detail.timer_vol_label, 100);
    lv_obj_set_style_text_align(s_ui.clock_detail.timer_vol_label,
                                LV_TEXT_ALIGN_RIGHT, 0);
    lv_label_set_text_fmt(s_ui.clock_detail.timer_vol_label, "%d%%",
                          alarm_volume);
    s_ui.clock_detail.timer_vol_slider =
        make_slider(right, 20, 282, 430, 18, 20, 100, alarm_volume,
                    timer_vol_slider_cb, NULL);

    /* Row 5: transport and a quick bell check. */
    s_timer_action_state = -1;
    s_ui.clock_detail.timer_action_btn =
        make_button(right, "START", 20, 316, 280, 58, &lv_font_montserrat_20,
                    timer_action_cb, NULL,
                    &s_ui.clock_detail.timer_action_label);
    s_ui.clock_detail.timer_reset_btn =
        make_button(right, "RESET", 314, 316, 136, 58, &lv_font_montserrat_20,
                    timer_reset_cb, NULL, NULL);

    s_ui.clock_detail.timer_test_btn =
        make_button(right, LV_SYMBOL_BELL "  TEST BELL", 20, 386, 430, 56,
                    &lv_font_montserrat_14, timer_test_bell_cb, NULL, NULL);
}

static lv_obj_t *make_centered_label(lv_obj_t *parent, const char *text,
                                     const lv_font_t *font, uint32_t color,
                                     int x, int y, int w)
{
    lv_obj_t *label = ui_theme_label(parent, text, font, color, x, y);
    lv_obj_set_width(label, w);
    lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, 0);
    return label;
}

static void build_weather_detail(lv_obj_t *detail)
{
    /* Fresh icon objects: force the next update_weather() to draw them. */
    memset(s_hourly_cond, 0, sizeof(s_hourly_cond));
    memset(s_daily_cond, 0, sizeof(s_daily_cond));

    lv_obj_t *card = dash_card(detail, 28, 76, 968, 504);
    ui_theme_accent_bar(card, UI_COLOR_CYAN);

    /* Top row: current conditions hero + telemetry. */
    lv_obj_t *hero = make_panel(card, 20, 12, 480, 114, UI_COLOR_ELEVATED);
    s_ui.weather_detail.icon =
        ui_theme_weather_icon_create(hero, 16, 12, 90, UI_WX_HERO);
    s_ui.weather_detail.value = ui_theme_label(hero, "--",
                                               &lv_font_montserrat_48,
                                               COLOR_TEXT, 124, 10);
    s_ui.weather_detail.condition = ui_theme_label(hero, "Not configured",
                                                   &lv_font_montserrat_20,
                                                   COLOR_TEXT, 126, 64);
    s_ui.weather_detail.entity = ui_theme_label(hero,
                                                "Entity: entity not set",
                                                &lv_font_montserrat_14,
                                                COLOR_MUTED, 126, 90);
    lv_obj_set_width(s_ui.weather_detail.entity, 210);
    lv_label_set_long_mode(s_ui.weather_detail.entity, LV_LABEL_LONG_DOT);
    s_ui.weather_detail.pill = ui_theme_pill(
        hero, "HA OFFLINE", tint(COLOR_RED, 5), COLOR_RED, COLOR_RED, 350, 16,
        24, &s_ui.weather_detail.pill_label);

    lv_obj_t *hum = make_panel(card, 514, 12, 136, 114, UI_COLOR_CARD_ALT);
    ui_theme_label(hum, "HUMIDITY", &lv_font_montserrat_14, COLOR_DIM, 14, 10);
    s_ui.weather_detail.humidity =
        ui_theme_label(hum, "--", &lv_font_montserrat_28, COLOR_ACCENT, 14, 42);

    lv_obj_t *wind = make_panel(card, 660, 12, 136, 114, UI_COLOR_CARD_ALT);
    ui_theme_label(wind, "WIND", &lv_font_montserrat_14, COLOR_DIM, 14, 10);
    s_ui.weather_detail.wind =
        ui_theme_label(wind, "--", &lv_font_montserrat_20, COLOR_GREEN, 14, 46);

    lv_obj_t *press = make_panel(card, 806, 12, 136, 114, UI_COLOR_CARD_ALT);
    ui_theme_label(press, "PRESSURE", &lv_font_montserrat_14, COLOR_DIM, 14, 10);
    s_ui.weather_detail.pressure =
        ui_theme_label(press, "--", &lv_font_montserrat_20, COLOR_AMBER, 14, 46);

    /* Middle row: today's hourly forecast. */
    lv_obj_t *mid = make_panel(card, 20, 140, 928, 164, UI_COLOR_CARD_ALT);
    ui_theme_label(mid, "TODAY'S FORECAST", &lv_font_montserrat_14,
                   COLOR_ACCENT, 14, 8);
    s_ui.weather_detail.hourly_note =
        ui_theme_label(mid, "Every 3 hours (18h span)", &lv_font_montserrat_14,
                       COLOR_MUTED, 600, 8);
    lv_obj_set_width(s_ui.weather_detail.hourly_note, 314);
    lv_obj_set_style_text_align(s_ui.weather_detail.hourly_note,
                                LV_TEXT_ALIGN_RIGHT, 0);

    for (int i = 0; i < HA_FORECAST_HOURLY_COUNT; i++) {
        lv_obj_t *slot =
            make_panel(mid, 12 + i * 152, 32, 144, 122, UI_COLOR_ELEVATED);
        s_ui.weather_detail.hourly_time[i] =
            make_centered_label(slot, "--:--", &lv_font_montserrat_14,
                                COLOR_ACCENT, 0, 6, 144);
        s_ui.weather_detail.hourly_icon[i] =
            ui_theme_weather_icon_create(slot, 48, 26, 48, UI_WX_STATIC);
        s_ui.weather_detail.hourly_temp[i] =
            make_centered_label(slot, "--", &lv_font_montserrat_20, COLOR_TEXT,
                                0, 76, 144);
        s_ui.weather_detail.hourly_sub[i] =
            make_centered_label(slot, "--", &lv_font_montserrat_14, COLOR_MUTED,
                                0, 100, 144);
    }

    /* Bottom row: next 7 days. */
    lv_obj_t *bot = make_panel(card, 20, 314, 928, 176, UI_COLOR_CARD_ALT);
    ui_theme_label(bot, "7-DAY OUTLOOK", &lv_font_montserrat_14, COLOR_ACCENT,
                   14, 8);

    for (int i = 0; i < HA_FORECAST_DAILY_COUNT; i++) {
        lv_obj_t *col =
            make_panel(bot, 12 + i * 130, 32, 122, 134, UI_COLOR_ELEVATED);
        s_ui.weather_detail.daily_day[i] = make_centered_label(
            col, i == 0 ? "TODAY" : "--", &lv_font_montserrat_14,
            i == 0 ? COLOR_AMBER : COLOR_TEXT, 0, 6, 122);
        s_ui.weather_detail.daily_icon[i] =
            ui_theme_weather_icon_create(col, 39, 26, 44, UI_WX_STATIC);
        s_ui.weather_detail.daily_hi[i] =
            make_centered_label(col, "--", &lv_font_montserrat_20, COLOR_TEXT,
                                0, 74, 122);
        s_ui.weather_detail.daily_lo[i] =
            make_centered_label(col, "Low --", &lv_font_montserrat_14,
                                COLOR_MUTED, 0, 102, 122);
    }
}

static void build_status_detail(lv_obj_t *detail)
{
    lv_obj_t *net = dash_card(detail, 38, 96, 460, 430);
    ui_theme_accent_bar(net, UI_COLOR_CYAN);
    ui_theme_label(net, "NETWORK", &lv_font_montserrat_20, COLOR_ACCENT, 24, 18);
    s_ui.status_detail.wifi = ui_theme_label(net, "initializing...",
                                             &lv_font_montserrat_28, COLOR_AMBER,
                                             24, 52);
    s_ui.status_detail.bars = ui_theme_wifi_bars_create(net, 404, 54);
    s_ui.status_detail.ip = ui_theme_label(net, "IP: ---",
                                           &lv_font_montserrat_20, COLOR_TEXT,
                                           24, 96);
    s_ui.status_detail.rssi = ui_theme_label(net, "RSSI: 0 dBm",
                                             &lv_font_montserrat_20,
                                             COLOR_TEXT, 24, 128);
    s_ui.status_detail.retries = ui_theme_label(net, "Retries: 0",
                                                &lv_font_montserrat_14,
                                                COLOR_MUTED, 24, 160);
    ui_theme_label(net, "FREE HEAP", &lv_font_montserrat_14, COLOR_DIM, 24, 194);
    s_ui.status_detail.heap_bar = make_meter(net, 24, 214, 412, 14,
                                             UI_COLOR_CYAN);
    s_ui.status_detail.heap = ui_theme_label(net, "Internal -- KB  /  PSRAM -- KB",
                                             &lv_font_montserrat_14,
                                             COLOR_MUTED, 24, 236);
    lv_obj_set_width(s_ui.status_detail.heap, 412);
    lv_label_set_long_mode(s_ui.status_detail.heap, LV_LABEL_LONG_WRAP);
    ui_theme_label(net,
                   "Wi-Fi comes from the ESP32-C6 over SDIO.\n"
                   "RSSI is sampled every 2 s by wifi_probe.",
                   &lv_font_montserrat_14, COLOR_DIM, 24, 288);

    lv_obj_t *audio = dash_card(detail, 526, 96, 460, 430);
    ui_theme_accent_bar(audio, UI_COLOR_PURPLE);
    ui_theme_label(audio, "AUDIO  /  ES7210", &lv_font_montserrat_20,
                   COLOR_ACCENT, 24, 18);

    ui_theme_label(audio, "L", &lv_font_montserrat_14, COLOR_TEXT, 24, 56);
    s_ui.status_detail.bar_l = make_meter(audio, 52, 58, 260, 16, COLOR_ACCENT);
    s_ui.status_detail.dbfs_l = ui_theme_label(audio, "-- dBFS",
                                               &lv_font_montserrat_14,
                                               COLOR_TEXT, 330, 54);

    ui_theme_label(audio, "R", &lv_font_montserrat_14, COLOR_TEXT, 24, 96);
    s_ui.status_detail.bar_r = make_meter(audio, 52, 98, 260, 16, UI_COLOR_PURPLE);
    s_ui.status_detail.dbfs_r = ui_theme_label(audio, "-- dBFS",
                                               &lv_font_montserrat_14,
                                               COLOR_TEXT, 330, 94);

    lv_obj_t *avg = make_panel(audio, 24, 140, 196, 76, UI_COLOR_CARD_ALT);
    ui_theme_label(avg, "AVG", &lv_font_montserrat_14, COLOR_MUTED, 14, 8);
    s_ui.status_detail.dbfs_avg = ui_theme_label(avg, "-- dBFS",
                                                 &lv_font_montserrat_28,
                                                 COLOR_GREEN, 14, 30);
    lv_obj_t *peak = make_panel(audio, 240, 140, 196, 76, UI_COLOR_CARD_ALT);
    ui_theme_label(peak, "PEAK", &lv_font_montserrat_14, COLOR_MUTED, 14, 8);
    s_ui.status_detail.dbfs_peak = ui_theme_label(peak, "-- dBFS",
                                                  &lv_font_montserrat_28,
                                                  COLOR_AMBER, 14, 30);

    make_button(audio, "OPEN DIAGNOSTICS", 24, 242, 300, 60,
                &lv_font_montserrat_20, diagnostics_clicked_cb, NULL, NULL);
    ui_theme_label(audio, "Relative dBFS only; not calibrated dB SPL.",
                   &lv_font_montserrat_14, COLOR_DIM, 24, 322);
}

/* ------------------------------------------------------------------------- */
/* Member bulbs (Quincho 4 bondis / Living 2 veladores, spec 6.3)            */
/* ------------------------------------------------------------------------- */

sublight_t *dash_sublight(int sub_index)
{
    if (sub_index < 0 || sub_index >= HA_SUBLIGHT_COUNT) {
        return NULL;
    }
    return &s_sublights[sub_index];
}

int dash_room_bulb_first(int room)
{
    return room == 1 ? HA_SUBLIGHT_LIVING_FIRST : 0;
}

int dash_room_bulb_count(int room)
{
    return room == 0   ? HA_SUBLIGHT_QUINCHO_COUNT
           : room == 1 ? HA_SUBLIGHT_LIVING_COUNT
                       : 0;
}

const char *dash_sublight_name(int sub_index)
{
    return ha_client_sublight_default_name(sub_index);
}

bool sublight_supports_rgb(const sublight_t *sub)
{
    return (sub->color_modes &
            (HA_COLOR_MODE_HS | HA_COLOR_MODE_RGB | HA_COLOR_MODE_XY |
             HA_COLOR_MODE_RGBW | HA_COLOR_MODE_RGBWW)) != 0;
}

bool sublight_supports_temp(const sublight_t *sub)
{
    return (sub->color_modes & HA_COLOR_MODE_COLOR_TEMP) != 0 &&
           sub->max_color_temp_k > sub->min_color_temp_k;
}

/* Logic defaults for every member bulb (split out of the v2.3 bulbs
 * screen builder, section 8.1). */
static void sublight_state_init(void)
{
    memset(s_sublights, 0, sizeof(s_sublights));
    for (int i = 0; i < HA_SUBLIGHT_COUNT; i++) {
        sublight_t *sub = &s_sublights[i];
        sub->sub_index = i;
        sub->on = false;
        sub->brightness = 200;
        sub->color_modes = HA_COLOR_MODE_BRIGHTNESS;
        sub->min_color_temp_k = 2700;
        sub->max_color_temp_k = 6500;
        sub->color_temp_k = 4000;
        sub->hue = 30;
        ui_theme_kelvin_to_rgb(4000, sub->rgb);
        rgb_to_hsv(sub->rgb, NULL, &sub->sat);
    }
}

/* Adopt HA's state of one bulb (the v2.3 sublight_refresh logic part), per
 * field as light_pull() (F5); nothing while a finger drags. */
static void sublight_pull(sublight_t *sub)
{
    ha_light_state_t state;
    const uint32_t now = lv_tick_get();
    sub->available =
        ha_client_get_sublight(sub->sub_index, &state) && state.available;

    if (sub->available) {
        if (state.color_modes != 0) {
            sub->color_modes = state.color_modes;
        }
        if (state.min_color_temp_k > 0) {
            sub->min_color_temp_k = state.min_color_temp_k;
        }
        if (state.max_color_temp_k > 0) {
            sub->max_color_temp_k = state.max_color_temp_k;
        }
        pend_settle(&sub->pend, &state, now);
        const uint8_t mask = sub->pend.mask;
        if (!sub->dragging) {
            if ((mask & PEND_POWER) == 0) {
                sub->on = state.on;
            }
            if ((mask & PEND_BRI) == 0) {
                sub->brightness = state.brightness;
            }
            if ((mask & PEND_TEMP) == 0 && state.color_temp_k > 0) {
                sub->color_temp_k = state.color_temp_k;
            }
            if ((mask & PEND_RGB) == 0) {
                memcpy(sub->rgb, state.rgb, sizeof(sub->rgb));
                rgb_to_hsv(sub->rgb, &sub->hue, &sub->sat);
            }
            if ((mask & (PEND_TEMP | PEND_RGB)) == 0 && state.color_mode != 0) {
                sub->color_mode = state.color_mode;
            }
        }
    } else if ((int32_t)(now - sub->pend.until_ms) >= 0) {
        sub->pend.mask = 0;
    }
    sub->pending = sub->pend.mask != 0;
}

static void sublight_pend(sublight_t *sub, uint8_t bits, uint32_t window_ms)
{
    pend_t *p = &sub->pend;
    ha_light_state_t state;
    memset(&state, 0, sizeof(state));
    (void)ha_client_get_sublight(sub->sub_index, &state);
    pend_settle(p, &state, lv_tick_get()); /* as light_pend */
    if ((bits & PEND_POWER) != 0) {
        p->on = sub->on;
    }
    if ((bits & PEND_BRI) != 0) {
        p->brightness = sub->brightness;
    }
    if ((bits & PEND_TEMP) != 0) {
        p->kelvin = sub->color_temp_k;
    }
    if ((bits & PEND_RGB) != 0) {
        memcpy(p->rgb, sub->rgb, sizeof(p->rgb));
    }
    pend_stamp(p, bits, &state);
    pend_arm(p, bits, window_ms);
    sub->pending = true;
}

/* Throttled drag update: at most one command every 130 ms. */
static bool sublight_realtime_due(sublight_t *sub)
{
    const uint32_t now = lv_tick_get();
    if ((uint32_t)(now - sub->last_send_ms) < REALTIME_SLIDER_INTERVAL_MS) {
        return false;
    }
    sub->last_send_ms = now;
    return true;
}

/* A drag send stays pending for 2.5 s (F4, as the group light). */
static void sublight_realtime_sent(sublight_t *sub, esp_err_t err,
                                   uint8_t bits)
{
    if (err == ESP_OK) {
        sublight_pend(sub, bits, PEND_REALTIME_MS);
    }
}

static void sublight_mark_sent(sublight_t *sub, esp_err_t err, uint8_t bits)
{
    if (err == ESP_OK) {
        sublight_pend(sub, bits, PEND_WINDOW_MS);
    }
    /* A manual change on any bulb clears the scene ring too (8.5). */
    if (!s_scene_applying) {
        s_active_scene = -1;
    }
}

/* A bulb edit would be overwritten by the group's firmware FX or HA script
 * on its next step (both drive the whole group), so they stop first. */
static void sublight_stop_group_fx(const sublight_t *sub)
{
    light_leave_fx(
        &s_lights[sub->sub_index < HA_SUBLIGHT_LIVING_FIRST ? 0 : 1]);
}

void sublight_toggle_power(sublight_t *sub)
{
    sublight_stop_group_fx(sub);
    sub->on = !sub->on;
    if (sub->on && sub->brightness * 100 < 5 * 255) {
        sub->brightness = 153; /* as the room power: a usable 60 % */
    }
    sub->last_send_ms = lv_tick_get();
    sublight_mark_sent(
        sub, ha_client_set_sublight(sub->sub_index, sub->on, sub->brightness),
        sub->on ? PEND_POWER | PEND_BRI : PEND_POWER);
}

void sublight_set_brightness_pct(sublight_t *sub, int pct, bool commit)
{
    if (pct < 0) {
        pct = 0;
    } else if (pct > 100) {
        pct = 100;
    }
    sublight_stop_group_fx(sub);
    const bool on = pct > 0;
    if (on) {
        const int level = pct * 255 / 100;
        sub->brightness = level < 1 ? 1 : level;
    }
    sub->on = on; /* 0 means off (F2); the last level stays for power-on */

    const int bri = on ? sub->brightness : 0;
    const uint8_t bits = on ? PEND_POWER | PEND_BRI : PEND_POWER;
    if (commit) {
        sub->last_send_ms = lv_tick_get();
        sublight_mark_sent(sub, ha_client_set_sublight(sub->sub_index, on, bri),
                           bits);
    } else if (sublight_realtime_due(sub)) {
        sublight_realtime_sent(
            sub, ha_client_set_sublight(sub->sub_index, on, bri), bits);
    }
}

void sublight_set_kelvin(sublight_t *sub, int kelvin, bool commit)
{
    const int min_k = sub->min_color_temp_k > 0 ? sub->min_color_temp_k : 2700;
    const int max_k =
        sub->max_color_temp_k > min_k ? sub->max_color_temp_k : 6500;
    if (kelvin < min_k) {
        kelvin = min_k;
    } else if (kelvin > max_k) {
        kelvin = max_k;
    }
    sublight_stop_group_fx(sub);
    sub->color_temp_k = kelvin;
    sub->color_mode = HA_COLOR_MODE_COLOR_TEMP;
    ui_theme_kelvin_to_rgb(kelvin, sub->rgb);
    rgb_to_hsv(sub->rgb, &sub->hue, &sub->sat);
    sub->on = true;
    const uint8_t bits = PEND_POWER | PEND_TEMP;
    if (commit) {
        sub->last_send_ms = lv_tick_get();
        sublight_mark_sent(
            sub, ha_client_set_sublight_temp(sub->sub_index, kelvin), bits);
    } else if (sublight_realtime_due(sub)) {
        sublight_realtime_sent(
            sub, ha_client_set_sublight_temp(sub->sub_index, kelvin), bits);
    }
}

void sublight_set_hue(sublight_t *sub, int hue, bool commit)
{
    if (hue < 0) {
        hue = 0;
    } else if (hue > 359) {
        hue = 359;
    }
    sublight_stop_group_fx(sub);
    sub->hue = hue;
    sub->sat = 100;
    const lv_color_t c = lv_color_hsv_to_rgb((uint16_t)hue, 100, 100);
    sub->rgb[0] = c.red;
    sub->rgb[1] = c.green;
    sub->rgb[2] = c.blue;
    sub->color_mode = HA_COLOR_MODE_RGB;
    sub->on = true;
    const uint8_t bits = PEND_POWER | PEND_RGB;
    if (commit) {
        sub->last_send_ms = lv_tick_get();
        sublight_mark_sent(sub,
                           ha_client_set_sublight_rgb(sub->sub_index,
                                                      sub->rgb[0], sub->rgb[1],
                                                      sub->rgb[2]),
                           bits);
    } else if (sublight_realtime_due(sub)) {
        sublight_realtime_sent(sub,
                               ha_client_set_sublight_rgb(sub->sub_index,
                                                          sub->rgb[0],
                                                          sub->rgb[1],
                                                          sub->rgb[2]),
                               bits);
    }
}

/* 14.1 R6: motion runs only with Settings "Animations" on and the display
 * on. Polled every tick (one compare); a change deletes or re-arms the
 * loops through the screens' own refresh paths. */
static bool motion_wanted(void)
{
    return settings_animations() && !app_manager_idle_display_off();
}

static void motion_refresh_all(void)
{
    home_motion_refresh();
    room_motion_refresh();
    if (s_ui.weather_detail.icon != NULL) {
        ui_theme_weather_icon_set(s_ui.weather_detail.icon,
                                  s_weather_condition, ui3_motion_on());
    }
}

static void motion_sync(void)
{
    const bool on = motion_wanted();
    if (on != ui3_motion_on()) {
        ui3_motion_set(on);
        ESP_LOGI(TAG, "motion %s", on ? "on" : "off");
        motion_refresh_all();
    }
}

static void detail_close_now(void)
{
    if (s_ui.detail == NULL) {
        return;
    }

    lv_obj_t *detail = s_ui.detail;
    s_ui.detail = NULL;
    s_ui.screen = SCREEN_HOME;

    /* One memset per handle group (section 8.2). */
    memset(&s_ui.clock_detail, 0, sizeof(s_ui.clock_detail));
    memset(&s_ui.weather_detail, 0, sizeof(s_ui.weather_detail));
    memset(&s_ui.status_detail, 0, sizeof(s_ui.status_detail));
    room_reset();
    /* A finger cannot stay on a slider that is being deleted. */
    for (int i = 0; i < HA_LIGHT_COUNT; i++) {
        s_lights[i].dragging = false;
    }
    for (int i = 0; i < HA_SUBLIGHT_COUNT; i++) {
        s_sublights[i].dragging = false;
    }

    lv_obj_delete(detail);
    if (home_root() != NULL) {
        lv_obj_remove_flag(home_root(), LV_OBJ_FLAG_HIDDEN);
    }
    /* Home is visible again: its loops come back (R6). */
    home_motion_refresh();
}

static void detail_open_now(int kind)
{
    if (s_ui.dash == NULL || home_root() == NULL || s_ui.detail != NULL) {
        return;
    }

    lv_obj_add_flag(home_root(), LV_OBJ_FLAG_HIDDEN);
    /* Hidden home: no loops behind the screen. */
    home_motion_refresh();

    lv_obj_t *detail = lv_obj_create(s_ui.dash);
    lv_obj_set_pos(detail, 0, 0);
    lv_obj_set_size(detail, BSP_LCD_H_RES, BSP_LCD_V_RES);
    lv_obj_remove_flag(detail, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(detail, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_bg_color(detail, lv_color_hex(COLOR_BG), 0);
    lv_obj_set_style_bg_opa(detail, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(detail, 0, 0);
    lv_obj_set_style_radius(detail, 0, 0);
    lv_obj_set_style_pad_all(detail, 0, 0);

    s_ui.detail = detail;
    s_ui.screen = (screen_id_t)kind;

    if (kind == SCREEN_CLOCK) {
        add_detail_header(detail, "CLOCK");
        build_clock_detail(detail);
        update_clock();
    } else if (kind == SCREEN_WEATHER) {
        add_detail_header(detail, "WEATHER");
        build_weather_detail(detail);
        update_weather();
    } else if (kind == SCREEN_STATUS) {
        add_detail_header(detail, "STATUS");
        build_status_detail(detail);
        update_status_network();
        update_status_audio();
    } else if (kind >= SCREEN_ROOM_0 && kind <= SCREEN_ROOM_3) {
        lv_obj_set_style_bg_color(detail, lv_color_hex(UI3_BG), 0);
        room_build(detail, kind - SCREEN_ROOM_0);
    }

    /* The Apps sheet and the toast stay above every screen. */
    home_overlays_front();
}

static void detail_async_cb(void *arg)
{
    (void)arg;
    if (!s_async_pending) {
        return;
    }
    s_async_pending = false;

    if (s_close_requested) {
        s_close_requested = false;
        detail_close_now();
        return;
    }
    if (s_replace_requested) {
        s_replace_requested = false;
        detail_close_now();
        detail_open_now(s_requested_kind);
        return;
    }
    if (s_open_requested) {
        s_open_requested = false;
        detail_open_now(s_requested_kind);
    }
}

static void request_detail_async(void)
{
    if (lv_async_call(detail_async_cb, NULL) != LV_RESULT_OK) {
        s_async_pending = false;
        s_open_requested = false;
        s_close_requested = false;
        s_replace_requested = false;
        ESP_LOGW(TAG, "could not defer detail transition");
    }
}

void detail_request_open(int kind)
{
    if (s_ui.detail != NULL || s_async_pending) {
        return;
    }
    s_open_requested = true;
    s_close_requested = false;
    s_requested_kind = kind;
    s_async_pending = true;
    request_detail_async();
}

void detail_request_close(void)
{
    if (s_ui.detail == NULL || s_async_pending) {
        return;
    }
    s_close_requested = true;
    s_open_requested = false;
    s_async_pending = true;
    request_detail_async();
}

/* Swap the open screen for another without passing through home. */
void detail_request_replace(int kind)
{
    if (s_ui.detail == NULL || s_async_pending) {
        return;
    }
    s_replace_requested = true;
    s_open_requested = false;
    s_close_requested = false;
    s_requested_kind = kind;
    s_async_pending = true;
    request_detail_async();
}

/* ------------------------------------------------------------------------- */
/* Lifecycle                                                                 */
/* ------------------------------------------------------------------------- */

/* Logic defaults for one light, before any widget exists (split out of the
 * v2.3 build_light_card, section 8.1). */
static void light_state_init(light_ui_t *light, int index)
{
    light->index = index;
    light->on = false;
    light->brightness = 255;
    light->color_modes = HA_COLOR_MODE_BRIGHTNESS;
    light->min_color_temp_k = 2700;
    light->max_color_temp_k = 6500;
    light->color_temp_k = 4000;
    light->remote_valid = false;
    light->applying = false;
    light->cycle_mask = CYCLE_MASK_DEFAULT;
    light->cycle_step = cycle_next_index(light->cycle_mask, -1);
    light->mic_sensitivity = MIC_SENSITIVITY_DEFAULT;
    light->cycle_fade_ms = CYCLE_FADE_MS_DEFAULT;
}

/* F9: the FX mode and settings outlive the dashboard (screensaver, other
 * apps), so an animation resumes when it mounts again. */
typedef struct {
    bool valid;
    local_fx_mode_t mode;
    uint8_t cycle_mask;
    int cycle_fade_ms;
    int mic_sensitivity;
    int brightness; /* the level the FX ran at */
    uint8_t rgb[3];
    uint16_t off_seq;
    bool off_seq_valid;
} fx_keep_t;

static fx_keep_t s_fx[HA_LIGHT_COUNT];

static void fx_keep_save(const light_ui_t *light)
{
    fx_keep_t *k = &s_fx[light->index];
    k->valid = true;
    k->mode = light->local_fx;
    k->cycle_mask = light->cycle_mask;
    k->cycle_fade_ms = light->cycle_fade_ms;
    k->mic_sensitivity = light->mic_sensitivity;
    k->brightness = light->brightness;
    memcpy(k->rgb, light->rgb, sizeof(k->rgb));
    k->off_seq = light->off_seq;
    k->off_seq_valid = light->off_seq_valid;
}

/* Re-seed after light_state_init(). An off from the wall while the
 * dashboard was away still stops the FX: the first pull compares off_seq. */
static void fx_keep_restore(light_ui_t *light)
{
    const fx_keep_t *k = &s_fx[light->index];
    if (!k->valid) {
        return;
    }
    light->cycle_mask = k->cycle_mask;
    light->cycle_step = cycle_next_index(light->cycle_mask, -1);
    light->cycle_fade_ms = k->cycle_fade_ms;
    light->mic_sensitivity = k->mic_sensitivity;
    light->off_seq = k->off_seq;
    light->off_seq_valid = k->off_seq_valid;
    if (k->mode != LOCAL_FX_NONE) {
        light->brightness = k->brightness > 0 ? k->brightness : 200;
        memcpy(light->rgb, k->rgb, sizeof(light->rgb));
        rgb_to_hsv(light->rgb, &light->hue, &light->sat);
        light->on = true;
        light_start_local_fx(light, k->mode);
    }
}

static bool any_local_fx(void)
{
    for (int i = 0; i < HA_LIGHT_COUNT; i++) {
        if (s_lights[i].local_fx != LOCAL_FX_NONE) {
            return true;
        }
    }
    return false;
}

bool dash_ui_paused(void)
{
    return s_ui_paused;
}

/* Everything the timer keeps current, at once (mount, wake). The renders
 * diff against what they last painted, so changes made while dark show. */
static void dash_refresh_all(void)
{
    update_header();
    update_clock();
    update_weather();
    update_status_network();
    update_status_audio();
    update_lights();
    home_update_ha();
}

static void dashboard_timer_cb(lv_timer_t *timer)
{
    (void)timer;

    const uint32_t tick = ++s_ticks;

    /* F9: a running FX keeps the screensaver away (it would stop the engine
     * with the dashboard); the backlight still goes off on time, with the
     * dashboard mounted. */
    if ((tick % SLOW_TICK_DIVIDER) == 0) {
        app_manager_idle_block_saver(any_local_fx());
    }

    /* Dark: the FX engine and the HA pull keep running, nothing is drawn.
     * Motion stops first (R6) with the views still live, and the views
     * catch up in one pass on wake. */
    const bool dark = app_manager_idle_display_off();
    if (!dark && s_ui_paused) {
        s_ui_paused = false;
        motion_sync();
        dash_refresh_all();
    }
    motion_sync();
    s_ui_paused = dark;
    if (dark) {
        update_local_light_fx();
        if ((tick % HA_TICK_DIVIDER) == 0) {
            update_lights();
        }
        return;
    }

    home_tick();
    update_status_audio();

    update_local_light_fx();
    update_kitchen_timer_ui();

    if ((tick % HA_TICK_DIVIDER) == 0) {
        update_weather();
        update_lights();
        home_update_ha();
    }
    if ((tick % SLOW_TICK_DIVIDER) == 0) {
        update_header();
        update_clock();
        update_status_network();
    }
}

esp_err_t dashboard_mount(lv_obj_t *parent)
{
    if (parent == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!bsp_display_lock(-1)) {
        return ESP_ERR_TIMEOUT;
    }

    memset(&s_ui, 0, sizeof(s_ui));
    memset(s_lights, 0, sizeof(s_lights));
    s_ui.screen = SCREEN_HOME;
    s_ticks = 0;
    s_async_pending = false;
    s_open_requested = false;
    s_close_requested = false;
    s_replace_requested = false;
    s_requested_kind = 0;
    snprintf(s_weather_condition, sizeof(s_weather_condition), "cloudy");
    s_active_scene = -1;
    s_scene_applying = false;
    home_reset();
    room_reset();

    for (int i = 0; i < HA_LIGHT_COUNT; i++) {
        light_state_init(&s_lights[i], i);
        fx_keep_restore(&s_lights[i]);
    }
    sublight_state_init();

    ui_theme_v3_init();
    /* The gate is known before the first render arms anything. */
    ui3_motion_set(motion_wanted());

    s_ui.dash = lv_obj_create(parent);
    lv_obj_remove_style_all(s_ui.dash);
    lv_obj_set_pos(s_ui.dash, 0, 0);
    lv_obj_set_size(s_ui.dash, BSP_LCD_H_RES, BSP_LCD_V_RES);
    lv_obj_remove_flag(s_ui.dash, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(s_ui.dash, lv_color_hex(UI3_BG), 0);
    lv_obj_set_style_bg_opa(s_ui.dash, LV_OPA_COVER, 0);

    home_build(s_ui.dash);

    s_ui_paused = false;
    dash_refresh_all();
    app_manager_idle_block_saver(any_local_fx());

    s_timer = lv_timer_create(dashboard_timer_cb, TIMER_PERIOD_MS, NULL);
    if (s_timer == NULL) {
        bsp_display_unlock();
        return ESP_ERR_NO_MEM;
    }

    bsp_display_unlock();
    ESP_LOGI(TAG, "dashboard mounted (HA %s)",
             ha_client_configured() ? "configured" : "offline");
    return ESP_OK;
}

void dashboard_unmount(void)
{
    if (!bsp_display_lock(-1)) {
        return;
    }

    if (s_timer != NULL) {
        lv_timer_delete(s_timer);
        s_timer = NULL;
    }
    /* A queued screen transition must not run after the tree is gone. */
    lv_async_call_cancel(detail_async_cb, NULL);

    s_async_pending = false;
    s_open_requested = false;
    s_close_requested = false;
    s_replace_requested = false;
    s_requested_kind = 0;
    s_ticks = 0;
    s_ui_paused = false;
    s_active_scene = -1;
    s_scene_applying = false;
    app_manager_idle_block_saver(false);
    for (int i = 0; i < HA_LIGHT_COUNT; i++) {
        fx_keep_save(&s_lights[i]);
    }
    memset(&s_ui, 0, sizeof(s_ui));
    memset(s_lights, 0, sizeof(s_lights));
    memset(s_sublights, 0, sizeof(s_sublights));
    home_reset();
    room_reset();

    bsp_display_unlock();
}

const app_desc_t dashboard_app = {
    .id = "dashboard",
    .title = "Dashboard",
    .description = "Home: clock, weather, status, rooms and scenes.",
    .mount = dashboard_mount,
    .unmount = dashboard_unmount,
};
