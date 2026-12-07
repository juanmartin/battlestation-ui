/*
 * UI v3 home screen (docs/UI_V3_SPEC.md section 5): top bar, room tiles,
 * scenes row, offline card, Apps sheet and toast.
 *
 * Every object is built once per mount and only shown, hidden or restyled
 * afterwards. Style setters run only when the value changes, nothing here
 * allocates per tick, and there are no shadows, gradients or clip_corner.
 * All functions run on the LVGL task (dashboard timer or event callbacks).
 *
 * Motion (section 14) is lv_anim only, gated by ui3_motion_on() and the
 * home root being visible: the tile level/colour tween (var = tile), the
 * pending orb pulse and the FX live dot (var = their leaf shapes), the
 * weather chip loops (var = the icon's shapes), the scene ring fade (var =
 * the scene button) and the toast slide (var = the toast). Each callback
 * touches only its var and that object's children. At most one loop per
 * tile (the FX pill needs !pending), so home has at most 5 looping widgets.
 */

#include "dashboard_internal.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "app_manager.h"
#include "esp_log.h"
#include "time_service.h"
#include "ui_theme.h"

static const char *TAG = "dash_home";

#define TOAST_MS 2400u
/* 14.3 toast: rises 12 px and fades in, 180 ms; fades out 180 ms. */
#define TOAST_RISE 12
#define TOAST_ANIM_MS 180u
/* 14.3 tile fill and percent 260 ms, colour crossfade 300 ms. */
#define TILE_LEVEL_MS 260u
#define TILE_COLOR_MS 300u
/* 14.3 FX live dot: opa 40 <-> 100 %, 1.2 s each way. */
#define FX_DOT_PULSE_MS 1200u

/* Room tiles (5.2). The fill lives inside the 1 px tile border. */
#define TILE_X0 24
#define TILE_PITCH 248
#define TILE_Y 88
#define TILE_W 232
#define TILE_H 348
#define FILL_W 230
#define FILL_H 346
#define FILL_R 23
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
    lv_obj_t *tile;
    ui3_fill_t fill;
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
    /* Shown fill level (0..1000) and light colour; the tween's state. */
    ui3_tween_t tw;
    bool painted;
    bool painted_on;
    bool painted_online;
    uint32_t painted_rgb;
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
    char weather_icon_cond[32]; /* the chip's condition, for re-arming */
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

static uint32_t rgb_hex(const uint8_t rgb[3])
{
    return ((uint32_t)rgb[0] << 16) | ((uint32_t)rgb[1] << 8) | rgb[2];
}

/* ------------------------------------------------------------------------- */
/* Toast (5.6) and Apps sheet (5.5)                                          */
/* ------------------------------------------------------------------------- */

/* Home loops run only while home is on screen (a detail screen hides the
 * home root) and the motion gate is open (R6). */
static bool home_motion_on(void)
{
    return ui3_motion_on() && s_home.root != NULL &&
           !lv_obj_has_flag(s_home.root, LV_OBJ_FLAG_HIDDEN);
}

/* var is the toast label (a leaf); the pill and its text fade together
 * (bg_opa + text_opa, no opa layer) while it rises. */
static void toast_anim_cb(void *var, int32_t v)
{
    lv_obj_t *toast = (lv_obj_t *)var;
    lv_obj_set_style_bg_opa(toast, (lv_opa_t)v, 0);
    lv_obj_set_style_text_opa(toast, (lv_opa_t)v, 0);
    lv_obj_set_style_translate_y(
        toast, (int32_t)(LV_OPA_COVER - v) * TOAST_RISE / LV_OPA_COVER, 0);
}

static void toast_faded_cb(lv_anim_t *a)
{
    lv_obj_t *toast = (lv_obj_t *)a->var;
    lv_obj_add_flag(toast, LV_OBJ_FLAG_HIDDEN);
    toast_anim_cb(toast, LV_OPA_COVER); /* rest pose for an instant show */
}

