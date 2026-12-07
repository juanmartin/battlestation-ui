/*
 * UI v3 home screen (docs/UI_V3_SPEC.md section 5): top bar, room tiles,
 * scenes row, offline card, Apps sheet and toast.
 *
 * Every object is built once per mount and only shown, hidden or restyled
 * afterwards. Style setters run only when the value changes, nothing here
 * allocates per tick, and there are no shadows, gradients or clip_corner.
 * All functions run on the LVGL task (dashboard timer or event callbacks).
 */

#include "dashboard_internal.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#include "app_manager.h"
#include "esp_log.h"
#include "time_service.h"
#include "ui_theme.h"

static const char *TAG = "dash_home";

#define CHIP_H 52
#define TOAST_MS 2400u

/* Room tiles (5.2). The fill lives inside the 1 px tile border. */
#define TILE_X0 24
#define TILE_PITCH 248
#define TILE_Y 88
#define TILE_W 232
#define TILE_H 348
#define FILL_W 230
#define FILL_H 346
#define FILL_R 23
#define FILL_ACCENT_W 3
/* Below this fill height the 3 px accent line would swallow the cap, so the
 * cap takes the accent color instead. */
#define FILL_ACCENT_MIN_H 8
/* While a local FX runs, colour-only tile repaints are spaced this far. */
#define FX_RENDER_MIN_MS 120u
/* Longest bulb effect name shown in the FX pill before "...". */
#define FX_NAME_MAX_CHARS 16

typedef enum {
    FXV_NONE = 0,
    FXV_CYCLE,
    FXV_MIC,
    FXV_HA_SCENE,
    FXV_HA_ANIMATE,
    FXV_BULB,
} fx_view_t;

/* Everything a tile shows; a repaint happens only when this changes. */
typedef struct {
    bool online;
    bool on;
    bool pending;
    bool dragging;
    uint8_t pct;
    uint8_t fx;
    uint32_t rgb;
    char effect[HA_EFFECT_NAME_MAX];
} light_view_t;

typedef struct {
    lv_obj_t *cap_bottom;
    lv_obj_t *body;
    lv_obj_t *cap_top;
    int h; /* -1 until the first fill_set() */
    uint32_t rgb;
    uint32_t accent;
} fill_t;

typedef struct {
    lv_obj_t *tile;
    fill_t fill;
    lv_obj_t *slider;
    lv_obj_t *header;
    lv_obj_t *orb;
    lv_obj_t *name;
    lv_obj_t *sub;
    lv_obj_t *fx_pill;
    lv_obj_t *fx_dot;
    lv_obj_t *fx_label;
    lv_obj_t *power;
    lv_obj_t *power_label;
    lv_obj_t *percent;
    light_view_t view;
    bool view_valid;
    uint32_t last_render_ms;
} tile_ui_t;

/* All home handles in one place, cleared with one memset (section 8.2). */
typedef struct {
    lv_obj_t *root;

    /* Top bar. */
    lv_obj_t *time;
    lv_obj_t *date;
    lv_obj_t *weather_icon;
    lv_obj_t *weather_temp;
    lv_obj_t *weather_cond;
    char weather_icon_cond[32];
    bool weather_icon_valid;
    lv_obj_t *timer_chip;
    lv_obj_t *timer_crown;
    lv_obj_t *timer_ring;
    lv_obj_t *timer_hand;
    lv_obj_t *timer_label;
    int timer_state; /* -1 unknown, 0 idle, 1 running, 2 ringing */
    lv_obj_t *status_dot;
    lv_obj_t *status_label;
    lv_obj_t *wifi_bars;
    bool net_valid;
    bool net_connected;
    int net_rssi;
    lv_obj_t *all_off;
    int ha_state; /* -1 unknown, else ha_state_t */

    tile_ui_t tile[HA_LIGHT_COUNT];

    lv_obj_t *scenes;
    lv_obj_t *scene_btn[DASH_SCENE_COUNT];
    int ring_scene;

    lv_obj_t *offline_card;

    lv_obj_t *sheet;

    lv_obj_t *toast;
    uint32_t toast_deadline;
    bool toast_visible;
} home_ui_t;

static home_ui_t s_home;

/* ------------------------------------------------------------------------- */
/* Small helpers: every setter compares first, so a no-op never invalidates. */
/* ------------------------------------------------------------------------- */

static uint32_t hex_of(lv_color_t c)
{
    return ((uint32_t)c.red << 16) | ((uint32_t)c.green << 8) | c.blue;
}

static uint32_t rgb_hex(const uint8_t rgb[3])
{
    return ((uint32_t)rgb[0] << 16) | ((uint32_t)rgb[1] << 8) | rgb[2];
}

/* Channel-wise a * pct_a % + b * (100 - pct_a) %. */
static uint32_t mix_hex(uint32_t a, uint32_t b, int pct_a)
{
    uint32_t out = 0;
    for (int shift = 16; shift >= 0; shift -= 8) {
        const int ca = (int)((a >> shift) & 0xffu);
        const int cb = (int)((b >> shift) & 0xffu);
        const int c = (ca * pct_a + cb * (100 - pct_a) + 50) / 100;
        out |= (uint32_t)c << shift;
    }
    return out;
}

