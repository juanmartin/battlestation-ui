#include "apps.h"

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "audio_analysis.h"
#include "bsp/display.h"
#include "bsp/esp-bsp.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "ha_client.h"
#include "sdkconfig.h"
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

#define LIGHT_RGB_PRESET_COUNT 6
static const uint8_t k_rgb_presets[LIGHT_RGB_PRESET_COUNT][3] = {
    {255, 180, 107}, /* warm */
    {255, 244, 229}, /* white */
    {201, 226, 255}, /* cool */
    {255, 32, 32},   /* red */
    {32, 255, 32},   /* green */
    {32, 32, 255},   /* blue */
};
static const char *k_rgb_preset_names[LIGHT_RGB_PRESET_COUNT] = {
    "WARM", "WHITE", "COOL", "RED", "GREEN", "BLUE",
};

/* One-tap color row on every compact light card. */
#define CARD_QUICK_COLORS 8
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

/* Free-choice 16-color matrix in the light detail view. */
#define LIGHT_PALETTE_COUNT 16
static const uint8_t k_full_palette[LIGHT_PALETTE_COUNT][3] = {
    /* Row 0: vivid spectrum */
    {255, 32, 32},   {255, 115, 20},  {255, 195, 20},  {130, 245, 30},
    {24, 225, 85},   {24, 220, 240},  {45, 105, 255},  {120, 60, 255},
    /* Row 1: purples, pinks & whites */
    {190, 50, 255},  {250, 50, 200},  {255, 65, 125},  {255, 140, 120},
    {255, 180, 107}, {255, 244, 229}, {201, 226, 255}, {150, 210, 255},
};

static const char *k_member_names[HA_LIGHT_COUNT] = {
    "4 BONDIS", "2 LAMPS", "SINGLE", "STUDIO",
};

/* Pack a light index and a small value (preset/effect/script) into the button
 * user_data pointer. */
#define LIGHT_CTX(index, value) \
    ((void *)(intptr_t)((((uint32_t)(index)) << 8) | ((uint32_t)(value) & 0xffu)))
#define LIGHT_CTX_INDEX(value) ((int)(intptr_t)(value) >> 8)
#define LIGHT_CTX_VALUE(value) ((int)(intptr_t)(value) & 0xff)

#define TIMER_PERIOD_MS 100
/* Audio stays at 10 Hz. HA pushes should reach the labels in well under 1 s;
 * clock and Wi-Fi do not need to run that often. */
#define HA_TICK_DIVIDER 5u
#define SLOW_TICK_DIVIDER 10u

enum {
    CARD_CLOCK = 0,
    CARD_WEATHER,
    CARD_STATUS,
    CARD_LIGHT_0,
};

typedef struct {
    lv_obj_t *time;
    lv_obj_t *seconds;
    lv_obj_t *bar;
    lv_obj_t *date;
    lv_obj_t *sync_pill;
    lv_obj_t *sync_label;
} clock_ui_t;

typedef struct {
    lv_obj_t *icon;
    lv_obj_t *value;
    lv_obj_t *condition;
    lv_obj_t *entity;
    lv_obj_t *pill;
    lv_obj_t *pill_label;
    lv_obj_t *meta;
} weather_ui_t;

typedef struct {
    lv_obj_t *wifi;
    lv_obj_t *ip;
    lv_obj_t *bars;
    lv_obj_t *bar;
    lv_obj_t *dbfs;
} status_ui_t;

typedef struct {
    lv_obj_t *time;
    lv_obj_t *date;
    lv_obj_t *tz;
    lv_obj_t *sync_pill;
    lv_obj_t *sync_label;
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
    int index;
    lv_obj_t *card;
    lv_obj_t *ambient;
    lv_obj_t *title;
    lv_obj_t *state;
    lv_obj_t *state_pill;
    lv_obj_t *power_label;
    lv_obj_t *power_btn;
    lv_obj_t *power_icon;
    lv_obj_t *accent;
    lv_obj_t *orb;
    lv_obj_t *fx_pill;
    lv_obj_t *fx_label;
    lv_obj_t *slider;
    lv_obj_t *brightness_label;
    lv_obj_t *hint;
    lv_obj_t *color_dot;

    lv_obj_t *detail_state;
    lv_obj_t *detail_state_pill;
    lv_obj_t *detail_power_label;
    lv_obj_t *detail_power_btn;
    lv_obj_t *detail_orb;
    lv_obj_t *detail_pct;
    lv_obj_t *detail_slider;
    lv_obj_t *detail_brightness_label;
    lv_obj_t *detail_hint;

    lv_obj_t *detail_color_temp;
    lv_obj_t *detail_temp_value;
    lv_obj_t *detail_temp_slider;
    lv_obj_t *detail_color_section;
    lv_obj_t *detail_effect_section;
    lv_obj_t *detail_effect_status;
    lv_obj_t *detail_effect_labels[HA_EFFECT_COUNT];
    lv_obj_t *detail_script_section;
    lv_obj_t *detail_scene_label;
    lv_obj_t *detail_animate_label;
    lv_obj_t *detail_scene_btn;
    lv_obj_t *detail_animate_btn;
    lv_obj_t *detail_script_status;

    /* Free-choice color picker in the detail view. */
    lv_obj_t *detail_rgb_hex;
    lv_obj_t *detail_hue_slider;
    lv_obj_t *detail_sat_slider;
    lv_obj_t *detail_color_preview;
    lv_obj_t *detail_palette_tiles[LIGHT_PALETTE_COUNT];

    lv_obj_t *detail_title;
    uint32_t accent_color;
    uint32_t dot_color;
    uint32_t applied_color;
    bool applied_valid;
    bool applied_on;
    int hue;
    int sat;

    bool on;
    int brightness;
    uint32_t color_modes;
    uint16_t min_color_temp_k;
    uint16_t max_color_temp_k;
    int color_temp_k;
    uint8_t rgb[3];
    char name[HA_LIGHT_NAME_MAX];
    char effect[HA_EFFECT_NAME_MAX];
    char effects[HA_EFFECT_COUNT][HA_EFFECT_NAME_MAX];
    int effect_count;
    bool script_available;
    bool script_running;
    ha_script_mode_t script_mode;
    bool remote_valid;
    bool remote_on;
    bool pending;
    uint32_t pending_until_ms;
    bool applying;
} light_ui_t;

typedef struct {
    lv_obj_t *dash;
    lv_obj_t *grid;
    lv_obj_t *detail;
    int detail_kind;
    lv_obj_t *header_date;
    lv_obj_t *ha_pill;
    lv_obj_t *ha_label;

    clock_ui_t clock;
    weather_ui_t weather;
    status_ui_t status;

    clock_detail_ui_t clock_detail;
    weather_detail_ui_t weather_detail;
    status_detail_ui_t status_detail;
} dashboard_ui_t;

static dashboard_ui_t s_ui;
static light_ui_t s_lights[HA_LIGHT_COUNT];
static lv_timer_t *s_timer;
static uint32_t s_ticks;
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
static int s_requested_kind;

static void detail_request_open(int kind);
static void detail_request_close(void);
static void light_refresh(light_ui_t *light);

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
static void label_set_if_changed(lv_obj_t *label, const char *text)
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
    lv_obj_t *btn = ui_theme_card(parent, x, y, w, h);
    lv_obj_add_flag(btn, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_bg_color(btn, lv_color_hex(UI_COLOR_ELEVATED), 0);
    /* Buttons stay flat; the card gradient is for cards. */
    lv_obj_set_style_bg_grad_dir(btn, LV_GRAD_DIR_NONE, 0);
    /* Buttons stay flat (no blur shadow) so dozens of them stay cheap. */
    lv_obj_set_style_shadow_width(btn, 0, 0);
    lv_obj_set_style_bg_color(btn, lv_color_hex(UI_COLOR_PRESSED),
                              LV_STATE_PRESSED);
    lv_obj_set_style_border_color(btn, lv_color_hex(UI_COLOR_BORDER_HI), 0);
    lv_obj_set_style_radius(btn, 10, 0);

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
    lv_obj_set_style_pad_all(panel, 0, 0);
    return panel;
}

/* Top ambient glow strip inside a light card. Created transparent; the accent
 * code lights it up in the active light color. */