static void toast_fade(int32_t from, int32_t to, lv_anim_completed_cb_t done)
{
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, s_home.toast);
    lv_anim_set_exec_cb(&a, toast_anim_cb);
    lv_anim_set_values(&a, from, to);
    lv_anim_set_duration(&a, TOAST_ANIM_MS);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_set_completed_cb(&a, done);
    lv_anim_start(&a);
}

void toast_show(const char *msg)
{
    if (s_home.toast == NULL || msg == NULL) {
        return;
    }
    const bool was_shown = !lv_obj_has_flag(s_home.toast, LV_OBJ_FLAG_HIDDEN);
    label_set_if_changed(s_home.toast, msg);
    /* A fade-out in progress is replaced (its completion never runs). */
    lv_anim_delete(s_home.toast, toast_anim_cb);
    if (ui3_motion_on()) {
        const int32_t from =
            was_shown ? lv_obj_get_style_bg_opa(s_home.toast, LV_PART_MAIN)
                      : LV_OPA_TRANSP;
        toast_anim_cb(s_home.toast, from);
        if (from != LV_OPA_COVER) {
            toast_fade(from, LV_OPA_COVER, NULL);
        }
    } else {
        toast_anim_cb(s_home.toast, LV_OPA_COVER);
    }
    ui3_show(s_home.toast, true);
    lv_obj_move_foreground(s_home.toast);
    s_home.toast_deadline = lv_tick_get() + TOAST_MS;
    s_home.toast_visible = true;
}