static void show(lv_obj_t *obj, bool visible)
{
    if (obj == NULL || lv_obj_has_flag(obj, LV_OBJ_FLAG_HIDDEN) == !visible) {
        return;
    }
    if (visible) {
        lv_obj_remove_flag(obj, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(obj, LV_OBJ_FLAG_HIDDEN);
    }
}

static void set_clickable(lv_obj_t *obj, bool clickable)
{
    if (lv_obj_has_flag(obj, LV_OBJ_FLAG_CLICKABLE) == clickable) {
        return;
    }
    if (clickable) {
        lv_obj_add_flag(obj, LV_OBJ_FLAG_CLICKABLE);
    } else {
        lv_obj_remove_flag(obj, LV_OBJ_FLAG_CLICKABLE);
    }
}

static void set_bg(lv_obj_t *obj, uint32_t hex)
{
    if (hex_of(lv_obj_get_style_bg_color(obj, LV_PART_MAIN)) != hex) {
        lv_obj_set_style_bg_color(obj, lv_color_hex(hex), 0);
    }
}

static void set_border_color(lv_obj_t *obj, uint32_t hex)
{
    if (hex_of(lv_obj_get_style_border_color(obj, LV_PART_MAIN)) != hex) {
        lv_obj_set_style_border_color(obj, lv_color_hex(hex), 0);
    }
}

static void set_border_width(lv_obj_t *obj, int width)
{
    if (lv_obj_get_style_border_width(obj, LV_PART_MAIN) != width) {
        lv_obj_set_style_border_width(obj, width, 0);
    }
}

static void set_text_color(lv_obj_t *obj, uint32_t hex)
{
    if (hex_of(lv_obj_get_style_text_color(obj, LV_PART_MAIN)) != hex) {
        lv_obj_set_style_text_color(obj, lv_color_hex(hex), 0);
    }
}

static void set_opa(lv_obj_t *obj, lv_opa_t opa)
{
    if (lv_obj_get_style_opa(obj, LV_PART_MAIN) != opa) {
        lv_obj_set_style_opa(obj, opa, 0);
    }
}

/* A bare, non-clickable, non-scrollable object with no theme styles. */
static lv_obj_t *plain(lv_obj_t *parent, int x, int y, int w, int h)
{
    lv_obj_t *obj = lv_obj_create(parent);
    lv_obj_remove_style_all(obj);
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_pos(obj, x, y);
    lv_obj_set_size(obj, w, h);
    return obj;
}

static lv_obj_t *dot(lv_obj_t *parent, int x, int y, int size, uint32_t hex)
{
    lv_obj_t *obj = plain(parent, x, y, size, size);
    lv_obj_set_style_radius(obj, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(obj, lv_color_hex(hex), 0);
    return obj;
}

/* Pill chip (h 52, content width) laying out its children in a row. */
static lv_obj_t *chip_create(lv_obj_t *parent, lv_event_cb_t cb,
                             void *user_data)
{
    lv_obj_t *chip = lv_obj_create(parent);
    lv_obj_remove_style_all(chip);
    lv_obj_remove_flag(chip, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(chip, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_style(chip, &ui3_st_chip, 0);
    lv_obj_add_style(chip, &ui3_st_pressed, LV_STATE_PRESSED);
    lv_obj_set_size(chip, LV_SIZE_CONTENT, CHIP_H);
    lv_obj_set_flex_flow(chip, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(chip, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(chip, 8, 0);
    if (cb != NULL) {
        lv_obj_add_event_cb(chip, cb, LV_EVENT_CLICKED, user_data);
    }
    return chip;
}

/* ------------------------------------------------------------------------- */
/* Toast (5.6) and Apps sheet (5.5)                                          */
/* ------------------------------------------------------------------------- */

void toast_show(const char *msg)
{
    if (s_home.toast == NULL || msg == NULL) {
        return;
    }
    label_set_if_changed(s_home.toast, msg);
    show(s_home.toast, true);
    lv_obj_move_foreground(s_home.toast);
    s_home.toast_deadline = lv_tick_get() + TOAST_MS;
    s_home.toast_visible = true;
}

static void sheet_show(bool visible)
{
    if (s_home.sheet == NULL) {
        return;
    }
    show(s_home.sheet, visible);
    if (visible) {
        lv_obj_move_foreground(s_home.sheet);
    }
}

static void sheet_close_cb(lv_event_t *e)
{
    (void)e;
    sheet_show(false);
}

static void apps_open_cb(lv_event_t *e)
{
    (void)e;
    sheet_show(true);
}

static void app_tile_cb(lv_event_t *e)
{
    const char *id = (const char *)lv_event_get_user_data(e);
    sheet_show(false);
    /* Deferred by the app manager: the dashboard tree is deleted later, never
     * inside this callback. */
    const esp_err_t err = app_manager_request(id);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "app request %s failed: %s", id, esp_err_to_name(err));
    }
}

typedef struct {
    const char *id;
    const char *name;
    const char *symbol;
    uint32_t color;
    const char *desc;
} sheet_app_t;

static const sheet_app_t k_sheet_apps[] = {
    {"organism", "Organism", LV_SYMBOL_IMAGE, UI_COLOR_PURPLE,
     "Visuals and screensaver"},
    {"tuner", "Tuner lab", LV_SYMBOL_AUDIO, UI_COLOR_AMBER,
     "Tuner, tone, metronome"},
    {"settings", "Settings", LV_SYMBOL_SETTINGS, UI_COLOR_GREEN,
     "Display, Wi-Fi, HA"},
    {"diagnostics", "Diagnostics", LV_SYMBOL_EYE_OPEN, UI_COLOR_CYAN,
     "Network, audio, touch"},
};

static void sheet_build(lv_obj_t *dash_root)
{
    /* The scrim absorbs every touch; tapping it outside the panel closes. */
    lv_obj_t *scrim = plain(dash_root, 0, 0, lv_pct(100), lv_pct(100));
    lv_obj_add_flag(scrim, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_bg_color(scrim, lv_color_hex(0x050608), 0);
    lv_obj_set_style_bg_opa(scrim, LV_OPA_80, 0);
    lv_obj_add_event_cb(scrim, sheet_close_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_add_flag(scrim, LV_OBJ_FLAG_HIDDEN);
    s_home.sheet = scrim;

    lv_obj_t *panel = ui3_panel(scrim, 0, 0, 784, 320, 28);
    lv_obj_add_flag(panel, LV_OBJ_FLAG_CLICKABLE); /* taps stay inside */
    lv_obj_center(panel);

    ui3_label(panel, "Apps", &lv_font_montserrat_28, UI3_TEXT, 24, 24);

    lv_obj_t *close = chip_create(panel, sheet_close_cb, NULL);
    lv_obj_set_size(close, 52, 52);
    lv_obj_set_pos(close, 708, 18);
    lv_obj_t *close_label = lv_label_create(close);
    lv_label_set_text(close_label, LV_SYMBOL_CLOSE);
    lv_obj_set_style_text_font(close_label, &lv_font_montserrat_20, 0);

    const int count = (int)(sizeof(k_sheet_apps) / sizeof(k_sheet_apps[0]));
    for (int k = 0; k < count; k++) {
        const sheet_app_t *app = &k_sheet_apps[k];
        lv_obj_t *btn = ui3_button(panel, 24 + k * 187, 92, 175, 184, 20, NULL,
                                   NULL, NULL);
        lv_obj_add_event_cb(btn, app_tile_cb, LV_EVENT_CLICKED,
                            (void *)app->id);

        lv_obj_t *icon = plain(btn, 18, 18, 52, 52);
        lv_obj_set_style_radius(icon, 16, 0);
        lv_obj_set_style_bg_opa(icon, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(icon, lv_color_hex(UI3_SURFACE_3), 0);
        lv_obj_t *glyph = ui3_label(icon, app->symbol, &lv_font_montserrat_20,
                                    app->color, 0, 0);
        lv_obj_center(glyph);

        ui3_label(btn, app->name, &lv_font_montserrat_20, UI3_TEXT, 18, 112);
        lv_obj_t *desc = ui3_label(btn, app->desc, &lv_font_montserrat_14,
                                   UI3_MUTED, 18, 140);
        lv_obj_set_width(desc, 140);
        lv_label_set_long_mode(desc, LV_LABEL_LONG_WRAP);
    }

    ui3_label(panel, "The dashboard is home. Every app returns here.",
              &lv_font_montserrat_14, UI3_MUTED, 24, 288);
}

static void toast_build(lv_obj_t *dash_root)
{
    lv_obj_t *toast = lv_label_create(dash_root);
    lv_obj_remove_style_all(toast);
    lv_label_set_text(toast, "");
    lv_obj_set_style_bg_color(toast, lv_color_hex(UI3_TEXT), 0);
    lv_obj_set_style_bg_opa(toast, LV_OPA_COVER, 0);
    lv_obj_set_style_text_color(toast, lv_color_hex(UI3_BG), 0);
    lv_obj_set_style_text_font(toast, &lv_font_montserrat_14, 0);
    lv_obj_set_style_radius(toast, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_pad_ver(toast, 14, 0);
    lv_obj_set_style_pad_hor(toast, 22, 0);
    lv_obj_align(toast, LV_ALIGN_BOTTOM_MID, 0, -28);
    lv_obj_add_flag(toast, LV_OBJ_FLAG_HIDDEN);
    s_home.toast = toast;
}

/* ------------------------------------------------------------------------- */
/* Top bar (5.1)                                                             */
/* ------------------------------------------------------------------------- */

static void weather_chip_cb(lv_event_t *e)
{
    (void)e;
    detail_request_open(CARD_WEATHER);
}

static void timer_chip_cb(lv_event_t *e)
{
    (void)e;
    kitchen_timer_view_t view;
    kitchen_timer_snapshot(&view);
    if (view.ringing) {
        /* Same call as the detail's STOP ALARM; stay on home. */
        kitchen_timer_stop_alarm();
        return;
    }
    detail_request_open(CARD_CLOCK);
}

static void status_chip_cb(lv_event_t *e)
{
    (void)e;
    detail_request_open(CARD_STATUS);
}

static void all_off_cb(lv_event_t *e)
{
    (void)e;
    dash_all_off();
}

static void topbar_build(lv_obj_t *root)
{
    /* Time + date in a bottom-aligned row: the date's 8 px bottom padding
     * reproduces "out right bottom, y -8" and follows the time's width. */
    lv_obj_t *clock = plain(root, 24, 12, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(clock, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(clock, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_END,
                          LV_FLEX_ALIGN_END);
    lv_obj_set_style_pad_column(clock, 14, 0);
    s_home.time =
        ui3_label(clock, "--:--", &lv_font_montserrat_48, UI3_TEXT, 0, 0);
    s_home.date = ui3_label(clock, "Not synced", &lv_font_montserrat_20,
                            UI3_MUTED, 0, 0);
    lv_obj_set_style_pad_bottom(s_home.date, 8, 0);

    /* Right cluster, right-aligned. Starts at x 300 (spec: 400) so the worst
     * case (running timer, long condition, "Offline") is never clipped. */
    lv_obj_t *cluster = plain(root, 300, 18, 700, CHIP_H);
    lv_obj_set_flex_flow(cluster, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(cluster, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(cluster, 10, 0);

    /* 1. Weather. The chip icon is static; it changes with the condition. */
    lv_obj_t *weather = chip_create(cluster, weather_chip_cb, NULL);
    s_home.weather_icon = ui_theme_weather_icon_create(weather, 0, 0, 28);
    s_home.weather_temp =
        ui3_label(weather, "--", &lv_font_montserrat_20, UI3_TEXT, 0, 0);
    s_home.weather_cond =
        ui3_label(weather, "", &lv_font_montserrat_14, UI3_MUTED, 0, 0);

    /* 2. Kitchen timer: stopwatch glyph (crown, ring, hand) + countdown. */
    lv_obj_t *timer = chip_create(cluster, timer_chip_cb, NULL);
    lv_obj_set_style_min_width(timer, CHIP_H, 0);
    lv_obj_t *glyph = plain(timer, 0, 0, 18, 22);
    s_home.timer_crown = plain(glyph, 6, 0, 6, 2);
    lv_obj_set_style_bg_opa(s_home.timer_crown, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(s_home.timer_crown, lv_color_hex(UI3_TEXT), 0);
    s_home.timer_ring = plain(glyph, 0, 3, 18, 18);
    lv_obj_set_style_radius(s_home.timer_ring, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_border_width(s_home.timer_ring, 2, 0);
    lv_obj_set_style_border_opa(s_home.timer_ring, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(s_home.timer_ring, lv_color_hex(UI3_TEXT),
                                  0);
    s_home.timer_hand = plain(glyph, 8, 7, 2, 6);
    lv_obj_set_style_bg_opa(s_home.timer_hand, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(s_home.timer_hand, lv_color_hex(UI3_TEXT), 0);
    s_home.timer_label = lv_label_create(timer);
    lv_label_set_text(s_home.timer_label, "");
    lv_obj_set_style_text_font(s_home.timer_label, &lv_font_montserrat_20, 0);
    lv_obj_add_flag(s_home.timer_label, LV_OBJ_FLAG_HIDDEN);
    s_home.timer_chip = timer;

    /* 3. HA / Wi-Fi status. */
    lv_obj_t *status = chip_create(cluster, status_chip_cb, NULL);
    s_home.status_dot = dot(status, 0, 0, 10, UI3_ERR);
    s_home.status_label =
        ui3_label(status, "Offline", &lv_font_montserrat_14, UI3_TEXT, 0, 0);
    s_home.wifi_bars = ui_theme_wifi_bars_create(status, 0, 0);

    /* 4. All off. */
    s_home.all_off = chip_create(cluster, all_off_cb, NULL);
    lv_obj_t *all_off_label = lv_label_create(s_home.all_off);
    lv_label_set_text(all_off_label, LV_SYMBOL_POWER " All off");
    lv_obj_set_style_text_font(all_off_label, &lv_font_montserrat_14, 0);

    /* 5. Apps: a centered 2x2 grid of rounded squares. */
    lv_obj_t *apps = chip_create(cluster, apps_open_cb, NULL);
    lv_obj_set_size(apps, CHIP_H, CHIP_H);
    lv_obj_t *grid = plain(apps, 0, 0, 18, 18);
    for (int k = 0; k < 4; k++) {
        lv_obj_t *sq = plain(grid, (k % 2) * 11, (k / 2) * 11, 7, 7);
        lv_obj_set_style_radius(sq, 2, 0);
        lv_obj_set_style_border_width(sq, 2, 0);
        lv_obj_set_style_border_opa(sq, LV_OPA_COVER, 0);
        lv_obj_set_style_border_color(sq, lv_color_hex(UI3_TEXT), 0);
    }
}

void home_update_header(void)
{
    if (s_home.time == NULL) {
        return;
    }

    struct tm now;
    char time_text[16];
    char date_text[40];
    if (time_service_get_local(&now)) {
        char weekday[16];
        char month[16];
        strftime(time_text, sizeof(time_text), "%H:%M", &now);
        strftime(weekday, sizeof(weekday), "%a", &now);
        strftime(month, sizeof(month), "%b", &now);
        snprintf(date_text, sizeof(date_text), "%s %d %s", weekday,
                 now.tm_mday, month);
    } else {
        snprintf(time_text, sizeof(time_text), "--:--");
        snprintf(date_text, sizeof(date_text), "Not synced");
    }
    label_set_if_changed(s_home.time, time_text);
    label_set_if_changed(s_home.date, date_text);
}

static const char *weather_short_name(const char *condition)
{
    static const struct {
        const char *ha;
        const char *text;
    } k_names[] = {
        {"sunny", "Sunny"},
        {"clear-night", "Clear"},
        {"partlycloudy", "Partly cloudy"},
        {"cloudy", "Cloudy"},
        {"rainy", "Rain"},
        {"pouring", "Pouring"},
        {"snowy", "Snow"},
        {"snowy-rainy", "Sleet"},
        {"hail", "Hail"},
        {"lightning", "Storm"},
        {"lightning-rainy", "Storm"},
        {"windy", "Windy"},
        {"windy-variant", "Windy"},
        {"fog", "Fog"},
        {"exceptional", "Alert"},
    };
    for (size_t i = 0; i < sizeof(k_names) / sizeof(k_names[0]); i++) {
        if (strcmp(condition, k_names[i].ha) == 0) {
            return k_names[i].text;
        }
    }
    return NULL;
}

void home_update_weather(bool configured, bool available,
                         const ha_weather_t *weather)
{
    if (s_home.weather_temp == NULL) {
        return;
    }

    char temp[16];
    char cond[20];
    const char *icon_cond = "cloudy";

    if (available && weather != NULL) {
        snprintf(temp, sizeof(temp), "%d°",
                 (int)(weather->temperature_c +
                       (weather->temperature_c < 0.0f ? -0.5f : 0.5f)));
        const char *raw = weather->condition[0] ? weather->condition : "";
        const char *name = weather_short_name(raw);
        if (name != NULL) {
            snprintf(cond, sizeof(cond), "%s", name);
        } else {
            /* Unknown HA condition: show it raw, capped to the chip. */
            snprintf(cond, sizeof(cond), "%.12s", raw);
        }
        if (raw[0] != '\0') {
            icon_cond = raw;
        }
    } else {
        snprintf(temp, sizeof(temp), "--");
        snprintf(cond, sizeof(cond), "%s", configured ? "Waiting" : "Not set");
    }

    label_set_if_changed(s_home.weather_temp, temp);
    label_set_if_changed(s_home.weather_cond, cond);

    if (!s_home.weather_icon_valid ||
        strcmp(s_home.weather_icon_cond, icon_cond) != 0) {
        snprintf(s_home.weather_icon_cond, sizeof(s_home.weather_icon_cond),
                 "%s", icon_cond);
        s_home.weather_icon_valid = true;
        ui_theme_weather_icon_set(s_home.weather_icon, icon_cond, 0);
    }
}

void home_update_timer(const kitchen_timer_view_t *view)
{
    if (s_home.timer_chip == NULL || view == NULL) {
        return;
    }

    const int state = view->ringing ? 2 : (view->running ? 1 : 0);
    if (state != s_home.timer_state) {
        s_home.timer_state = state;
        uint32_t bg = UI3_SURFACE;
        uint32_t border = UI3_BORDER;
        uint32_t fg = UI3_TEXT;
        if (state == 1) {
            bg = UI3_WARN_BG;
            border = UI3_WARN;
            fg = UI3_WARN;
        } else if (state == 2) {
            bg = UI3_WARN;
            border = UI3_WARN;
            fg = UI3_BG;
        }
        set_bg(s_home.timer_chip, bg);
        set_border_color(s_home.timer_chip, border);
        set_text_color(s_home.timer_chip, fg);
        set_bg(s_home.timer_crown, fg);
        set_border_color(s_home.timer_ring, fg);
        set_bg(s_home.timer_hand, fg);
        show(s_home.timer_label, state != 0);
    }

    if (state == 1) {
        char text[16];
        format_countdown(view->remaining_sec, text, sizeof(text));
        label_set_if_changed(s_home.timer_label, text);
    } else if (state == 2) {
        label_set_if_changed(s_home.timer_label, "ALARM");
    }
}

void home_update_network(bool connected, int rssi)
{
    if (s_home.wifi_bars == NULL) {
        return;
    }
    if (s_home.net_valid && s_home.net_connected == connected &&
        s_home.net_rssi == rssi) {
        return;
    }
    s_home.net_valid = true;
    s_home.net_connected = connected;
    s_home.net_rssi = rssi;
    ui_theme_wifi_bars_set(s_home.wifi_bars, connected, rssi);
}

/* ------------------------------------------------------------------------- */
/* Room tiles (5.2)                                                          */
/* ------------------------------------------------------------------------- */

/*
 * Three opaque parts that never need clipping. H = 346, R = 23, h = fill
 * height (0..H):
 *   cap_bottom  pill of height min(h, 2R); below 2R it is inset by
 *               R - hc / 2 per side so its smaller corners stay inside the
 *               tile's rounded bottom corners
 *   body        square, from the fill top (top + R while cap_top shows) down
 *               to H - R; shown when h > 2R
 *   cap_top     pill of height 2R at the fill top; shown when h > H - R
 * The 3 px accent line (border side top) sits on the topmost part.
 */
static void fill_set(fill_t *f, int h, uint32_t rgb, uint32_t accent)
{
    if (h < 0) {
        h = 0;
    } else if (h > FILL_H) {
        h = FILL_H;
    }
    if (h == f->h && rgb == f->rgb && accent == f->accent) {
        return;
    }
    f->h = h;
    f->rgb = rgb;
    f->accent = accent;

    const int top = FILL_H - h;
    const bool body_on = h > 2 * FILL_R;
    const bool cap_top_on = h > FILL_H - FILL_R;
    const bool tiny = h < FILL_ACCENT_MIN_H;

    show(f->cap_bottom, h > 0);
    if (h > 0) {
        const int hc = h < 2 * FILL_R ? h : 2 * FILL_R;
        const int inset = FILL_R - hc / 2;
        lv_obj_set_pos(f->cap_bottom, inset, FILL_H - hc);
        lv_obj_set_size(f->cap_bottom, FILL_W - 2 * inset, hc);
        set_bg(f->cap_bottom, tiny ? accent : rgb);
        set_border_width(f->cap_bottom,
                         (body_on || tiny) ? 0 : FILL_ACCENT_W);
        if (!body_on && !tiny) {
            set_border_color(f->cap_bottom, accent);
        }
    }

    show(f->body, body_on);
    if (body_on) {
        const int y = cap_top_on ? top + FILL_R : top;
        lv_obj_set_pos(f->body, 0, y);
        lv_obj_set_size(f->body, FILL_W, (FILL_H - FILL_R) - y);
        set_bg(f->body, rgb);
        set_border_width(f->body, cap_top_on ? 0 : FILL_ACCENT_W);
        if (!cap_top_on) {
            set_border_color(f->body, accent);
        }
    }

    show(f->cap_top, cap_top_on);
    if (cap_top_on) {
        lv_obj_set_pos(f->cap_top, 0, top);
        lv_obj_set_size(f->cap_top, FILL_W, 2 * FILL_R);
        set_bg(f->cap_top, rgb);
        set_border_width(f->cap_top, FILL_ACCENT_W);
        set_border_color(f->cap_top, accent);
    }
}

static lv_obj_t *fill_part(lv_obj_t *tile, int radius)
{
    lv_obj_t *obj = plain(tile, 0, FILL_H, FILL_W, 1);
    lv_obj_set_style_radius(obj, radius, 0);
    lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, 0);
    lv_obj_set_style_border_side(obj, LV_BORDER_SIDE_TOP, 0);
    lv_obj_set_style_border_opa(obj, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(obj, 0, 0);
    lv_obj_add_flag(obj, LV_OBJ_FLAG_HIDDEN);
    return obj;
}

static bool effect_is_real(const char *effect)
{
    if (effect == NULL || effect[0] == '\0') {
        return false;
    }
    static const char *const k_none[] = {"none", "off", "null", "solid",
                                         "unknown"};
    for (size_t i = 0; i < sizeof(k_none) / sizeof(k_none[0]); i++) {
        if (strcasecmp(effect, k_none[i]) == 0) {
            return false;
        }
    }
    return true;
}

static void tile_view_build(const light_ui_t *light, bool online,
                            light_view_t *v)
{
    memset(v, 0, sizeof(*v));
    v->online = online;
    v->on = light->on;
    v->pending = light->pending;
    v->dragging = light->dragging;
    if (light->on) {
        int pct = (light->brightness * 100 + 127) / 255;
        if (pct < 1) {
            pct = 1;
        } else if (pct > 100) {
            pct = 100;
        }
        v->pct = (uint8_t)pct;
    }

    uint8_t rgb[3];
    light_active_rgb(light, rgb);
    v->rgb = rgb_hex(rgb);

    if (light->local_fx == LOCAL_FX_RAINBOW) {
        v->fx = FXV_CYCLE;
    } else if (light->local_fx == LOCAL_FX_MIC_RHYTHM) {
        v->fx = FXV_MIC;
    } else if (light->script_running) {
        v->fx = light->script_mode == HA_SCRIPT_ANIMATE ? FXV_HA_ANIMATE
                                                        : FXV_HA_SCENE;
    } else if (light->on && effect_is_real(light->effect)) {
        v->fx = FXV_BULB;
        strlcpy(v->effect, light->effect, sizeof(v->effect));
    }
}

static void tile_fx_text(const light_view_t *v, char *out, size_t size)
{
    switch (v->fx) {
    case FXV_CYCLE:
        snprintf(out, size, "Color cycle");
        break;
    case FXV_MIC:
        snprintf(out, size, "Mic rhythm");
        break;
    case FXV_HA_SCENE:
        snprintf(out, size, "HA scene");
        break;
    case FXV_HA_ANIMATE:
        snprintf(out, size, "HA animate");
        break;
    case FXV_BULB:
        if (strlen(v->effect) > FX_NAME_MAX_CHARS) {
            snprintf(out, size, "%.*s...", FX_NAME_MAX_CHARS - 1, v->effect);
        } else {
            snprintf(out, size, "%s", v->effect);
        }
        break;
    default:
        out[0] = '\0';
        break;
    }
}

/* Offline: the spec's "tile opa 50 %" is applied per child (header, power,
 * percent) and pre-mixed into the tile and fill colors, because opa on the
 * tile would blend its overlapping children separately and show seams. */
static void tile_style_online(tile_ui_t *t, bool online)
{
    set_bg(t->tile, online ? UI3_SURFACE : mix_hex(UI3_SURFACE, UI3_BG, 50));
    set_border_color(t->tile,
                     online ? UI3_BORDER : mix_hex(UI3_BORDER, UI3_BG, 50));
    const lv_opa_t opa = online ? LV_OPA_COVER : LV_OPA_50;
    set_opa(t->header, opa);
    set_opa(t->power, opa);
    set_opa(t->percent, opa);
    set_clickable(t->slider, online);
    set_clickable(t->power, online);
}

static void scenes_ring_sync(void);

void home_tile_render(int index)
{
    if (index < 0 || index >= HA_LIGHT_COUNT ||
        s_home.tile[index].tile == NULL) {
        return;
    }
    scenes_ring_sync();

    tile_ui_t *t = &s_home.tile[index];
    const light_ui_t *light = dash_light(index);
    if (light == NULL) {
        return;
    }

    light_view_t v;
    tile_view_build(light, ha_client_state() != HA_OFFLINE, &v);
    if (t->view_valid && memcmp(&v, &t->view, sizeof(v)) == 0) {
        return;
    }

    const uint32_t now = lv_tick_get();
    if (t->view_valid && light->local_fx != LOCAL_FX_NONE &&
        (uint32_t)(now - t->last_render_ms) < FX_RENDER_MIN_MS) {
        light_view_t same = v;
        same.rgb = t->view.rgb;
        if (memcmp(&same, &t->view, sizeof(same)) == 0) {
            return; /* colour-only change during FX: wait for the next send */
        }
    }

    const bool first = !t->view_valid;
    const light_view_t old = t->view;
    t->view = v;
    t->view_valid = true;
    t->last_render_ms = now;

    if (first || old.online != v.online) {
        tile_style_online(t, v.online);
    }

    /* Fill: 30 % light color over the surface; offline 10 %, then pre-mixed
     * 50 % against the screen background like the rest of the tile. */
    const int h = v.on ? v.pct * FILL_H / 100 : 0;
    uint32_t fill_rgb = mix_hex(v.rgb, UI3_SURFACE, 30);
    uint32_t accent = v.rgb;
    if (!v.online) {
        fill_rgb = mix_hex(mix_hex(v.rgb, UI3_SURFACE, 10), UI3_BG, 50);
        accent = mix_hex(v.rgb, UI3_BG, 50);
    }
    fill_set(&t->fill, h, fill_rgb, accent);

    if (first || old.on != v.on || old.rgb != v.rgb) {
        const uint8_t rgb[3] = {(uint8_t)(v.rgb >> 16), (uint8_t)(v.rgb >> 8),
                                (uint8_t)v.rgb};
        ui_theme_fixture_icon_set(t->orb, v.on, rgb);
        if (v.on) {
            set_bg(t->power, v.rgb);
            set_border_color(t->power, v.rgb);
            set_text_color(t->power_label, UI3_BG);
        } else {
            set_bg(t->power, UI3_SURFACE_2);
            set_border_color(t->power, UI3_BORDER);
            set_text_color(t->power_label, UI3_TEXT);
        }
        set_bg(t->fx_dot, v.rgb);
    }
    if (first || old.on != v.on) {
        set_text_color(t->name, v.on ? UI3_TEXT : UI3_DIM);
        set_text_color(t->percent, v.on ? UI3_TEXT : UI3_DIM);
    }

    char text[32];
    if (v.on) {
        snprintf(text, sizeof(text), "%d%%", v.pct);
    } else {
        snprintf(text, sizeof(text), "Off");
    }
    label_set_if_changed(t->percent, text);

    /* Sub label priority: Unavailable > Sending... > members; an effect pill
     * replaces it while online and settled. */
    const bool show_fx = v.fx != FXV_NONE && v.online && !v.pending;
    show(t->fx_pill, show_fx);
    show(t->sub, !show_fx);
    if (show_fx) {
        tile_fx_text(&v, text, sizeof(text));
        label_set_if_changed(t->fx_label, text);
    } else {
        label_set_if_changed(t->sub, !v.online   ? "Unavailable"
                                     : v.pending ? "Sending..."
                                                 : dash_room_members(index));
    }

    /* Keep the invisible slider at the shown level so a drag starts there. */
    if (!v.dragging) {
        const int32_t level = v.on ? v.pct : 0;
        if (lv_slider_get_value(t->slider) != level) {
            lv_slider_set_value(t->slider, level, LV_ANIM_OFF);
        }
    }
}

static void tile_slider_cb(lv_event_t *e)
{
    const int index = (int)(intptr_t)lv_event_get_user_data(e);
    light_ui_t *light = dash_light(index);
    if (light == NULL || s_home.tile[index].slider == NULL) {
        return;
    }

    const lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_PRESSED) {
        light->dragging = true;
        return;
    }

    const int pct = (int)lv_slider_get_value(s_home.tile[index].slider);
    if (code == LV_EVENT_VALUE_CHANGED) {
        /* Only this tile repaints while the finger moves (U8). */
        light_set_brightness_pct(light, pct, false);
        home_tile_render(index);
    } else if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
        light->dragging = false;
        light_set_brightness_pct(light, pct, true);
        light_refresh(light);
    }
}

static void tile_header_cb(lv_event_t *e)
{
    const int index = (int)(intptr_t)lv_event_get_user_data(e);
    /* M1: the v2.3 light detail; the v3 room screen replaces it in M2. */
    detail_request_open(CARD_LIGHT_0 + index);
}

static void tile_power_cb(lv_event_t *e)
{
    const int index = (int)(intptr_t)lv_event_get_user_data(e);
    light_ui_t *light = dash_light(index);
    if (light == NULL) {
        return;
    }
    light_toggle_power(light);
    light_refresh(light);
}

static void tile_build(lv_obj_t *root, int index)
{
    tile_ui_t *t = &s_home.tile[index];
    void *ud = (void *)(intptr_t)index;

    t->tile = ui3_panel(root, TILE_X0 + index * TILE_PITCH, TILE_Y, TILE_W,
                        TILE_H, 24);

    /* 1. Fill (later parts draw on top of earlier ones). */
    t->fill.cap_bottom = fill_part(t->tile, FILL_R);
    t->fill.body = fill_part(t->tile, 0);
    t->fill.cap_top = fill_part(t->tile, FILL_R);
    t->fill.h = -1;

    /* 2. Invisible vertical slider over the whole tile. */
    t->slider = lv_slider_create(t->tile);
    lv_obj_remove_style_all(t->slider);
    lv_obj_set_pos(t->slider, 0, 0);
    lv_obj_set_size(t->slider, FILL_W, FILL_H);
    lv_slider_set_orientation(t->slider, LV_SLIDER_ORIENTATION_VERTICAL);
    lv_slider_set_range(t->slider, 0, 100);
    lv_slider_set_value(t->slider, 0, LV_ANIM_OFF);
    lv_obj_set_ext_click_area(t->slider, 0);
    lv_obj_remove_flag(t->slider,
                       LV_OBJ_FLAG_SCROLL_CHAIN | LV_OBJ_FLAG_SCROLL_ON_FOCUS);
    lv_obj_add_event_cb(t->slider, tile_slider_cb, LV_EVENT_PRESSED, ud);
    lv_obj_add_event_cb(t->slider, tile_slider_cb, LV_EVENT_VALUE_CHANGED, ud);
    lv_obj_add_event_cb(t->slider, tile_slider_cb, LV_EVENT_RELEASED, ud);
    lv_obj_add_event_cb(t->slider, tile_slider_cb, LV_EVENT_PRESS_LOST, ud);

    /* 3. Header: opens the room. Its children are not clickable. */
    t->header = plain(t->tile, 0, 0, FILL_W, 136);
    lv_obj_add_flag(t->header, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(t->header, tile_header_cb, LV_EVENT_CLICKED, ud);
    t->orb = ui_theme_fixture_icon_create(t->header, index, 16, 16, 44);
    t->name = ui3_label(t->header, dash_room_name(index),
                        &lv_font_montserrat_28, UI3_DIM, 16, 70);
    lv_obj_t *chevron = ui3_label(t->header, LV_SYMBOL_RIGHT,
                                  &lv_font_montserrat_20, UI3_DIM, 0, 0);
    lv_obj_align_to(chevron, t->name, LV_ALIGN_OUT_RIGHT_MID, 8, 0);
    t->sub = ui3_label(t->header, dash_room_members(index),
                       &lv_font_montserrat_14, UI3_MUTED, 16, 106);

    t->fx_pill = plain(t->header, 16, 104, LV_SIZE_CONTENT, 24);
    lv_obj_set_style_radius(t->fx_pill, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(t->fx_pill, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(t->fx_pill, lv_color_hex(UI3_SURFACE_3), 0);
    lv_obj_set_style_pad_hor(t->fx_pill, 10, 0);
    lv_obj_set_flex_flow(t->fx_pill, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(t->fx_pill, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(t->fx_pill, 6, 0);
    t->fx_dot = dot(t->fx_pill, 0, 0, 8, UI3_DIM);
    t->fx_label =
        ui3_label(t->fx_pill, "", &lv_font_montserrat_14, UI3_TEXT, 0, 0);
    lv_obj_add_flag(t->fx_pill, LV_OBJ_FLAG_HIDDEN);

    /* 4. Power. */
    t->power = ui3_button(t->tile, 158, 16, 56, 56, LV_RADIUS_CIRCLE,
                          LV_SYMBOL_POWER, &lv_font_montserrat_20,
                          &t->power_label);
    lv_obj_add_event_cb(t->power, tile_power_cb, LV_EVENT_CLICKED, ud);

    /* 5. Percent. */
    t->percent =
        ui3_label(t->tile, "Off", &lv_font_montserrat_48, UI3_DIM, 0, 0);
    lv_obj_align(t->percent, LV_ALIGN_BOTTOM_LEFT, 18, -12);
}

/* ------------------------------------------------------------------------- */
/* Scenes row (5.3) and offline card (5.4)                                   */
/* ------------------------------------------------------------------------- */

static void scenes_ring_sync(void)
{
    const int active = dash_active_scene();
    if (active == s_home.ring_scene) {
        return;
    }
    if (s_home.ring_scene >= 0 && s_home.ring_scene < DASH_SCENE_COUNT) {
        ui3_set_selected(s_home.scene_btn[s_home.ring_scene], false);
    }
    if (active >= 0 && active < DASH_SCENE_COUNT) {
        ui3_set_selected(s_home.scene_btn[active], true);
    }
    s_home.ring_scene = active;
}

static void scene_cb(lv_event_t *e)
{
    const int k = (int)(intptr_t)lv_event_get_user_data(e);
    dash_scene_apply(k);
    scenes_ring_sync();
}

static uint32_t scene_room_color(const dash_scene_room_t *room)
{
    if (room->kelvin > 0) {
        uint8_t rgb[3];
        ui_theme_kelvin_to_rgb(room->kelvin, rgb);
        return rgb_hex(rgb);
    }
    return hex_of(lv_color_hsv_to_rgb((uint16_t)room->hue, 100, 100));
}

static void scenes_build(lv_obj_t *root)
{
    /* 4 px of slack around the buttons for the selection ring (outline 2,
     * pad 2): caps at (24, 452), buttons at y 480 on screen. */
    s_home.scenes = plain(root, 20, 448, 984, 136);
    ui3_caps(s_home.scenes, "SCENES", 4, 4);

    for (int k = 0; k < DASH_SCENE_COUNT; k++) {
        const dash_scene_t *scene = dash_scene(k);
        lv_obj_t *btn = ui3_panel(s_home.scenes, 4 + k * 197, 32, 185, 80, 20);
        lv_obj_add_flag(btn, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_style(btn, &ui3_st_pressed, LV_STATE_PRESSED);
        lv_obj_add_event_cb(btn, scene_cb, LV_EVENT_CLICKED,
                            (void *)(intptr_t)k);
        s_home.scene_btn[k] = btn;

        for (int j = 0; j < HA_LIGHT_COUNT; j++) {
            const dash_scene_room_t *room = &scene->room[j];
            lv_obj_t *d = plain(btn, 16 + j * 20, 14, 14, 14);
            lv_obj_set_style_radius(d, LV_RADIUS_CIRCLE, 0);
            lv_obj_set_style_border_width(d, 2, 0);
            lv_obj_set_style_border_opa(d, LV_OPA_COVER, 0);
            if (room->on) {
                const uint32_t color = scene_room_color(room);
                lv_obj_set_style_bg_opa(d, LV_OPA_COVER, 0);
                lv_obj_set_style_bg_color(d, lv_color_hex(color), 0);
                lv_obj_set_style_border_color(d, lv_color_hex(color), 0);
            } else {
                lv_obj_set_style_border_color(d, lv_color_hex(UI3_RING), 0);
            }
        }
        ui3_label(btn, scene->name, &lv_font_montserrat_20, UI3_TEXT, 16, 42);
    }
}

static void offline_retry(void)
{
    toast_show("Reconnecting...");
    /* MERGE: ha_client_retry_now(); */
}

static void offline_retry_cb(lv_event_t *e)
{
    (void)e;
    offline_retry();
}

static void offline_diag_cb(lv_event_t *e)
{
    (void)e;
    const esp_err_t err = app_manager_request("diagnostics");
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "diagnostics request failed: %s", esp_err_to_name(err));
    }
}

static void offline_build(lv_obj_t *root)
{
    lv_obj_t *card = ui3_panel(root, 24, 468, 976, 108, 20);
    lv_obj_set_style_bg_color(card, lv_color_hex(UI3_ERR_BG), 0);
    lv_obj_set_style_border_color(card, lv_color_hex(UI3_ERR_BORDER), 0);
    lv_obj_set_style_pad_hor(card, 20, 0);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(card, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(card, 16, 0);
    lv_obj_add_flag(card, LV_OBJ_FLAG_HIDDEN);
    s_home.offline_card = card;

    lv_obj_t *icon = dot(card, 0, 0, 52, 0x2E1A1D);
    lv_obj_t *warn = ui3_label(icon, LV_SYMBOL_WARNING, &lv_font_montserrat_20,
                               UI3_ERR, 0, 0);
    lv_obj_center(warn);

    lv_obj_t *text = plain(card, 0, 0, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_flex_grow(text, 1);
    lv_obj_set_flex_flow(text, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(text, 4, 0);
    ui3_label(text, "Home Assistant is unreachable", &lv_font_montserrat_20,
              UI3_TEXT, 0, 0);
    ui3_label(text,
              "Showing the last known state. Controls unlock when it "
              "reconnects.",
              &lv_font_montserrat_14, UI3_MUTED, 0, 0);

    lv_obj_t *retry = chip_create(card, offline_retry_cb, NULL);
    lv_obj_set_style_bg_color(retry, lv_color_hex(UI3_TEXT), 0);
    lv_obj_set_style_border_color(retry, lv_color_hex(UI3_TEXT), 0);
    lv_obj_set_style_text_color(retry, lv_color_hex(UI3_BG), 0);
    lv_obj_set_style_bg_color(retry, lv_color_hex(UI3_MUTED),
                              LV_STATE_PRESSED);
    lv_obj_t *retry_label = lv_label_create(retry);
    lv_label_set_text(retry_label, "Retry now");
    lv_obj_set_style_text_font(retry_label, &lv_font_montserrat_14, 0);

    lv_obj_t *diag = chip_create(card, offline_diag_cb, NULL);
    lv_obj_t *diag_label = lv_label_create(diag);
    lv_label_set_text(diag_label, "Diagnostics");
    lv_obj_set_style_text_font(diag_label, &lv_font_montserrat_14, 0);
}

void home_update_ha(void)
{
    if (s_home.root == NULL) {
        return;
    }

    const ha_state_t state = ha_client_state();
    if ((int)state != s_home.ha_state) {
        s_home.ha_state = (int)state;

        uint32_t color = UI3_ERR;
        const char *text = "Offline";
        if (state == HA_CONNECTED) {
            color = UI3_OK;
            text = "HA";
        } else if (state == HA_CONNECTING) {
            color = UI3_WARN;
            text = "Sync";
        }
        set_bg(s_home.status_dot, color);
        label_set_if_changed(s_home.status_label, text);

        const bool offline = state == HA_OFFLINE;
        show(s_home.scenes, !offline);
        show(s_home.offline_card, offline);
        set_opa(s_home.all_off, offline ? LV_OPA_50 : LV_OPA_COVER);
        set_clickable(s_home.all_off, !offline);
    }

    scenes_ring_sync();
}

/* ------------------------------------------------------------------------- */
/* Lifecycle                                                                 */
/* ------------------------------------------------------------------------- */

void home_reset(void)
{
    memset(&s_home, 0, sizeof(s_home));
    s_home.ha_state = -1;
    s_home.timer_state = -1;
    s_home.ring_scene = -1;
}

lv_obj_t *home_root(void)
{
    return s_home.root;
}

void home_build(lv_obj_t *dash_root)
{
    home_reset();
    ui_theme_v3_init();

    s_home.root = plain(dash_root, 0, 0, lv_pct(100), lv_pct(100));

    topbar_build(s_home.root);
    for (int i = 0; i < HA_LIGHT_COUNT; i++) {
        tile_build(s_home.root, i);
    }
    scenes_build(s_home.root);
    offline_build(s_home.root);

    /* Above the home root: the sheet, then the toast as the last child. */
    sheet_build(dash_root);
    toast_build(dash_root);
}

void home_tick(void)
{
    if (s_home.toast_visible &&
        (int32_t)(lv_tick_get() - s_home.toast_deadline) >= 0) {
        s_home.toast_visible = false;
        show(s_home.toast, false);
    }
}