static lv_obj_t *make_ambient_glow(lv_obj_t *parent, int x, int y, int w, int h)
{
    lv_obj_t *glow = lv_obj_create(parent);
    lv_obj_set_pos(glow, x, y);
    lv_obj_set_size(glow, w, h);
    lv_obj_remove_flag(glow, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(glow, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(glow, LV_OBJ_FLAG_EVENT_BUBBLE);
    lv_obj_set_style_bg_color(glow, lv_color_hex(UI_COLOR_CARD), 0);
    lv_obj_set_style_bg_grad_color(glow, lv_color_hex(0x121821), 0);
    lv_obj_set_style_bg_grad_dir(glow, LV_GRAD_DIR_VER, 0);
    lv_obj_set_style_bg_opa(glow, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(glow, 0, 0);
    lv_obj_set_style_radius(glow, 15, 0);
    lv_obj_set_style_pad_all(glow, 0, 0);
    return glow;
}

static lv_obj_t *make_color_swatch(lv_obj_t *parent, int x, int y, int w,
                                   int h, int radius, const uint8_t rgb[3],
                                   int border_width, uint32_t border_hex,
                                   lv_event_cb_t cb, void *user_data)
{
    lv_obj_t *swatch = lv_obj_create(parent);
    lv_obj_set_pos(swatch, x, y);
    lv_obj_set_size(swatch, w, h);
    lv_obj_remove_flag(swatch, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(swatch, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_bg_color(swatch,
                              lv_color_make(rgb[0], rgb[1], rgb[2]), 0);
    lv_obj_set_style_bg_opa(swatch, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(swatch, border_width, 0);
    lv_obj_set_style_border_color(swatch, lv_color_hex(border_hex), 0);
    lv_obj_set_style_radius(swatch, radius, 0);
    lv_obj_set_style_pad_all(swatch, 0, 0);
    if (cb != NULL) {
        lv_obj_add_event_cb(swatch, cb, LV_EVENT_CLICKED, user_data);
    }
    return swatch;
}

/* Horizontal two-stop color strip (rainbow hue bar segments). */
static void make_gradient_strip(lv_obj_t *parent, int x, int y, int w, int h,
                                uint32_t from_hex, uint32_t to_hex)
{
    lv_obj_t *strip = lv_obj_create(parent);
    lv_obj_set_pos(strip, x, y);
    lv_obj_set_size(strip, w, h);
    lv_obj_remove_flag(strip, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(strip, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_bg_color(strip, lv_color_hex(from_hex), 0);
    lv_obj_set_style_bg_grad_color(strip, lv_color_hex(to_hex), 0);
    lv_obj_set_style_bg_grad_dir(strip, LV_GRAD_DIR_HOR, 0);
    lv_obj_set_style_bg_opa(strip, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(strip, 0, 0);
    lv_obj_set_style_radius(strip, 2, 0);
    lv_obj_set_style_pad_all(strip, 0, 0);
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

static void card_clicked_cb(lv_event_t *e)
{
    if (s_ui.detail != NULL) {
        return;
    }
    const int kind = (int)(intptr_t)lv_event_get_user_data(e);
    detail_request_open(kind);
}

static void make_card_clickable(lv_obj_t *card, int kind)
{
    lv_obj_add_flag(card, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_bg_color(card, lv_color_hex(UI_COLOR_ELEVATED),
                              LV_STATE_PRESSED);
    lv_obj_add_event_cb(card, card_clicked_cb, LV_EVENT_CLICKED,
                        (void *)(intptr_t)kind);
}

/* ------------------------------------------------------------------------- */
/* Header, clock, weather and status                                         */
/* ------------------------------------------------------------------------- */

static void update_header(void)
{
    char buf[64];
    struct tm now;

    if (time_service_get_local(&now)) {
        char date[32];
        strftime(date, sizeof(date), "%a, %d %b %Y", &now);
        snprintf(buf, sizeof(buf), "Card grid  /  %s", date);
    } else {
        snprintf(buf, sizeof(buf), "Card grid  /  clock not synced");
    }

    if (s_ui.header_date != NULL) {
        lv_label_set_text(s_ui.header_date, buf);
    }

    const ha_state_t state = ha_client_state();
    const char *text;
    uint32_t color;
    if (state == HA_CONNECTED) {
        text = "HA CONNECTED";
        color = COLOR_GREEN;
    } else if (state == HA_CONNECTING) {
        text = "HA CONNECTING";
        color = COLOR_AMBER;
    } else {
        text = "HA OFFLINE";
        color = COLOR_RED;
    }
    ui_theme_pill_set(s_ui.ha_pill, s_ui.ha_label, text, tint(color, 5), color,
                      color);
}

static void update_clock(void)
{
    struct tm now;
    const bool synced = time_service_get_local(&now);
    char time_text[16];
    char seconds_text[8];
    char date_text[40];
    char full_date[64];
    char detail_time[16];

    if (synced) {
        strftime(time_text, sizeof(time_text), "%H:%M", &now);
        snprintf(seconds_text, sizeof(seconds_text), ":%02d", now.tm_sec);
        strftime(date_text, sizeof(date_text), "%a, %d %b", &now);
        strftime(full_date, sizeof(full_date), "%A, %d %B %Y", &now);
        strftime(detail_time, sizeof(detail_time), "%H:%M:%S", &now);
    } else {
        snprintf(time_text, sizeof(time_text), "--:--");
        snprintf(seconds_text, sizeof(seconds_text), ":--");
        snprintf(date_text, sizeof(date_text), "waiting for NTP");
        snprintf(full_date, sizeof(full_date), "waiting for NTP");
        snprintf(detail_time, sizeof(detail_time), "--:--:--");
    }

    if (s_ui.clock.time != NULL) {
        lv_label_set_text(s_ui.clock.time, time_text);
    }
    if (s_ui.clock.seconds != NULL) {
        lv_label_set_text(s_ui.clock.seconds, seconds_text);
    }
    if (s_ui.clock.bar != NULL) {
        lv_bar_set_value(s_ui.clock.bar, synced ? now.tm_sec : 0, LV_ANIM_OFF);
    }
    if (s_ui.clock.date != NULL) {
        lv_label_set_text(s_ui.clock.date, date_text);
    }
    if (s_ui.clock.sync_pill != NULL) {
        const uint32_t color = synced ? COLOR_GREEN : COLOR_AMBER;
        ui_theme_pill_set(s_ui.clock.sync_pill, s_ui.clock.sync_label,
                          synced ? "NTP SYNCED" : "WAIT NTP", tint(color, 5),
                          color, color);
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

    if (s_ui.weather.value != NULL) {
        lv_label_set_text(s_ui.weather.value, value);
    }
    if (s_ui.weather.condition != NULL) {
        lv_label_set_text(s_ui.weather.condition, condition);
    }
    if (s_ui.weather.entity != NULL) {
        lv_label_set_text(s_ui.weather.entity, entity);
    }
    if (s_ui.weather.pill != NULL) {
        ui_theme_pill_set(s_ui.weather.pill, s_ui.weather.pill_label, pill_text,
                          tint(pill_color, 5), pill_color, pill_color);
    }
    if (s_ui.weather.meta != NULL) {
        char meta[96];
        if (available &&
            (weather.humidity_pct >= 0 || weather.wind_speed >= 0.0f)) {
            char hum[32];
            char wind[32];
            if (weather.humidity_pct >= 0) {
                snprintf(hum, sizeof(hum), "Humidity %d%%",
                         weather.humidity_pct);
            } else {
                strlcpy(hum, "Humidity --", sizeof(hum));
            }
            if (weather.wind_speed >= 0.0f) {
                snprintf(wind, sizeof(wind), "Wind %.0f km/h",
                         weather.wind_speed);
            } else {
                strlcpy(wind, "Wind --", sizeof(wind));
            }
            snprintf(meta, sizeof(meta), "%s  |  %s", hum, wind);
        } else {
            strlcpy(meta, "Tap for today & 7-day forecast", sizeof(meta));
        }
        label_set_if_changed(s_ui.weather.meta, meta);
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
                                 ? "Hourly live"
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
                                      condition, s_ticks);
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
                                      condition, s_ticks);
        }
    }
}

static void update_weather_animation(void)
{
    if (s_ui.weather.icon != NULL) {
        ui_theme_weather_icon_set(s_ui.weather.icon, s_weather_condition,
                                  s_ticks);
    }
    if (s_ui.weather_detail.icon != NULL) {
        ui_theme_weather_icon_set(s_ui.weather_detail.icon, s_weather_condition,
                                  s_ticks);
    }
}

static void update_status_network(void)
{
    wifi_probe_snapshot_t w;
    wifi_probe_get(&w);

    const char *state = wifi_state_text(w.state);
    const uint32_t color = wifi_state_color(w.state);
    const int rssi = w.state == WIFI_PROBE_CONNECTED ? w.rssi : 0;

    if (s_ui.status.wifi != NULL) {
        lv_label_set_text(s_ui.status.wifi, state);
        lv_obj_set_style_text_color(s_ui.status.wifi, lv_color_hex(color), 0);
    }
    if (s_ui.status.ip != NULL) {
        lv_label_set_text_fmt(s_ui.status.ip, "IP: %s  |  %d dBm",
                              w.ip[0] ? w.ip : "---", rssi);
    }
    if (s_ui.status.bars != NULL) {
        ui_theme_wifi_bars_set(s_ui.status.bars,
                               w.state == WIFI_PROBE_CONNECTED, rssi);
    }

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
    audio_levels_t a = {0};
    const bool running = (audio_analysis_get_levels(&a) == ESP_OK) && a.running;
    int percent = 0;
    char text[24];

    if (running) {
        percent = dbfs_to_percent(a.dbfs_avg);
        snprintf(text, sizeof(text), "%.1f dBFS", a.dbfs_avg);
    } else {
        snprintf(text, sizeof(text), "no signal");
    }

    if (s_ui.status.bar != NULL) {
        lv_bar_set_value(s_ui.status.bar, percent, LV_ANIM_OFF);
    }
    if (s_ui.status.dbfs != NULL) {
        lv_label_set_text(s_ui.status.dbfs, text);
    }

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

static bool light_entity_configured(const light_ui_t *light)
{
    const char *entity = ha_client_light_entity(light->index);
    return entity != NULL && entity[0] != '\0';
}

static const char *light_state_text(const light_ui_t *light)
{
    if (!light_entity_configured(light) || !ha_client_configured()) {
        return "UNSET";
    }

    const ha_state_t state = ha_client_state();
    if (state == HA_OFFLINE) {
        return "OFFLINE";
    }
    if (light->pending) {
        return "PENDING";
    }
    if (light->remote_valid) {
        return light->remote_on ? "ON" : "OFF";
    }
    if (state == HA_CONNECTED) {
        return "SYNCING";
    }
    return "CONNECTING";
}

static uint32_t light_state_color(const char *state_text)
{
    if (strcmp(state_text, "ON") == 0) {
        return COLOR_GREEN;
    }
    if (strcmp(state_text, "OFF") == 0) {
        return COLOR_MUTED;
    }
    if (strcmp(state_text, "OFFLINE") == 0) {
        return COLOR_RED;
    }
    if (strcmp(state_text, "UNSET") == 0) {
        return COLOR_DIM;
    }
    return COLOR_AMBER;
}

static const char *light_hint_text(const light_ui_t *light)
{
    if (!ha_client_configured()) {
        return "HA offline - local preview";
    }
    if (!light_entity_configured(light)) {
        return "entity not configured";
    }

    const ha_state_t state = ha_client_state();
    if (state == HA_OFFLINE) {
        return "HA offline - local preview";
    }
    if (light->pending) {
        return "sent - waiting for HA";
    }
    if (state == HA_CONNECTED) {
        return light->remote_valid ? "HA connected" : "HA syncing";
    }
    return "HA connecting - local preview";
}

static bool light_supports_rgb(const light_ui_t *light)
{
    return (light->color_modes &
            (HA_COLOR_MODE_HS | HA_COLOR_MODE_RGB | HA_COLOR_MODE_XY |
             HA_COLOR_MODE_RGBW | HA_COLOR_MODE_RGBWW)) != 0;
}

static bool light_supports_temp(const light_ui_t *light)
{
    return (light->color_modes & HA_COLOR_MODE_COLOR_TEMP) != 0 &&
           light->max_color_temp_k > light->min_color_temp_k;
}

static void section_show(lv_obj_t *section, bool show)
{
    if (section == NULL) {
        return;
    }
    if (show) {
        lv_obj_remove_flag(section, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(section, LV_OBJ_FLAG_HIDDEN);
    }
}

static const char *light_display_name(const light_ui_t *light, char *buf,
                                      size_t size)
{
    if (light->name[0] != '\0') {
        return light->name;
    }
    snprintf(buf, size, "LIGHT %d", light->index);
    return buf;
}

static void light_active_rgb(const light_ui_t *light, uint8_t out_rgb[3])
{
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

static uint32_t light_active_color(const light_ui_t *light, uint32_t tick)
{
    if (light->script_running && light->script_mode == HA_SCRIPT_ANIMATE) {
        const lv_color_t c =
            lv_color_hsv_to_rgb((uint16_t)((tick * 6u) % 360u), 100, 100);
        return ((uint32_t)c.red << 16) | ((uint32_t)c.green << 8) | c.blue;
    }
    if (!light->on) {
        return UI_COLOR_BORDER;
    }

    uint8_t rgb[3];
    light_active_rgb(light, rgb);
    return ((uint32_t)rgb[0] << 16) | ((uint32_t)rgb[1] << 8) | rgb[2];
}

static uint32_t light_preview_color(const light_ui_t *light)
{
    uint8_t rgb[3];
    light_active_rgb(light, rgb);
    return ((uint32_t)rgb[0] << 16) | ((uint32_t)rgb[1] << 8) | rgb[2];
}

static int palette_match_index(uint32_t color)
{
    const int r = (int)((color >> 16) & 0xffu);
    const int g = (int)((color >> 8) & 0xffu);
    const int b = (int)(color & 0xffu);
    int best = -1;
    int best_dist = 1 << 30;

    for (int i = 0; i < LIGHT_PALETTE_COUNT; i++) {
        const int dr = r - (int)k_full_palette[i][0];
        const int dg = g - (int)k_full_palette[i][1];
        const int db = b - (int)k_full_palette[i][2];
        const int dist = dr * dr + dg * dg + db * db;
        if (dist < best_dist) {
            best_dist = dist;
            best = i;
        }
    }
    /* Only show a selection ring when the color is visually close. */
    return best_dist <= (16 * 16 * 3) ? best : -1;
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

static void light_style_power_button(lv_obj_t *btn, lv_obj_t *label,
                                     const light_ui_t *light, uint32_t color)
{
    if (btn != NULL) {
        if (light->on) {
            lv_obj_set_style_bg_color(btn, lv_color_hex(color), 0);
            lv_obj_set_style_bg_grad_color(btn, lv_color_hex(color), 0);
            lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
            lv_obj_set_style_border_color(btn, lv_color_hex(0xFFFFFF), 0);
            lv_obj_set_style_shadow_width(btn, 18, 0);
            lv_obj_set_style_shadow_ofs_x(btn, 0, 0);
            lv_obj_set_style_shadow_ofs_y(btn, 0, 0);
            lv_obj_set_style_shadow_color(btn, lv_color_hex(color), 0);
            lv_obj_set_style_shadow_opa(btn, LV_OPA_60, 0);
        } else {
            lv_obj_set_style_bg_color(btn, lv_color_hex(UI_COLOR_ELEVATED), 0);
            lv_obj_set_style_bg_grad_color(btn,
                                           lv_color_hex(UI_COLOR_ELEVATED), 0);
            lv_obj_set_style_border_color(btn,
                                          lv_color_hex(UI_COLOR_BORDER_HI), 0);
            lv_obj_set_style_shadow_width(btn, 0, 0);
            lv_obj_set_style_shadow_opa(btn, LV_OPA_TRANSP, 0);
        }
    }
    if (label != NULL) {
        lv_obj_set_style_text_color(
            label, lv_color_hex(light->on ? UI_COLOR_BG : COLOR_MUTED), 0);
    }
}

/* One place for every runtime color: accent bar, card border, ambient glow,
 * power buttons, slider indicators and the free-choice picker preview. */
static void light_apply_styles(light_ui_t *light, uint32_t color)
{
    if (light->applied_valid && light->applied_color == color &&
        light->applied_on == light->on) {
        return;
    }
    light->applied_valid = true;
    light->applied_color = color;
    light->applied_on = light->on;

    const bool on = light->on;
    const uint32_t accent = on ? color : UI_COLOR_BORDER;

    if (light->accent != NULL) {
        lv_obj_set_style_bg_color(light->accent, lv_color_hex(accent), 0);
        light->accent_color = accent;
    }
    if (light->color_dot != NULL) {
        const uint32_t dot = on ? color : UI_COLOR_DIM;
        lv_obj_set_style_bg_color(light->color_dot, lv_color_hex(dot), 0);
        light->dot_color = dot;
    }
    if (light->card != NULL) {
        lv_obj_set_style_border_color(light->card, lv_color_hex(accent), 0);
    }
    if (light->ambient != NULL) {
        lv_obj_set_style_bg_color(light->ambient, lv_color_hex(color), 0);
        lv_obj_set_style_bg_opa(
            light->ambient, on ? LV_OPA_20 : LV_OPA_TRANSP, 0);
    }
    if (light->slider != NULL) {
        lv_obj_set_style_bg_color(
            light->slider, lv_color_hex(on ? color : UI_COLOR_CYAN),
            LV_PART_INDICATOR);
    }
    if (light->detail_slider != NULL) {
        lv_obj_set_style_bg_color(
            light->detail_slider, lv_color_hex(on ? color : UI_COLOR_CYAN),
            LV_PART_INDICATOR);
    }
    light_style_power_button(light->power_btn, light->power_icon, light, color);
    light_style_power_button(light->detail_power_btn,
                             light->detail_power_label, light, color);

    const uint32_t preview = light_preview_color(light);
    if (light->detail_color_preview != NULL) {
        lv_obj_set_style_bg_color(light->detail_color_preview,
                                  lv_color_hex(preview), 0);
        lv_obj_set_style_shadow_color(light->detail_color_preview,
                                      lv_color_hex(preview), 0);
    }
    if (light->detail_rgb_hex != NULL) {
        char hex[8];
        snprintf(hex, sizeof(hex), "#%02X%02X%02X",
                 (unsigned)((preview >> 16) & 0xffu),
                 (unsigned)((preview >> 8) & 0xffu),
                 (unsigned)(preview & 0xffu));
        lv_label_set_text(light->detail_rgb_hex, hex);
    }
    if (light->detail_sat_slider != NULL) {
        lv_obj_set_style_bg_grad_color(light->detail_sat_slider,
                                       lv_color_hex(preview), LV_PART_MAIN);
    }

    const int match = palette_match_index(preview);
    for (int i = 0; i < LIGHT_PALETTE_COUNT; i++) {
        if (light->detail_palette_tiles[i] == NULL) {
            continue;
        }
        lv_obj_set_style_border_color(
            light->detail_palette_tiles[i],
            lv_color_hex(i == match ? 0xFFFFFF : UI_COLOR_BORDER), 0);
    }

    /* Keep the continuous hue/saturation sliders in sync unless the user is
     * currently dragging them. */
    if (light->detail_hue_slider != NULL &&
        light->detail_sat_slider != NULL &&
        !lv_obj_has_state(light->detail_hue_slider, LV_STATE_PRESSED) &&
        !lv_obj_has_state(light->detail_sat_slider, LV_STATE_PRESSED)) {
        uint8_t rgb[3];
        int hue = 0;
        int sat = 0;
        light_active_rgb(light, rgb);
        rgb_to_hsv(rgb, &hue, &sat);
        light->hue = hue;
        light->sat = sat;
        const bool applying = light->applying;
        light->applying = true;
        lv_slider_set_value(light->detail_hue_slider, hue, LV_ANIM_OFF);
        lv_slider_set_value(light->detail_sat_slider, sat, LV_ANIM_OFF);
        light->applying = applying;
    }
}

static void light_update_accent(light_ui_t *light, uint32_t tick)
{
    light_apply_styles(light, light_active_color(light, tick));
}

static void light_style_fx_button(lv_obj_t *btn, lv_obj_t *label, bool active,
                                  uint32_t color)
{
    if (btn == NULL) {
        return;
    }
    lv_obj_set_style_bg_color(btn,
                              lv_color_hex(active ? color : UI_COLOR_ELEVATED),
                              0);
    lv_obj_set_style_border_color(
        btn, lv_color_hex(active ? color : UI_COLOR_BORDER_HI), 0);
    if (label != NULL) {
        lv_obj_set_style_text_color(
            label, lv_color_hex(active ? UI_COLOR_BG : COLOR_TEXT), 0);
    }
}

static void light_style_state_pill(light_ui_t *light, const char *text,
                                   uint32_t color)
{
    if (light->state_pill != NULL) {
        ui_theme_pill_set(light->state_pill, light->state, text, tint(color, 5),
                          color, color);
    }
    if (light->detail_state_pill != NULL) {
        ui_theme_pill_set(light->detail_state_pill, light->detail_state, text,
                          tint(color, 5), color, color);
    }
}

static void light_refresh(light_ui_t *light)
{
    const char *state_text = light_state_text(light);
    const uint32_t state_color = light_state_color(state_text);
    const char *hint = light_hint_text(light);
    char name_buf[16];
    const int pct = light->brightness * 100 / 255;

    if (light->title != NULL) {
        lv_label_set_text(light->title,
                          light_display_name(light, name_buf, sizeof(name_buf)));
    }
    if (light->detail_title != NULL) {
        lv_label_set_text(light->detail_title,
                          light_display_name(light, name_buf, sizeof(name_buf)));
    }
    light_style_state_pill(light, state_text, state_color);

    if (light->power_label != NULL) {
        lv_label_set_text(light->power_label, light->on ? "TURN OFF" : "TURN ON");
    }
    if (light->brightness_label != NULL) {
        lv_label_set_text_fmt(light->brightness_label, "%d (%d%%)",
                              light->brightness, pct);
    }
    if (light->hint != NULL) {
        lv_label_set_text(light->hint, hint);
    }

    if (light->orb != NULL) {
        uint8_t rgb[3];
        light_active_rgb(light, rgb);
        ui_theme_fixture_icon_set(light->orb, light->on, rgb);
    }
    if (light->detail_orb != NULL) {
        uint8_t rgb[3];
        light_active_rgb(light, rgb);
        ui_theme_fixture_icon_set(light->detail_orb, light->on, rgb);
    }
    if (light->detail_pct != NULL) {
        lv_label_set_text_fmt(light->detail_pct, "%d%%", pct);
    }

    if (light->fx_pill != NULL) {
        if (light->script_running) {
            const bool anim = light->script_mode == HA_SCRIPT_ANIMATE;
            ui_theme_pill_set(light->fx_pill, light->fx_label,
                              anim ? "FX: ANIM" : "FX: SCENE",
                              tint(UI_COLOR_PURPLE, 6), UI_COLOR_PURPLE,
                              UI_COLOR_PURPLE);
            lv_obj_remove_flag(light->fx_pill, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(light->fx_pill, LV_OBJ_FLAG_HIDDEN);
        }
    }

    if (light->detail_power_label != NULL) {
        lv_label_set_text(light->detail_power_label,
                          light->on ? "TURN OFF" : "TURN ON");
    }
    if (light->detail_brightness_label != NULL) {
        lv_label_set_text_fmt(light->detail_brightness_label, "%d (%d%%)",
                              light->brightness, pct);
    }
    if (light->detail_hint != NULL) {
        lv_label_set_text(light->detail_hint, hint);
    }

    const bool supports_temp = light_supports_temp(light);
    const bool supports_rgb = light_supports_rgb(light);
    const bool supports_effect = light->effect_count > 0;
    const bool supports_script = light->script_available;

    section_show(light->detail_color_temp, supports_temp);
    section_show(light->detail_color_section, supports_rgb);
    section_show(light->detail_effect_section, supports_effect);
    section_show(light->detail_script_section, supports_script);

    light->applying = true;
    if (light->slider != NULL &&
        !lv_obj_has_state(light->slider, LV_STATE_PRESSED)) {
        lv_slider_set_value(light->slider, light->brightness, LV_ANIM_OFF);
    }
    if (light->detail_slider != NULL &&
        !lv_obj_has_state(light->detail_slider, LV_STATE_PRESSED)) {
        lv_slider_set_value(light->detail_slider, light->brightness,
                            LV_ANIM_OFF);
    }

    if (supports_temp) {
        int min_k = light->min_color_temp_k > 0 ? light->min_color_temp_k : 2700;
        int max_k = light->max_color_temp_k > min_k ? light->max_color_temp_k
                                                    : 6500;
        int value = light->color_temp_k;
        if (value < min_k) {
            value = min_k;
        } else if (value > max_k) {
            value = max_k;
        }
        if (light->detail_temp_slider != NULL) {
            lv_slider_set_range(light->detail_temp_slider, min_k, max_k);
            if (!lv_obj_has_state(light->detail_temp_slider,
                                  LV_STATE_PRESSED)) {
                lv_slider_set_value(light->detail_temp_slider, value,
                                    LV_ANIM_OFF);
            }
        }
        if (light->detail_temp_value != NULL) {
            lv_label_set_text_fmt(light->detail_temp_value, "%dK", value);
        }
    }
    light->applying = false;

    for (int i = 0; i < HA_EFFECT_COUNT; i++) {
        if (light->detail_effect_labels[i] == NULL) {
            continue;
        }
        if (i < light->effect_count && light->effects[i][0] != '\0') {
            lv_label_set_text(light->detail_effect_labels[i], light->effects[i]);
            lv_obj_remove_flag(lv_obj_get_parent(light->detail_effect_labels[i]),
                               LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(lv_obj_get_parent(light->detail_effect_labels[i]),
                            LV_OBJ_FLAG_HIDDEN);
        }
    }
    if (light->detail_effect_status != NULL) {
        lv_label_set_text_fmt(light->detail_effect_status, "Effect: %s",
                              light->effect[0] ? light->effect : "off");
    }

    const bool scene_active =
        light->script_running && light->script_mode == HA_SCRIPT_SCENE;
    const bool anim_active =
        light->script_running && light->script_mode == HA_SCRIPT_ANIMATE;
    if (light->detail_scene_label != NULL) {
        lv_label_set_text(light->detail_scene_label,
                          scene_active ? "STOP SCENE" : "SCENE");
    }
    if (light->detail_animate_label != NULL) {
        lv_label_set_text(light->detail_animate_label,
                          anim_active ? "STOP ANIM" : "ANIMATE");
    }
    light_style_fx_button(light->detail_scene_btn, light->detail_scene_label,
                          scene_active, COLOR_AMBER);
    light_style_fx_button(light->detail_animate_btn,
                          light->detail_animate_label, anim_active,
                          UI_COLOR_PURPLE);
    if (light->detail_script_status != NULL) {
        const char *status;
        if (!light->script_available) {
            status = "FX: no script";
        } else if (light->script_running) {
            status = light->script_mode == HA_SCRIPT_SCENE
                         ? "FX: scene running"
                         : "FX: animate running";
        } else {
            status = "FX: idle";
        }
        lv_label_set_text(light->detail_script_status, status);
        lv_obj_set_style_text_color(
            light->detail_script_status,
            lv_color_hex(light->script_running ? UI_COLOR_PURPLE : COLOR_MUTED),
            0);
    }

    light_update_accent(light, s_ticks);
}

static void light_pull(light_ui_t *light)
{
    ha_light_state_t state;
    const uint32_t now = lv_tick_get();

    if (ha_client_get_light(light->index, &state) && state.available) {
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
        light->script_running = state.script_running;
        light->script_mode = state.script_mode;

        if (light->pending) {
            const bool matches = (state.on == light->on) &&
                                 (!state.on || state.brightness == light->brightness);
            const bool expired = (int32_t)(now - light->pending_until_ms) >= 0;
            if (matches || expired) {
                light->pending = false;
            }
        }

        const bool dragging =
            (light->slider != NULL &&
             lv_obj_has_state(light->slider, LV_STATE_PRESSED)) ||
            (light->detail_slider != NULL &&
             lv_obj_has_state(light->detail_slider, LV_STATE_PRESSED)) ||
            (light->detail_temp_slider != NULL &&
             lv_obj_has_state(light->detail_temp_slider, LV_STATE_PRESSED));
        if (!light->pending && !dragging) {
            light->on = state.on;
            light->brightness = state.brightness;
            if (state.color_temp_k > 0) {
                light->color_temp_k = state.color_temp_k;
            }
            memcpy(light->rgb, state.rgb, sizeof(light->rgb));
            strlcpy(light->effect, state.effect, sizeof(light->effect));
        }
    } else {
        light->remote_valid = false;
        if (light->pending && (int32_t)(now - light->pending_until_ms) >= 0) {
            light->pending = false;
        }
    }
}

static void light_command_queued(light_ui_t *light, esp_err_t err)
{
    light->pending = (err == ESP_OK);
    if (light->pending) {
        light->pending_until_ms = lv_tick_get() + 5000;
    }
}

static void light_power_cb(lv_event_t *e)
{
    light_ui_t *light = (light_ui_t *)lv_event_get_user_data(e);
    if (light == NULL) {
        return;
    }

    light->on = !light->on;
    /* Queued by the HA client; this call never performs HTTP on the LVGL task. */
    light_command_queued(light, ha_client_set_light(light->index, light->on,
                                                     light->brightness));
    light_refresh(light);
}

static void light_slider_cb(lv_event_t *e)
{
    light_ui_t *light = (light_ui_t *)lv_event_get_user_data(e);
    if (light == NULL || light->applying) {
        return;
    }

    lv_obj_t *slider = lv_event_get_target(e);
    light->brightness = (int)lv_slider_get_value(slider);

    if (lv_event_get_code(e) == LV_EVENT_RELEASED) {
        const bool turn_on = light->on || light->brightness > 0;
        light->on = turn_on;
        light_command_queued(light, ha_client_set_light(light->index, turn_on,
                                                         light->brightness));
    } else {
        /* VALUE_CHANGED is preview only: no command per drag tick. */
        light->pending = false;
    }
    light_refresh(light);
}

static void light_temp_cb(lv_event_t *e)
{
    light_ui_t *light = (light_ui_t *)lv_event_get_user_data(e);
    if (light == NULL || light->applying) {
        return;
    }

    lv_obj_t *slider = lv_event_get_target(e);
    light->color_temp_k = (int)lv_slider_get_value(slider);

    if (lv_event_get_code(e) == LV_EVENT_RELEASED) {
        light->on = true;
        light_command_queued(
            light, ha_client_set_light_temp(light->index, light->color_temp_k));
    } else {
        light->pending = false;
    }
    light_refresh(light);
}

static void light_brightness_preset_cb(lv_event_t *e)
{
    const int packed = (int)(intptr_t)lv_event_get_user_data(e);
    const int index = LIGHT_CTX_INDEX(packed);
    const int percent = LIGHT_CTX_VALUE(packed);
    if (index < 0 || index >= HA_LIGHT_COUNT) {
        return;
    }

    light_ui_t *light = &s_lights[index];
    light->brightness = percent * 255 / 100;
    light->on = true;
    light_command_queued(light, ha_client_set_light(index, true,
                                                     light->brightness));
    light_refresh(light);
}

static void light_rgb_cb(lv_event_t *e)
{
    const int packed = (int)(intptr_t)lv_event_get_user_data(e);
    const int index = LIGHT_CTX_INDEX(packed);
    const int preset = LIGHT_CTX_VALUE(packed);
    if (index < 0 || index >= HA_LIGHT_COUNT || preset < 0 ||
        preset >= LIGHT_RGB_PRESET_COUNT) {
        return;
    }

    light_ui_t *light = &s_lights[index];
    memcpy(light->rgb, k_rgb_presets[preset], sizeof(light->rgb));
    light->on = true;
    light_command_queued(light,
                         ha_client_set_light_rgb(index, light->rgb[0],
                                                 light->rgb[1], light->rgb[2]));
    light_refresh(light);
}

static void light_quick_color_cb(lv_event_t *e)
{
    const int packed = (int)(intptr_t)lv_event_get_user_data(e);
    const int index = LIGHT_CTX_INDEX(packed);
    const int swatch = LIGHT_CTX_VALUE(packed);
    if (index < 0 || index >= HA_LIGHT_COUNT || swatch < 0 ||
        swatch >= CARD_QUICK_COLORS) {
        return;
    }

    light_ui_t *light = &s_lights[index];
    memcpy(light->rgb, k_quick_palette[swatch], sizeof(light->rgb));
    light->on = true;
    light_command_queued(light,
                         ha_client_set_light_rgb(index, light->rgb[0],
                                                 light->rgb[1],
                                                 light->rgb[2]));
    light_refresh(light);
}

static void light_palette_cb(lv_event_t *e)
{
    const int packed = (int)(intptr_t)lv_event_get_user_data(e);
    const int index = LIGHT_CTX_INDEX(packed);
    const int tile = LIGHT_CTX_VALUE(packed);
    if (index < 0 || index >= HA_LIGHT_COUNT || tile < 0 ||
        tile >= LIGHT_PALETTE_COUNT) {
        return;
    }

    light_ui_t *light = &s_lights[index];
    memcpy(light->rgb, k_full_palette[tile], sizeof(light->rgb));
    light->on = true;
    light_command_queued(light,
                         ha_client_set_light_rgb(index, light->rgb[0],
                                                 light->rgb[1],
                                                 light->rgb[2]));
    light_refresh(light);
}

static void light_hsv_slider_cb(lv_event_t *e)
{
    light_ui_t *light = (light_ui_t *)lv_event_get_user_data(e);
    if (light == NULL || light->applying) {
        return;
    }

    int hue = light->hue;
    int sat = light->sat;
    if (light->detail_hue_slider != NULL) {
        hue = (int)lv_slider_get_value(light->detail_hue_slider);
    }
    if (light->detail_sat_slider != NULL) {
        sat = (int)lv_slider_get_value(light->detail_sat_slider);
    }
    if (hue < 0) {
        hue = 0;
    } else if (hue > 359) {
        hue = 359;
    }
    if (sat < 0) {
        sat = 0;
    } else if (sat > 100) {
        sat = 100;
    }

    light->hue = hue;
    light->sat = sat;
    const lv_color_t c = lv_color_hsv_to_rgb((uint16_t)hue, (uint8_t)sat, 100);
    light->rgb[0] = c.red;
    light->rgb[1] = c.green;
    light->rgb[2] = c.blue;
    light->on = true;

    if (lv_event_get_code(e) == LV_EVENT_RELEASED) {
        /* One HTTP command per drag, on release only. */
        light_command_queued(light,
                             ha_client_set_light_rgb(light->index, light->rgb[0],
                                                     light->rgb[1],
                                                     light->rgb[2]));
    } else {
        light->pending = false;
    }
    light_refresh(light);
}

static void light_effect_cb(lv_event_t *e)
{
    const int packed = (int)(intptr_t)lv_event_get_user_data(e);
    const int index = LIGHT_CTX_INDEX(packed);
    const int effect = LIGHT_CTX_VALUE(packed);
    if (index < 0 || index >= HA_LIGHT_COUNT || effect < 0 ||
        effect >= HA_EFFECT_COUNT) {
        return;
    }

    light_ui_t *light = &s_lights[index];
    if (effect >= light->effect_count || light->effects[effect][0] == '\0') {
        return;
    }
    strlcpy(light->effect, light->effects[effect], sizeof(light->effect));
    light->on = true;
    light_command_queued(light, ha_client_set_light_effect(index, light->effect));
    light_refresh(light);
}

static void light_script_cb(lv_event_t *e)
{
    const int packed = (int)(intptr_t)lv_event_get_user_data(e);
    const int index = LIGHT_CTX_INDEX(packed);
    const ha_script_mode_t mode = (ha_script_mode_t)LIGHT_CTX_VALUE(packed);
    if (index < 0 || index >= HA_LIGHT_COUNT) {
        return;
    }

    light_ui_t *light = &s_lights[index];
    esp_err_t err;
    if (light->script_running && light->script_mode == mode) {
        err = ha_client_stop_script(index);
        if (err == ESP_OK) {
            light->script_running = false;
        }
    } else {
        err = ha_client_run_script(index, mode);
        if (err == ESP_OK) {
            light->script_running = true;
            light->script_mode = mode;
        }
    }
    light_refresh(light);
}

static void update_lights(void)
{
    for (int i = 0; i < HA_LIGHT_COUNT; i++) {
        light_pull(&s_lights[i]);
        light_refresh(&s_lights[i]);
    }
}

static void all_on_cb(lv_event_t *e)
{
    (void)e;
    for (int i = 0; i < HA_LIGHT_COUNT; i++) {
        light_ui_t *light = &s_lights[i];
        light->on = true;
        if (light->brightness <= 0) {
            light->brightness = 200;
        }
        light_command_queued(light,
                             ha_client_set_light(i, true, light->brightness));
        light_refresh(light);
    }
}

static void all_off_cb(lv_event_t *e)
{
    (void)e;
    for (int i = 0; i < HA_LIGHT_COUNT; i++) {
        light_ui_t *light = &s_lights[i];
        light->on = false;
        light_command_queued(light,
                             ha_client_set_light(i, false, light->brightness));
        light_refresh(light);
    }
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
    make_button(detail, "BACK", 38, 20, 96, 40, &lv_font_montserrat_14,
                back_clicked_cb, NULL, NULL);
    ui_theme_label(detail, title, &lv_font_montserrat_28, COLOR_TEXT, 150, 24);
}

static void build_clock_detail(lv_obj_t *detail)
{
    lv_obj_t *card = ui_theme_card(detail, 112, 110, 800, 390);
    ui_theme_accent_bar(card, UI_COLOR_CYAN);
    ui_theme_label(card, "LOCAL TIME", &lv_font_montserrat_14, COLOR_ACCENT, 40,
                   20);
    s_ui.clock_detail.time = ui_theme_label(card, "--:--:--",
                                            &lv_font_montserrat_48, COLOR_TEXT,
                                            40, 56);
    s_ui.clock_detail.date = ui_theme_label(card, "waiting for NTP",
                                            &lv_font_montserrat_28, COLOR_TEXT,
                                            40, 140);
    s_ui.clock_detail.tz = ui_theme_label(card, "TZ: " CONFIG_APP_TIMEZONE,
                                          &lv_font_montserrat_20, COLOR_MUTED,
                                          40, 200);
    s_ui.clock_detail.sync_pill = ui_theme_pill(
        card, "WAIT NTP", tint(COLOR_AMBER, 5), COLOR_AMBER, COLOR_AMBER, 40,
        236, 26, &s_ui.clock_detail.sync_label);
    ui_theme_label(card,
                   "SNTP polls pool.ntp.org. The dashboard shows 'not synced' until\n"
                   "the system clock is valid; it never displays 1970.",
                   &lv_font_montserrat_14, COLOR_DIM, 40, 296);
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

    lv_obj_t *card = ui_theme_card(detail, 28, 76, 968, 504);
    ui_theme_accent_bar(card, UI_COLOR_CYAN);

    /* Top row: current conditions hero + telemetry. */
    lv_obj_t *hero = make_panel(card, 20, 12, 480, 114, UI_COLOR_ELEVATED);
    s_ui.weather_detail.icon =
        ui_theme_weather_icon_create(hero, 16, 12, 90);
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
        ui_theme_label(mid, "Hourly live", &lv_font_montserrat_14, COLOR_MUTED,
                       600, 8);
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
            ui_theme_weather_icon_create(slot, 48, 26, 48);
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
            ui_theme_weather_icon_create(col, 39, 26, 44);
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
    lv_obj_t *net = ui_theme_card(detail, 38, 96, 460, 430);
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

    lv_obj_t *audio = ui_theme_card(detail, 526, 96, 460, 430);
    ui_theme_accent_bar(audio, UI_COLOR_PURPLE);
    ui_theme_label(audio, "AUDIO  /  ES7210", &lv_font_montserrat_20,
                   COLOR_ACCENT, 24, 18);

    ui_theme_label(audio, "L", &lv_font_montserrat_14, COLOR_TEXT, 24, 56);
    s_ui.status_detail.bar_l = make_meter(audio, 52, 58, 260, 16, COLOR_ACCENT);
    s_ui.status_detail.dbfs_l = ui_theme_label(audio, "-- dBFS",
                                               &lv_font_montserrat_14,
                                               COLOR_TEXT, 330, 54);

    ui_theme_label(audio, "R", &lv_font_montserrat_14, COLOR_TEXT, 24, 96);
    s_ui.status_detail.bar_r = make_meter(audio, 52, 98, 260, 16, 0xE879F9);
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

static void build_light_detail(lv_obj_t *detail, int index)
{
    light_ui_t *light = &s_lights[index];
    /* The card/detail widgets are new, so force a full style pass. */
    light->applied_valid = false;

    lv_obj_t *card = ui_theme_card(detail, 28, 76, 968, 504);
    ui_theme_accent_bar(card, UI_COLOR_CYAN);

    lv_obj_t *hero = make_panel(card, 24, 12, 440, 112, UI_COLOR_ELEVATED);
    light->detail_orb =
        ui_theme_fixture_icon_create(hero, index, 16, 20, 56);
    light->detail_state_pill = ui_theme_pill(
        hero, "UNSET", tint(COLOR_AMBER, 5), COLOR_AMBER, COLOR_AMBER,
        92, 12, 24, &light->detail_state);
    light->detail_pct = ui_theme_label(hero, "0%", &lv_font_montserrat_28,
                                       COLOR_TEXT, 92, 40);
    const char *entity = ha_client_light_entity(index);
    lv_obj_t *entity_label = ui_theme_label(
        hero, entity[0] ? entity : "entity not set", &lv_font_montserrat_14,
        COLOR_MUTED, 92, 74);
    lv_obj_set_width(entity_label, 180);
    lv_label_set_long_mode(entity_label, LV_LABEL_LONG_DOT);
    light->detail_power_btn = make_button(
        hero, "TURN ON", 280, 28, 144, 56, &lv_font_montserrat_20,
        light_power_cb, light, &light->detail_power_label);

    /* Left: brightness. */
    lv_obj_t *bright = make_panel(card, 24, 136, 440, 128,
                                  UI_COLOR_CARD_ALT);
    ui_theme_label(bright, "BRIGHTNESS (0-255)", &lv_font_montserrat_14,
                   COLOR_DIM, 14, 10);
    light->detail_brightness_label = ui_theme_label(
        bright, "255 (100%)", &lv_font_montserrat_14, COLOR_TEXT, 14, 8);
    lv_obj_set_width(light->detail_brightness_label, 412);
    lv_obj_set_style_text_align(light->detail_brightness_label,
                                LV_TEXT_ALIGN_RIGHT, 0);
    light->detail_slider = make_slider(bright, 14, 34, 412, 20, 0, 255,
                                       light->brightness, light_slider_cb,
                                       light);
    static const int preset_pct[4] = { 25, 50, 75, 100 };
    for (int i = 0; i < 4; i++) {
        char label[8];
        snprintf(label, sizeof(label), "%d%%", preset_pct[i]);
        make_button(bright, label, 14 + i * 104, 66, 96, 40,
                    &lv_font_montserrat_14, light_brightness_preset_cb,
                    LIGHT_CTX(index, preset_pct[i]), NULL);
    }

    /* Left: color temperature. */
    light->detail_color_temp = make_panel(card, 24, 272, 440, 92,
                                          UI_COLOR_CARD_ALT);
    ui_theme_label(light->detail_color_temp, "COLOR TEMPERATURE",
                   &lv_font_montserrat_14, COLOR_DIM, 14, 8);
    light->detail_temp_value = ui_theme_label(light->detail_color_temp, "4000K",
                                              &lv_font_montserrat_20,
                                              COLOR_TEXT, 340, 4);
    lv_obj_set_width(light->detail_temp_value, 86);
    lv_obj_set_style_text_align(light->detail_temp_value, LV_TEXT_ALIGN_RIGHT, 0);
    light->detail_temp_slider =
        make_slider(light->detail_color_temp, 14, 32, 412, 20, 2700, 6500,
                    light->color_temp_k, light_temp_cb, light);
    lv_obj_set_style_bg_color(light->detail_temp_slider, lv_color_hex(0xF5B26E),
                              LV_PART_MAIN);
    lv_obj_set_style_bg_grad_color(light->detail_temp_slider,
                                   lv_color_hex(0xCDE8FF), LV_PART_MAIN);
    lv_obj_set_style_bg_grad_dir(light->detail_temp_slider, LV_GRAD_DIR_HOR,
                                 LV_PART_MAIN);
    lv_obj_set_style_bg_opa(light->detail_temp_slider, LV_OPA_TRANSP,
                            LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(light->detail_temp_slider, lv_color_hex(COLOR_AMBER),
                              LV_PART_KNOB);
    ui_theme_label(light->detail_color_temp, "2700K WARM",
                   &lv_font_montserrat_14, COLOR_DIM, 14, 60);
    lv_obj_t *cool = ui_theme_label(light->detail_color_temp, "6500K COOL",
                                    &lv_font_montserrat_14, COLOR_DIM, 300, 60);
    lv_obj_set_width(cool, 126);
    lv_obj_set_style_text_align(cool, LV_TEXT_ALIGN_RIGHT, 0);

    light->detail_hint = ui_theme_label(card, "HA offline - local preview",
                                        &lv_font_montserrat_14, COLOR_MUTED,
                                        24, 380);
    lv_obj_set_width(light->detail_hint, 440);
    lv_label_set_long_mode(light->detail_hint, LV_LABEL_LONG_WRAP);

    /* Right: free-choice color palette, hue/saturation and preview. */
    light->detail_color_section = make_panel(card, 496, 12, 444, 222,
                                             UI_COLOR_CARD_ALT);
    ui_theme_label(light->detail_color_section, "COLOR PALETTE",
                   &lv_font_montserrat_14, COLOR_DIM, 14, 8);
    light->detail_rgb_hex = ui_theme_label(
        light->detail_color_section, "#FFB46B", &lv_font_montserrat_14,
        COLOR_TEXT, 310, 8);
    lv_obj_set_width(light->detail_rgb_hex, 120);
    lv_obj_set_style_text_align(light->detail_rgb_hex, LV_TEXT_ALIGN_RIGHT, 0);

    for (int i = 0; i < LIGHT_PALETTE_COUNT; i++) {
        light->detail_palette_tiles[i] = make_color_swatch(
            light->detail_color_section, 14 + (i % 8) * 53,
            30 + (i / 8) * 38, 47, 32, 8, k_full_palette[i], 2,
            UI_COLOR_BORDER, light_palette_cb, LIGHT_CTX(index, i));
    }

    /* Continuous 360 degree hue slider over a 6-segment rainbow bar. */
    ui_theme_label(light->detail_color_section, "HUE", &lv_font_montserrat_14,
                   COLOR_DIM, 14, 114);
    static const uint32_t k_hue_stops[7] = {
        0xFF0000, 0xFFFF00, 0x00FF00, 0x00FFFF, 0x0000FF, 0xFF00FF, 0xFF0000,
    };
    for (int i = 0; i < 6; i++) {
        make_gradient_strip(light->detail_color_section, 72 + i * 47, 116, 47,
                            14, k_hue_stops[i], k_hue_stops[i + 1]);
    }
    light->detail_hue_slider =
        make_slider(light->detail_color_section, 72, 114, 282, 18, 0, 359,
                    light->hue, light_hsv_slider_cb, light);
    lv_obj_set_style_bg_opa(light->detail_hue_slider, LV_OPA_TRANSP,
                            LV_PART_MAIN);
    lv_obj_set_style_bg_opa(light->detail_hue_slider, LV_OPA_TRANSP,
                            LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(light->detail_hue_slider,
                              lv_color_hex(0xFFFFFF), LV_PART_KNOB);
    lv_obj_set_style_pad_all(light->detail_hue_slider, 4, LV_PART_KNOB);

    /* Continuous saturation slider: gray -> the selected vivid hue. */
    ui_theme_label(light->detail_color_section, "SAT", &lv_font_montserrat_14,
                   COLOR_DIM, 14, 146);
    light->detail_sat_slider =
        make_slider(light->detail_color_section, 72, 146, 282, 16, 0, 100,
                    light->sat, light_hsv_slider_cb, light);
    lv_obj_set_style_bg_color(light->detail_sat_slider,
                              lv_color_hex(UI_COLOR_MUTED), LV_PART_MAIN);
    lv_obj_set_style_bg_grad_color(light->detail_sat_slider,
                                   lv_color_hex(UI_COLOR_CYAN), LV_PART_MAIN);
    lv_obj_set_style_bg_grad_dir(light->detail_sat_slider, LV_GRAD_DIR_HOR,
                                 LV_PART_MAIN);
    lv_obj_set_style_bg_opa(light->detail_sat_slider, LV_OPA_TRANSP,
                            LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(light->detail_sat_slider,
                              lv_color_hex(0xFFFFFF), LV_PART_KNOB);

    /* Live color preview swatch. */
    light->detail_color_preview =
        make_panel(light->detail_color_section, 368, 114, 62, 50,
                   UI_COLOR_CARD_ALT);
    lv_obj_set_style_radius(light->detail_color_preview, 10, 0);
    lv_obj_set_style_border_width(light->detail_color_preview, 2, 0);
    lv_obj_set_style_border_color(light->detail_color_preview,
                                  lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_shadow_width(light->detail_color_preview, 14, 0);
    lv_obj_set_style_shadow_ofs_x(light->detail_color_preview, 0, 0);
    lv_obj_set_style_shadow_ofs_y(light->detail_color_preview, 0, 0);
    lv_obj_set_style_shadow_opa(light->detail_color_preview, LV_OPA_50, 0);

    /* Quick named presets stay one tap away. */
    for (int i = 0; i < LIGHT_RGB_PRESET_COUNT; i++) {
        make_button(light->detail_color_section, k_rgb_preset_names[i],
                    14 + i * 70, 176, 66, 32, &lv_font_montserrat_14,
                    light_rgb_cb, LIGHT_CTX(index, i), NULL);
    }

    /* Right: effects. */
    light->detail_effect_section = make_panel(card, 496, 242, 444, 110,
                                              UI_COLOR_CARD_ALT);
    ui_theme_label(light->detail_effect_section, "EFFECTS",
                   &lv_font_montserrat_14, COLOR_DIM, 14, 10);
    for (int i = 0; i < HA_EFFECT_COUNT; i++) {
        make_button(light->detail_effect_section, "EFFECT", 14 + i * 104, 32,
                    98, 38, &lv_font_montserrat_14, light_effect_cb,
                    LIGHT_CTX(index, i), &light->detail_effect_labels[i]);
    }
    light->detail_effect_status =
        ui_theme_label(light->detail_effect_section, "Effect: off",
                       &lv_font_montserrat_14, COLOR_MUTED, 14, 78);
    lv_obj_set_width(light->detail_effect_status, 416);
    lv_label_set_long_mode(light->detail_effect_status, LV_LABEL_LONG_DOT);

    /* Right: scenes / FX. */
    light->detail_script_section = make_panel(card, 496, 360, 444, 128,
                                              UI_COLOR_CARD_ALT);
    ui_theme_label(light->detail_script_section, "SCENES / FX",
                   &lv_font_montserrat_14, COLOR_DIM, 14, 10);
    light->detail_scene_btn = make_button(
        light->detail_script_section, "SCENE", 14, 32, 200, 54,
        &lv_font_montserrat_20, light_script_cb,
        LIGHT_CTX(index, HA_SCRIPT_SCENE), &light->detail_scene_label);
    light->detail_animate_btn = make_button(
        light->detail_script_section, "ANIMATE", 230, 32, 200, 54,
        &lv_font_montserrat_20, light_script_cb,
        LIGHT_CTX(index, HA_SCRIPT_ANIMATE), &light->detail_animate_label);
    light->detail_script_status = ui_theme_label(
        light->detail_script_section, "FX: idle", &lv_font_montserrat_14,
        COLOR_MUTED, 14, 96);
    lv_obj_set_width(light->detail_script_status, 416);
    lv_label_set_long_mode(light->detail_script_status, LV_LABEL_LONG_DOT);
}

static void detail_close_now(void)
{
    if (s_ui.detail == NULL) {
        return;
    }

    lv_obj_t *detail = s_ui.detail;
    s_ui.detail = NULL;
    s_ui.detail_kind = -1;

    memset(&s_ui.clock_detail, 0, sizeof(s_ui.clock_detail));
    memset(&s_ui.weather_detail, 0, sizeof(s_ui.weather_detail));
    memset(&s_ui.status_detail, 0, sizeof(s_ui.status_detail));
    for (int i = 0; i < HA_LIGHT_COUNT; i++) {
        s_lights[i].detail_title = NULL;
        s_lights[i].detail_state = NULL;
        s_lights[i].detail_state_pill = NULL;
        s_lights[i].detail_power_label = NULL;
        s_lights[i].detail_power_btn = NULL;
        s_lights[i].detail_orb = NULL;
        s_lights[i].detail_pct = NULL;
        s_lights[i].detail_slider = NULL;
        s_lights[i].detail_brightness_label = NULL;
        s_lights[i].detail_hint = NULL;
        s_lights[i].detail_color_temp = NULL;
        s_lights[i].detail_temp_value = NULL;
        s_lights[i].detail_temp_slider = NULL;
        s_lights[i].detail_color_section = NULL;
        s_lights[i].detail_effect_section = NULL;
        s_lights[i].detail_effect_status = NULL;
        s_lights[i].detail_script_section = NULL;
        s_lights[i].detail_scene_label = NULL;
        s_lights[i].detail_animate_label = NULL;
        s_lights[i].detail_scene_btn = NULL;
        s_lights[i].detail_animate_btn = NULL;
        s_lights[i].detail_script_status = NULL;
        s_lights[i].detail_rgb_hex = NULL;
        s_lights[i].detail_hue_slider = NULL;
        s_lights[i].detail_sat_slider = NULL;
        s_lights[i].detail_color_preview = NULL;
        s_lights[i].applied_valid = false;
        for (int j = 0; j < LIGHT_PALETTE_COUNT; j++) {
            s_lights[i].detail_palette_tiles[j] = NULL;
        }
        for (int j = 0; j < HA_EFFECT_COUNT; j++) {
            s_lights[i].detail_effect_labels[j] = NULL;
        }
    }

    lv_obj_delete(detail);
    if (s_ui.grid != NULL) {
        lv_obj_remove_flag(s_ui.grid, LV_OBJ_FLAG_HIDDEN);
    }
}

static void detail_open_now(int kind)
{
    if (s_ui.dash == NULL || s_ui.grid == NULL || s_ui.detail != NULL) {
        return;
    }

    lv_obj_add_flag(s_ui.grid, LV_OBJ_FLAG_HIDDEN);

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
    s_ui.detail_kind = kind;

    if (kind == CARD_CLOCK) {
        add_detail_header(detail, "CLOCK");
        build_clock_detail(detail);
        update_clock();
    } else if (kind == CARD_WEATHER) {
        add_detail_header(detail, "WEATHER");
        build_weather_detail(detail);
        update_weather();
        update_weather_animation();
    } else if (kind == CARD_STATUS) {
        add_detail_header(detail, "STATUS");
        build_status_detail(detail);
        update_status_network();
        update_status_audio();
    } else if (kind >= CARD_LIGHT_0 && kind < CARD_LIGHT_0 + HA_LIGHT_COUNT) {
        const int index = kind - CARD_LIGHT_0;
        char fallback[16];
        const char *name =
            light_display_name(&s_lights[index], fallback, sizeof(fallback));
        char title[40];
        snprintf(title, sizeof(title), "%s", name);
        add_detail_header(detail, title);
        build_light_detail(detail, index);
        light_refresh(&s_lights[index]);
    }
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
        ESP_LOGW(TAG, "could not defer detail transition");
    }
}

static void detail_request_open(int kind)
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

static void detail_request_close(void)
{
    if (s_ui.detail == NULL || s_async_pending) {
        return;
    }
    s_close_requested = true;
    s_open_requested = false;
    s_async_pending = true;
    request_detail_async();
}

/* ------------------------------------------------------------------------- */
/* Card grid                                                                 */
/* ------------------------------------------------------------------------- */

static void build_clock_card(lv_obj_t *grid)
{
    lv_obj_t *card = ui_theme_card(grid, 28, 78, 312, 198);
    make_card_clickable(card, CARD_CLOCK);
    ui_theme_accent_bar(card, UI_COLOR_CYAN);

    ui_theme_label(card, "CLOCK", &lv_font_montserrat_14, COLOR_ACCENT, 18, 14);
    s_ui.clock.time = ui_theme_label(card, "--:--", &lv_font_montserrat_48,
                                     COLOR_TEXT, 16, 30);
    s_ui.clock.seconds = ui_theme_label(card, ":--", &lv_font_montserrat_20,
                                        COLOR_ACCENT, 192, 56);
    s_ui.clock.bar = make_meter(card, 18, 96, 276, 4, COLOR_ACCENT);
    lv_bar_set_range(s_ui.clock.bar, 0, 59);
    s_ui.clock.date = ui_theme_label(card, "waiting for NTP",
                                     &lv_font_montserrat_14, COLOR_MUTED, 18,
                                     108);
    s_ui.clock.sync_pill = ui_theme_pill(
        card, "WAIT NTP", tint(COLOR_AMBER, 5), COLOR_AMBER, COLOR_AMBER, 18,
        134, 22, &s_ui.clock.sync_label);
    ui_theme_label(card, "Tap for details", &lv_font_montserrat_14, COLOR_DIM,
                   18, 168);
}

static void build_weather_card(lv_obj_t *grid)
{
    lv_obj_t *card = ui_theme_card(grid, 356, 78, 312, 198);
    make_card_clickable(card, CARD_WEATHER);
    ui_theme_accent_bar(card, UI_COLOR_CYAN);

    ui_theme_label(card, "WEATHER", &lv_font_montserrat_14, COLOR_ACCENT, 18, 14);
    s_ui.weather.value = ui_theme_label(card, "--", &lv_font_montserrat_48,
                                        COLOR_TEXT, 16, 28);
    s_ui.weather.condition = ui_theme_label(card, "Not configured",
                                            &lv_font_montserrat_20,
                                            COLOR_MUTED, 18, 88);
    lv_obj_set_width(s_ui.weather.condition, 176);
    lv_label_set_long_mode(s_ui.weather.condition, LV_LABEL_LONG_DOT);
    s_ui.weather.icon = ui_theme_weather_icon_create(card, 204, 34, 88);

    lv_obj_t *divider = lv_obj_create(card);
    lv_obj_set_pos(divider, 16, 124);
    lv_obj_set_size(divider, 280, 1);
    lv_obj_remove_flag(divider, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(divider, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_bg_color(divider, lv_color_hex(UI_COLOR_BORDER), 0);
    lv_obj_set_style_bg_opa(divider, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(divider, 0, 0);
    lv_obj_set_style_radius(divider, 0, 0);
    lv_obj_set_style_pad_all(divider, 0, 0);

    s_ui.weather.entity = ui_theme_label(card, "entity not set",
                                         &lv_font_montserrat_14, COLOR_MUTED,
                                         18, 132);
    lv_obj_set_width(s_ui.weather.entity, 176);
    lv_label_set_long_mode(s_ui.weather.entity, LV_LABEL_LONG_DOT);
    s_ui.weather.pill = ui_theme_pill(
        card, "HA OFFLINE", tint(COLOR_RED, 5), COLOR_RED, COLOR_RED, 196, 128,
        22, &s_ui.weather.pill_label);
    s_ui.weather.meta = ui_theme_label(card, "Tap for today & 7-day forecast",
                                       &lv_font_montserrat_14, COLOR_MUTED, 18,
                                       152);
    lv_obj_set_width(s_ui.weather.meta, 276);
    lv_label_set_long_mode(s_ui.weather.meta, LV_LABEL_LONG_DOT);
}

static void build_status_card(lv_obj_t *grid)
{
    lv_obj_t *card = ui_theme_card(grid, 684, 78, 312, 198);
    make_card_clickable(card, CARD_STATUS);
    ui_theme_accent_bar(card, UI_COLOR_CYAN);

    ui_theme_label(card, "STATUS", &lv_font_montserrat_14, COLOR_ACCENT, 18, 12);

    lv_obj_t *net = make_panel(card, 12, 32, 288, 58, UI_COLOR_CARD_ALT);
    s_ui.status.wifi = ui_theme_label(net, "initializing...",
                                      &lv_font_montserrat_14, COLOR_AMBER, 10,
                                      6);
    s_ui.status.bars = ui_theme_wifi_bars_create(net, 250, 6);
    s_ui.status.ip = ui_theme_label(net, "IP: ---  |  0 dBm",
                                    &lv_font_montserrat_14, COLOR_MUTED, 10, 30);

    ui_theme_label(card, "MIC ES7210", &lv_font_montserrat_14, COLOR_MUTED, 18,
                   98);
    s_ui.status.dbfs = ui_theme_label(card, "no signal", &lv_font_montserrat_14,
                                      COLOR_TEXT, 18, 98);
    lv_obj_set_width(s_ui.status.dbfs, 276);
    lv_obj_set_style_text_align(s_ui.status.dbfs, LV_TEXT_ALIGN_RIGHT, 0);
    s_ui.status.bar = make_meter(card, 18, 118, 276, 10, COLOR_ACCENT);
    lv_obj_set_style_bg_grad_color(s_ui.status.bar, lv_color_hex(COLOR_RED),
                                   LV_PART_INDICATOR);
    lv_obj_set_style_bg_grad_dir(s_ui.status.bar, LV_GRAD_DIR_HOR,
                                 LV_PART_INDICATOR);

    make_button(card, "OPEN DIAGNOSTICS", 18, 150, 276, 36,
                &lv_font_montserrat_14, diagnostics_clicked_cb, NULL, NULL);
}

static void build_light_card(lv_obj_t *grid, int index)
{
    const int x = 28 + index * 245;
    light_ui_t *light = &s_lights[index];

    light->index = index;
    light->on = false;
    light->brightness = 255;
    light->color_modes = HA_COLOR_MODE_BRIGHTNESS;
    light->min_color_temp_k = 2700;
    light->max_color_temp_k = 6500;
    light->color_temp_k = 4000;
    light->remote_valid = false;
    light->applying = false;

    lv_obj_t *card = ui_theme_card(grid, x, 292, 232, 290);
    make_card_clickable(card, CARD_LIGHT_0 + index);
    light->card = card;
    light->ambient = make_ambient_glow(card, 1, 1, 230, 82);
    light->accent = ui_theme_accent_bar(card, UI_COLOR_BORDER);

    light->orb = ui_theme_fixture_icon_create(card, index, 14, 14, 46);
    light->power_btn = ui_theme_card(card, 160, 14, 58, 46);
    lv_obj_add_flag(light->power_btn, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_bg_color(light->power_btn, lv_color_hex(UI_COLOR_ELEVATED),
                              0);
    lv_obj_set_style_bg_grad_dir(light->power_btn, LV_GRAD_DIR_NONE, 0);
    lv_obj_set_style_shadow_width(light->power_btn, 0, 0);
    lv_obj_set_style_bg_color(light->power_btn, lv_color_hex(UI_COLOR_PRESSED),
                              LV_STATE_PRESSED);
    lv_obj_set_style_border_color(light->power_btn,
                                  lv_color_hex(UI_COLOR_BORDER_HI), 0);
    lv_obj_set_style_radius(light->power_btn, 12, 0);
    light->power_icon = ui_theme_label(light->power_btn, LV_SYMBOL_POWER,
                                       &lv_font_montserrat_20, COLOR_MUTED, 0,
                                       0);
    lv_obj_center(light->power_icon);
    lv_obj_add_event_cb(light->power_btn, light_power_cb, LV_EVENT_CLICKED,
                        light);

    char title[16];
    snprintf(title, sizeof(title), "LIGHT %d", index);
    light->title = ui_theme_label(card, title, &lv_font_montserrat_20,
                                  COLOR_TEXT, 14, 64);
    lv_obj_set_width(light->title, 120);
    lv_label_set_long_mode(light->title, LV_LABEL_LONG_DOT);

    ui_theme_pill(card, k_member_names[index], UI_COLOR_CARD_ALT,
                  UI_COLOR_BORDER_HI, COLOR_MUTED, 14, 92, 20, NULL);
    light->state_pill = ui_theme_pill(
        card, "UNSET", tint(COLOR_DIM, 5), COLOR_DIM, COLOR_DIM, 116, 92, 20,
        &light->state);
    light->fx_pill = ui_theme_pill(card, "FX: SCENE",
                                   tint(UI_COLOR_PURPLE, 6), UI_COLOR_PURPLE,
                                   UI_COLOR_PURPLE, 140, 116, 20,
                                   &light->fx_label);
    lv_obj_add_flag(light->fx_pill, LV_OBJ_FLAG_HIDDEN);

    const char *entity = ha_client_light_entity(index);
    lv_obj_t *entity_label = ui_theme_label(card,
                                            entity[0] ? entity : "entity not set",
                                            &lv_font_montserrat_14,
                                            COLOR_MUTED, 14, 118);
    lv_obj_set_width(entity_label, 130);
    lv_label_set_long_mode(entity_label, LV_LABEL_LONG_DOT);

    lv_obj_t *box = make_panel(card, 10, 144, 212, 134, UI_COLOR_CARD_ALT);
    ui_theme_label(box, "BRIGHTNESS", &lv_font_montserrat_14, COLOR_DIM, 10, 6);
    light->brightness_label = ui_theme_label(box, "255 (100%)",
                                             &lv_font_montserrat_14,
                                             COLOR_TEXT, 10, 6);
    lv_obj_set_width(light->brightness_label, 192);
    lv_obj_set_style_text_align(light->brightness_label, LV_TEXT_ALIGN_RIGHT, 0);
    light->slider = make_slider(box, 10, 28, 192, 14, 0, 255, light->brightness,
                                light_slider_cb, light);

    /* One-tap free-choice color row. */
    for (int i = 0; i < CARD_QUICK_COLORS; i++) {
        make_color_swatch(box, 10 + i * 24, 54, 20, 20, LV_RADIUS_CIRCLE,
                          k_quick_palette[i], 1, 0xFFFFFF,
                          light_quick_color_cb, LIGHT_CTX(index, i));
    }

    light->color_dot = lv_obj_create(box);
    lv_obj_set_pos(light->color_dot, 10, 84);
    lv_obj_set_size(light->color_dot, 10, 10);
    lv_obj_remove_flag(light->color_dot, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(light->color_dot, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_bg_color(light->color_dot, lv_color_hex(COLOR_DIM), 0);
    lv_obj_set_style_bg_opa(light->color_dot, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(light->color_dot, 0, 0);
    lv_obj_set_style_radius(light->color_dot, LV_RADIUS_CIRCLE, 0);
    light->hint = ui_theme_label(box, "HA offline - local preview",
                                 &lv_font_montserrat_14, COLOR_DIM, 26, 84);
    lv_obj_set_width(light->hint, 176);
    lv_label_set_long_mode(light->hint, LV_LABEL_LONG_DOT);
}

static void dashboard_timer_cb(lv_timer_t *timer)
{
    (void)timer;

    const uint32_t tick = ++s_ticks;

    update_status_audio();
    update_weather_animation();

    for (int i = 0; i < HA_LIGHT_COUNT; i++) {
        light_update_accent(&s_lights[i], tick);
    }

    if ((tick % HA_TICK_DIVIDER) == 0) {
        update_weather();
        update_lights();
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
    s_ui.detail_kind = -1;
    s_ticks = 0;
    s_async_pending = false;
    s_open_requested = false;
    s_close_requested = false;
    s_requested_kind = 0;
    snprintf(s_weather_condition, sizeof(s_weather_condition), "cloudy");

    s_ui.dash = lv_obj_create(parent);
    lv_obj_set_pos(s_ui.dash, 0, 0);
    lv_obj_set_size(s_ui.dash, BSP_LCD_H_RES, BSP_LCD_V_RES);
    lv_obj_remove_flag(s_ui.dash, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_opa(s_ui.dash, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_ui.dash, 0, 0);
    lv_obj_set_style_radius(s_ui.dash, 0, 0);
    lv_obj_set_style_pad_all(s_ui.dash, 0, 0);

    s_ui.grid = lv_obj_create(s_ui.dash);
    lv_obj_set_pos(s_ui.grid, 0, 0);
    lv_obj_set_size(s_ui.grid, BSP_LCD_H_RES, BSP_LCD_V_RES);
    lv_obj_remove_flag(s_ui.grid, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_opa(s_ui.grid, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_ui.grid, 0, 0);
    lv_obj_set_style_radius(s_ui.grid, 0, 0);
    lv_obj_set_style_pad_all(s_ui.grid, 0, 0);

    ui_theme_icon_badge(s_ui.grid, 28, 14, 38, UI_COLOR_CYAN, LV_SYMBOL_HOME,
                        &lv_font_montserrat_20, NULL);
    ui_theme_label(s_ui.grid, "DASHBOARD", &lv_font_montserrat_28, COLOR_TEXT,
                   76, 18);
    s_ui.ha_pill = ui_theme_pill(s_ui.grid, "HA OFFLINE", tint(COLOR_RED, 5),
                                 COLOR_RED, COLOR_RED, 246, 22, 26,
                                 &s_ui.ha_label);
    s_ui.header_date = ui_theme_label(s_ui.grid,
                                      "Card grid  /  clock not synced",
                                      &lv_font_montserrat_14, COLOR_MUTED, 78,
                                      54);

    make_button(s_ui.grid, "ALL ON", 710, 16, 92, 36,
                &lv_font_montserrat_14, all_on_cb, NULL, NULL);
    make_button(s_ui.grid, "ALL OFF", 810, 16, 92, 36,
                &lv_font_montserrat_14, all_off_cb, NULL, NULL);

    build_clock_card(s_ui.grid);
    build_weather_card(s_ui.grid);
    build_status_card(s_ui.grid);
    for (int i = 0; i < HA_LIGHT_COUNT; i++) {
        build_light_card(s_ui.grid, i);
    }

    update_header();
    update_clock();
    update_weather();
    update_status_network();
    update_status_audio();
    update_lights();
    update_weather_animation();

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

    s_async_pending = false;
    s_open_requested = false;
    s_close_requested = false;
    s_requested_kind = 0;
    s_ticks = 0;
    memset(&s_ui, 0, sizeof(s_ui));
    memset(s_lights, 0, sizeof(s_lights));

    bsp_display_unlock();
}

const app_desc_t dashboard_app = {
    .id = "dashboard",
    .title = "Dashboard",
    .description = "Clock, weather, status and four light cards.",
    .mount = dashboard_mount,
    .unmount = dashboard_unmount,
};