static void sheet_show(bool visible)
{
    if (s_home.sheet == NULL) {
        return;
    }
    ui3_show(s_home.sheet, visible);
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
    lv_obj_t *scrim = ui3_plain(dash_root, 0, 0, lv_pct(100), lv_pct(100));
    lv_obj_add_flag(scrim, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_bg_color(scrim, lv_color_hex(UI3_SCRIM), 0);
    lv_obj_set_style_bg_opa(scrim, LV_OPA_80, 0);
    lv_obj_add_event_cb(scrim, sheet_close_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_add_flag(scrim, LV_OBJ_FLAG_HIDDEN);
    s_home.sheet = scrim;

    lv_obj_t *panel = ui3_panel(scrim, 0, 0, 784, 320, 28);
    lv_obj_add_flag(panel, LV_OBJ_FLAG_CLICKABLE); /* taps stay inside */
    lv_obj_center(panel);

    ui3_label(panel, "Apps", &lv_font_montserrat_28, UI3_TEXT, 24, 24);

    lv_obj_t *close = ui3_chip(panel, sheet_close_cb, NULL);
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

        lv_obj_t *icon = ui3_plain(btn, 18, 18, 52, 52);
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
    detail_request_open(SCREEN_WEATHER);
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
    detail_request_open(SCREEN_CLOCK);
}

static void status_chip_cb(lv_event_t *e)
{
    (void)e;
    detail_request_open(SCREEN_STATUS);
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
    lv_obj_t *clock = ui3_plain(root, 24, 12, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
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
    lv_obj_t *cluster = ui3_plain(root, 300, 18, 700, UI3_CHIP_H);
    lv_obj_set_flex_flow(cluster, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(cluster, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(cluster, 10, 0);

    /* 1. Weather. The chip icon loops (14.2) while home is on screen. */
    lv_obj_t *weather = ui3_chip(cluster, weather_chip_cb, NULL);
    s_home.weather_icon =
        ui_theme_weather_icon_create(weather, 0, 0, 28, UI_WX_CHIP);
    s_home.weather_temp =
        ui3_label(weather, "--", &lv_font_montserrat_20, UI3_TEXT, 0, 0);
    s_home.weather_cond =
        ui3_label(weather, "", &lv_font_montserrat_14, UI3_MUTED, 0, 0);

    /* 2. Kitchen timer: stopwatch glyph (crown, ring, hand) + countdown. */
    lv_obj_t *timer = ui3_chip(cluster, timer_chip_cb, NULL);
    lv_obj_set_style_min_width(timer, UI3_CHIP_H, 0);
    lv_obj_t *glyph = ui3_plain(timer, 0, 0, 18, 22);
    s_home.timer_crown = ui3_plain(glyph, 6, 0, 6, 2);
    lv_obj_set_style_bg_opa(s_home.timer_crown, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(s_home.timer_crown, lv_color_hex(UI3_TEXT), 0);
    s_home.timer_ring = ui3_plain(glyph, 0, 3, 18, 18);
    lv_obj_set_style_radius(s_home.timer_ring, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_border_width(s_home.timer_ring, 2, 0);
    lv_obj_set_style_border_opa(s_home.timer_ring, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(s_home.timer_ring, lv_color_hex(UI3_TEXT),
                                  0);
    s_home.timer_hand = ui3_plain(glyph, 8, 7, 2, 6);
    lv_obj_set_style_bg_opa(s_home.timer_hand, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(s_home.timer_hand, lv_color_hex(UI3_TEXT), 0);
    s_home.timer_label = lv_label_create(timer);
    lv_label_set_text(s_home.timer_label, "");
    lv_obj_set_style_text_font(s_home.timer_label, &lv_font_montserrat_20, 0);
    lv_obj_add_flag(s_home.timer_label, LV_OBJ_FLAG_HIDDEN);
    s_home.timer_chip = timer;

    /* 3. HA / Wi-Fi status. */
    lv_obj_t *status = ui3_chip(cluster, status_chip_cb, NULL);
    s_home.status_dot = ui3_dot(status, 0, 0, 10, UI3_ERR);
    s_home.status_label =
        ui3_label(status, "Offline", &lv_font_montserrat_14, UI3_TEXT, 0, 0);
    s_home.wifi_bars = ui_theme_wifi_bars_create(status, 0, 0);

    /* 4. All off. */
    s_home.all_off = ui3_chip(cluster, all_off_cb, NULL);
    lv_obj_t *all_off_label = lv_label_create(s_home.all_off);
    lv_label_set_text(all_off_label, LV_SYMBOL_POWER " All off");
    lv_obj_set_style_text_font(all_off_label, &lv_font_montserrat_14, 0);

    /* 5. Apps: a centered 2x2 grid of rounded squares. */
    lv_obj_t *apps = ui3_chip(cluster, apps_open_cb, NULL);
    lv_obj_set_size(apps, UI3_CHIP_H, UI3_CHIP_H);
    lv_obj_t *grid = ui3_plain(apps, 0, 0, 18, 18);
    for (int k = 0; k < 4; k++) {
        lv_obj_t *sq = ui3_plain(grid, (k % 2) * 11, (k / 2) * 11, 7, 7);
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
    }
    /* set() re-poses and re-arms only when the condition or the gate
     * changed (R4). */
    ui_theme_weather_icon_set(s_home.weather_icon, s_home.weather_icon_cond,
                              home_motion_on());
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
        ui3_set_bg(s_home.timer_chip, bg);
        ui3_set_border_color(s_home.timer_chip, border);
        ui3_set_text_color(s_home.timer_chip, fg);
        ui3_set_bg(s_home.timer_crown, fg);
        ui3_set_border_color(s_home.timer_ring, fg);
        ui3_set_bg(s_home.timer_hand, fg);
        ui3_show(s_home.timer_label, state != 0);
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

static void tile_view_build(const light_ui_t *light, bool online,
                            light_view_t *v)
{
    memset(v, 0, sizeof(*v));
    v->online = online;
    v->on = light->on;
    /* A drag send is pending too (F4); "Sending..." shows after release. */
    v->pending = light->pending && !light->dragging;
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
    } else if (light_bulb_effect_active(light)) {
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
    ui3_set_bg(t->tile, online ? UI3_SURFACE : ui3_mix(UI3_SURFACE, UI3_BG, 50));
    ui3_set_border_color(t->tile,
                     online ? UI3_BORDER : ui3_mix(UI3_BORDER, UI3_BG, 50));
    const lv_opa_t opa = online ? LV_OPA_COVER : LV_OPA_50;
    ui3_set_opa(t->header, opa);
    ui3_set_opa(t->percent, opa);
    ui3_set_clickable(t->slider, online);
}

/* Offline, power still turns the room off while a firmware FX runs:
 * stopping it needs no HA. */
static void tile_style_power(tile_ui_t *t, bool online, uint8_t fx)
{
    const bool power_ok = online || fx == FXV_CYCLE || fx == FXV_MIC;
    ui3_set_opa(t->power, power_ok ? LV_OPA_COVER : LV_OPA_50);
    ui3_set_clickable(t->power, power_ok);
}

static void scenes_ring_sync(void);

static bool tile_shows_fx(const light_view_t *v)
{
    return v->fx != FXV_NONE && v->online && !v->pending;
}

/* Pending orb pulse and FX live dot (14.3). show_fx needs !pending, so a
 * tile never runs both: home stays at 4 tile loops + the weather chip. */
static void tile_loops(tile_ui_t *t)
{
    if (!t->view_valid) {
        return;
    }
    const bool motion = home_motion_on();
    ui_theme_fixture_icon_pulse(t->orb, motion && t->view.pending);
    if (motion && tile_shows_fx(&t->view)) {
        ui3_pulse_start(t->fx_dot, LV_OPA_40, LV_OPA_COVER, FX_DOT_PULSE_MS, 0);
    } else {
        ui3_pulse_stop(t->fx_dot, LV_OPA_COVER);
    }
}

/* Paints the tween's shown level and colour: fill, orb, power colour, FX
 * dot and percent. The on/off and online styling comes from t->view. */
static void tile_paint(tile_ui_t *t)
{
    const light_view_t *v = &t->view;
    const uint32_t rgb = t->tw.rgb;

    /* Fill: 30 % light color over the surface; offline 10 %, then pre-mixed
     * 50 % against the screen background like the rest of the tile. */
    uint32_t fill_rgb = ui3_mix(rgb, UI3_SURFACE, 30);
    uint32_t accent = rgb;
    if (!v->online) {
        fill_rgb = ui3_mix(ui3_mix(rgb, UI3_SURFACE, 10), UI3_BG, 50);
        accent = ui3_mix(rgb, UI3_BG, 50);
    }
    ui3_fill_set(&t->fill, t->tw.lvl * FILL_H / 1000, fill_rgb, accent);

    if (!t->painted || t->painted_rgb != rgb || t->painted_on != v->on ||
        t->painted_online != v->online) {
        const uint8_t c[3] = {(uint8_t)(rgb >> 16), (uint8_t)(rgb >> 8),
                              (uint8_t)rgb};
        ui_theme_fixture_icon_set(t->orb, v->on, c);
        if (v->on) {
            ui3_set_bg(t->power, rgb);
            ui3_set_border_color(t->power, rgb);
        }
        ui3_set_bg(t->fx_dot, rgb);
        t->painted = true;
        t->painted_rgb = rgb;
        t->painted_on = v->on;
        t->painted_online = v->online;
    }

    /* The percent follows the fill; "Off" once a fade-out reaches 0. */
    const int pct = (t->tw.lvl + 5) / 10;
    char text[16];
    if (v->on) {
        snprintf(text, sizeof(text), "%d%%", pct < 1 ? 1 : pct);
    } else if (pct > 0) {
        snprintf(text, sizeof(text), "%d%%", pct);
    } else {
        snprintf(text, sizeof(text), "Off");
    }
    label_set_if_changed(t->percent, text);
}

static tile_ui_t *tile_of(const void *var)
{
    for (int i = 0; i < HA_LIGHT_COUNT; i++) {
        if (var != NULL && s_home.tile[i].tile == var) {
            return &s_home.tile[i];
        }
    }
    return NULL;
}

/* var is the tile; a tile already forgotten by home_reset() is skipped. */
static void tile_tween_cb(void *var, int32_t v)
{
    tile_ui_t *t = tile_of(var);
    if (t == NULL || !t->view_valid) {
        return;
    }
    ui3_tween_step(&t->tw, v);
    tile_paint(t);
}

void home_tile_render(int index)
{
    if (index < 0 || index >= HA_LIGHT_COUNT ||
        s_home.tile[index].tile == NULL || dash_ui_paused()) {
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
    if (first || old.online != v.online || old.fx != v.fx) {
        tile_style_power(t, v.online, v.fx);
    }
    if (first || old.on != v.on) {
        if (!v.on) {
            ui3_set_bg(t->power, UI3_SURFACE_2);
            ui3_set_border_color(t->power, UI3_BORDER);
        }
        ui3_set_text_color(t->power_label, v.on ? UI3_BG : UI3_TEXT);
        ui3_set_text_color(t->name, v.on ? UI3_TEXT : UI3_DIM);
        ui3_set_text_color(t->percent, v.on ? UI3_TEXT : UI3_DIM);
    }

    /* 14.3: level and colour changes from HA, power, scenes or the room
     * tween from the shown value. A drag (R5), any effect driving the
     * colour (firmware FX, HA script, bulb effect: R7), an online change,
     * the first paint and motion off are instant. */
    const int to_lvl = v.on ? v.pct * 10 : 0;
    const bool tween = !first && !v.dragging && old.online == v.online &&
                       !light_fx_drives(light) && home_motion_on();
    if (!tween) {
        ui3_tween_jump(&t->tw, t->tile, tile_tween_cb, to_lvl, v.rgb);
        tile_paint(t);
    } else if (to_lvl != t->tw.to_lvl || v.rgb != t->tw.to_rgb) {
        const uint32_t ms =
            v.rgb != t->tw.to_rgb ? TILE_COLOR_MS : TILE_LEVEL_MS;
        ui3_tween_to(&t->tw, t->tile, tile_tween_cb, to_lvl, v.rgb, ms);
    } else if (lv_anim_get(t->tile, tile_tween_cb) == NULL) {
        tile_paint(t); /* on/off style only (the level target is unchanged) */
    }

    char text[32];

    /* Sub label priority: Unavailable > Sending... > members; an effect pill
     * replaces it while online and settled. */
    const bool show_fx = tile_shows_fx(&v);
    ui3_show(t->fx_pill, show_fx);
    ui3_show(t->sub, !show_fx);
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

    if (first || old.pending != v.pending || old.fx != v.fx ||
        old.online != v.online) {
        tile_loops(t);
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
    detail_request_open(SCREEN_ROOM_0 + index);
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
    ui3_fill_create(&t->fill, t->tile, FILL_W, FILL_H, FILL_R);

    /* 2. Invisible vertical slider over the whole tile. */
    t->slider = ui3_level_slider(t->tile, FILL_W, FILL_H);
    lv_obj_add_event_cb(t->slider, tile_slider_cb, LV_EVENT_PRESSED, ud);
    lv_obj_add_event_cb(t->slider, tile_slider_cb, LV_EVENT_VALUE_CHANGED, ud);
    lv_obj_add_event_cb(t->slider, tile_slider_cb, LV_EVENT_RELEASED, ud);
    lv_obj_add_event_cb(t->slider, tile_slider_cb, LV_EVENT_PRESS_LOST, ud);

    /* 3. Header: opens the room. Its children are not clickable. */
    t->header = ui3_plain(t->tile, 0, 0, FILL_W, 136);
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

    t->fx_pill = ui3_plain(t->header, 16, 104, LV_SIZE_CONTENT, 24);
    lv_obj_set_style_radius(t->fx_pill, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(t->fx_pill, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(t->fx_pill, lv_color_hex(UI3_SURFACE_3), 0);
    lv_obj_set_style_pad_hor(t->fx_pill, 10, 0);
    lv_obj_set_flex_flow(t->fx_pill, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(t->fx_pill, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(t->fx_pill, 6, 0);
    t->fx_dot = ui3_dot(t->fx_pill, 0, 0, 8, UI3_DIM);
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
        ui3_set_selected_fade(s_home.scene_btn[s_home.ring_scene], false,
                              false);
    }
    if (active >= 0 && active < DASH_SCENE_COUNT) {
        /* 14.3: the new ring fades in (var = the scene button). */
        ui3_set_selected_fade(s_home.scene_btn[active], true,
                              home_motion_on());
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
    return ui3_hex(lv_color_hsv_to_rgb((uint16_t)room->hue, 100, 100));
}

static void scenes_build(lv_obj_t *root)
{
    /* 4 px of slack around the buttons for the selection ring (outline 2,
     * pad 2): caps at (24, 452), buttons at y 480 on screen. */
    s_home.scenes = ui3_plain(root, 20, 448, 984, 136);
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
            lv_obj_t *d = ui3_plain(btn, 16 + j * 20, 14, 14, 14);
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
    ha_client_retry_now();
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

    lv_obj_t *icon = ui3_dot(card, 0, 0, 52, UI3_ERR_ICON);
    lv_obj_t *warn = ui3_label(icon, LV_SYMBOL_WARNING, &lv_font_montserrat_20,
                               UI3_ERR, 0, 0);
    lv_obj_center(warn);

    lv_obj_t *text = ui3_plain(card, 0, 0, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_flex_grow(text, 1);
    lv_obj_set_flex_flow(text, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(text, 4, 0);
    ui3_label(text, "Home Assistant is unreachable", &lv_font_montserrat_20,
              UI3_TEXT, 0, 0);
    ui3_label(text,
              "Showing the last known state. Controls unlock when it "
              "reconnects.",
              &lv_font_montserrat_14, UI3_MUTED, 0, 0);

    lv_obj_t *retry = ui3_chip(card, offline_retry_cb, NULL);
    lv_obj_set_style_bg_color(retry, lv_color_hex(UI3_TEXT), 0);
    lv_obj_set_style_border_color(retry, lv_color_hex(UI3_TEXT), 0);
    lv_obj_set_style_text_color(retry, lv_color_hex(UI3_BG), 0);
    lv_obj_set_style_bg_color(retry, lv_color_hex(UI3_MUTED),
                              LV_STATE_PRESSED);
    lv_obj_t *retry_label = lv_label_create(retry);
    lv_label_set_text(retry_label, "Retry now");
    lv_obj_set_style_text_font(retry_label, &lv_font_montserrat_14, 0);

    lv_obj_t *diag = ui3_chip(card, offline_diag_cb, NULL);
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
        ui3_set_bg(s_home.status_dot, color);
        label_set_if_changed(s_home.status_label, text);

        const bool offline = state == HA_OFFLINE;
        ui3_show(s_home.scenes, !offline);
        ui3_show(s_home.offline_card, offline);
        ui3_set_opa(s_home.all_off, offline ? LV_OPA_50 : LV_OPA_COVER);
        ui3_set_clickable(s_home.all_off, !offline);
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

void home_overlays_front(void)
{
    /* Sheet, then toast: the toast stays the topmost child. */
    if (s_home.sheet != NULL) {
        lv_obj_move_foreground(s_home.sheet);
    }
    if (s_home.toast != NULL) {
        lv_obj_move_foreground(s_home.toast);
    }
}

void home_build(lv_obj_t *dash_root)
{
    home_reset();
    ui_theme_v3_init();

    s_home.root = ui3_plain(dash_root, 0, 0, lv_pct(100), lv_pct(100));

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
        lv_anim_delete(s_home.toast, toast_anim_cb);
        if (ui3_motion_on()) {
            /* Fades out, then hides itself (toast_faded_cb). */
            toast_fade(lv_obj_get_style_bg_opa(s_home.toast, LV_PART_MAIN),
                       LV_OPA_TRANSP, toast_faded_cb);
        } else {
            toast_anim_cb(s_home.toast, LV_OPA_COVER);
            ui3_show(s_home.toast, false);
        }
    }
}

void home_motion_refresh(void)
{
    if (s_home.root == NULL) {
        return;
    }
    const bool motion = home_motion_on();
    if (s_home.weather_icon_valid) {
        ui_theme_weather_icon_set(s_home.weather_icon,
                                  s_home.weather_icon_cond, motion);
    }
    for (int i = 0; i < HA_LIGHT_COUNT; i++) {
        tile_ui_t *t = &s_home.tile[i];
        if (!t->view_valid) {
            continue;
        }
        if (!motion && lv_anim_get(t->tile, tile_tween_cb) != NULL) {
            /* Motion off mid-tween: land on the target now. */
            ui3_tween_jump(&t->tw, t->tile, tile_tween_cb, t->tw.to_lvl,
                           t->tw.to_rgb);
            tile_paint(t);
        }
        tile_loops(t);
    }
}
