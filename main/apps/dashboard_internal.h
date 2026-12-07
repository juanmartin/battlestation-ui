#pragma once

/*
 * Private interface between the dashboard sources. Not for other apps.
 *
 *   dashboard.c       state, HA command plumbing, FX engine, kitchen timer,
 *                     scenes, kept detail screens, navigation, lifecycle
 *   dashboard_home.c  the UI v3 home screen (docs/UI_V3_SPEC.md section 5)
 *   dashboard_room.c  the UI v3 room screen: group and Bulbs views (6)
 *
 * Everything here runs on the LVGL task unless stated otherwise.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "ha_client.h"
#include "lvgl.h"

/* Quick palette slots: the eight Color cycle colors. */
#define CARD_QUICK_COLORS 8

/* Local FX settings ranges (effects panel sliders). */
#define CYCLE_FADE_MS_MIN 500
#define CYCLE_FADE_MS_MAX 5000
#define MIC_SENSITIVITY_MIN 10
#define MIC_SENSITIVITY_MAX 100

typedef enum {
    LOCAL_FX_NONE = 0,
    LOCAL_FX_MIC_RHYTHM, /* ES7210 mic beats -> chosen cycle palette */
    LOCAL_FX_RAINBOW,    /* COLOR CYCLE: smooth multi-color crossfade */
} local_fx_mode_t;

/* Screens (section 8.1). SCREEN_HOME means no screen is open over home. */
typedef enum {
    SCREEN_HOME = 0,
    SCREEN_CLOCK,
    SCREEN_WEATHER,
    SCREEN_STATUS,
    SCREEN_ROOM_0,
    SCREEN_ROOM_1,
    SCREEN_ROOM_2,
    SCREEN_ROOM_3, /* the Bulbs view is a mode of the room screen */
} screen_id_t;

typedef struct {
    bool running;
    bool ringing;
    int duration_sec;
    int remaining_sec;
} kitchen_timer_view_t;

/* Logic state of one room light. Widget handles live in the home tile and
 * room screen handle groups (section 8.2), never here. */
typedef struct {
    int index;

    int hue; /* 0..359, derived from rgb when HA state is adopted */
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
    uint32_t last_realtime_send_ms;
    bool applying;
    /* A finger is on a v3 slider of this light (brightness, Kelvin or hue;
     * set on PRESSED, cleared on RELEASED/PRESS_LOST); light_pull() then
     * ignores HA echoes. */
    bool dragging;

    /* Firmware-driven animations (independent of the HA scripts). */
    local_fx_mode_t local_fx;
    uint32_t last_fx_send_ms;
    uint32_t last_beat_ms;
    float mic_env;
    float mic_ref_db;
    uint8_t cycle_mask;
    int cycle_step;
    int mic_sensitivity;
    int cycle_fade_ms;            /* COLOR CYCLE: per-transition fade duration */
    uint8_t cycle_from_rgb[3];    /* fade start color */
    uint8_t cycle_to_rgb[3];      /* fade target color */
    uint32_t cycle_fade_start_ms; /* when the current fade began */
} light_ui_t;

/* Logic state of one member bulb (Quincho bondis 0..3, Living veladores
 * 4..5); widget handles live in the room screen (section 8.2). */
typedef struct {
    int sub_index;
    bool available;
    bool on;
    int brightness; /* 0..255 */
    uint32_t color_modes;
    uint16_t min_color_temp_k;
    uint16_t max_color_temp_k;
    int color_temp_k;
    int hue; /* 0..359, derived from rgb when HA state is adopted */
    int sat;
    uint8_t rgb[3];
    bool pending;
    uint32_t pending_until_ms;
    uint32_t last_send_ms;
    /* A finger is on a slider of this bulb; HA echoes are not adopted. */
    bool dragging;
} sublight_t;

/* ---- Scenes (table in dashboard.c, section 7) ---------------------------- */

#define DASH_SCENE_COUNT 5

typedef struct {
    bool on;
    uint8_t pct;          /* brightness 1..100 when on */
    uint16_t kelvin;      /* white at this Kelvin, or 0 to use the hue */
    int16_t hue;          /* 0..359 at saturation 100, used when kelvin == 0 */
    local_fx_mode_t fx;   /* optional local FX started after the color */
} dash_scene_room_t;

typedef struct {
    const char *name;
    dash_scene_room_t room[HA_LIGHT_COUNT];
} dash_scene_t;

const dash_scene_t *dash_scene(int k);
/* Index of the scene applied last, or -1 after any manual light change. */
int dash_active_scene(void);
void dash_scene_apply(int k);

/* ---- dashboard.c: state and light commands ------------------------------- */

light_ui_t *dash_light(int index);
/* Room names and member text shown on the tiles (index 0..3). */
const char *dash_room_name(int index);
const char *dash_room_members(int index);

void light_active_rgb(const light_ui_t *light, uint8_t out_rgb[3]);
bool light_supports_rgb(const light_ui_t *light);
bool light_supports_temp(const light_ui_t *light);
/* The bulb runs one of its built-in effects (not none/off/solid). */
bool light_bulb_effect_active(const light_ui_t *light);
/* Re-render every view of this light (home tile, room screen if open). */
void light_refresh(light_ui_t *light);
/* Power toggle; turning off stops local FX, turning on from below 5 %
 * restores 60 %. Queues the HA command and opens the pending window. */
void light_toggle_power(light_ui_t *light);
/* v3 brightness slider: 0 = off, 1..100 = on at max(1, pct * 255 / 100).
 * commit = false sends at most every REALTIME_SLIDER_INTERVAL_MS; commit =
 * true (release) always sends and opens the pending window. */
void light_set_brightness_pct(light_ui_t *light, int pct, bool commit);
/* White at this Kelvin / color at this hue (saturation 100). Same realtime
 * rule as brightness; both stop a local FX. */
void light_set_kelvin(light_ui_t *light, int kelvin, bool commit);
void light_set_hue(light_ui_t *light, int hue, bool commit);

/* Effects panel rows (section 6.5). */
typedef enum {
    FX_ROW_OFF = 0,
    FX_ROW_CYCLE,
    FX_ROW_MIC,
    FX_ROW_HA,
    FX_ROW_BULB,
    FX_ROW_COUNT,
} fx_row_t;

/* The row that matches what runs now. */
fx_row_t light_fx_row(const light_ui_t *light);
/* Start that effect (OFF stops local FX, the HA script and a bulb effect).
 * white: the room shows the White tab (how a bulb effect is ended). */
void light_fx_select(light_ui_t *light, fx_row_t row, bool white);
void light_script_start(light_ui_t *light, ha_script_mode_t mode);
void light_script_stop(light_ui_t *light);
/* Start a built-in bulb effect, or end it with effect == NULL by sending the
 * steady White (Kelvin) or Color (RGB) state. */
void light_bulb_effect(light_ui_t *light, const char *effect, bool white);
/* Toggle one cycle color; false (nothing changed) when two would not stay. */
bool light_cycle_toggle(light_ui_t *light, int chip);
void light_set_cycle_fade(light_ui_t *light, int ms);
void light_set_mic_sensitivity(light_ui_t *light, int pct);
int cycle_mask_count(uint8_t mask);
/* RGB of quick palette slot i (the eight cycle colors). */
const uint8_t *dash_cycle_rgb(int i);
/* Member bulbs (spec 6.3). Rooms 0 (Quincho) and 1 (Living) have them. */
sublight_t *dash_sublight(int sub_index);
int dash_room_bulb_first(int room);
int dash_room_bulb_count(int room); /* 0 for single-bulb rooms */
const char *dash_sublight_name(int sub_index);
bool sublight_supports_rgb(const sublight_t *sub);
bool sublight_supports_temp(const sublight_t *sub);
/* Same command rules as the room light: realtime sends at most every
 * REALTIME_SLIDER_INTERVAL_MS while commit is false, a queued command plus
 * the pending window on commit, 0 % = off. Each stops the group's firmware
 * FX first (it would overwrite the bulb on its next send). */
void sublight_toggle_power(sublight_t *sub);
void sublight_set_brightness_pct(sublight_t *sub, int pct, bool commit);
void sublight_set_kelvin(sublight_t *sub, int kelvin, bool commit);
void sublight_set_hue(sublight_t *sub, int hue, bool commit);

/* Top-bar All off (same behaviour as the v2.3 ALL OFF button). */
void dash_all_off(void);

void kitchen_timer_snapshot(kitchen_timer_view_t *out);
void kitchen_timer_stop_alarm(void);
void format_countdown(int seconds, char *out, size_t size);
void label_set_if_changed(lv_obj_t *label, const char *text);

/* Deferred screen transitions (refused while another one is pending). */
void detail_request_open(int kind);
void detail_request_close(void);
void detail_request_replace(int kind);

/* ---- dashboard_home.c: the v3 home screen -------------------------------- */

/* Builds the home screen, then the Apps sheet and the toast, as children of
 * the dashboard root. Call once per mount. */
void home_build(lv_obj_t *dash_root);
/* Forget every home handle (the LVGL tree is deleted by the app manager). */
void home_reset(void);
lv_obj_t *home_root(void);
/* Keep the Apps sheet and the toast above a screen opened over home. */
void home_overlays_front(void);

void home_tick(void);           /* every 100 ms: toast deadline */
void home_update_header(void);  /* every 1 s: time and date */
/* Every 500 ms: HA status chip, offline card vs scenes, All off, scene ring. */
void home_update_ha(void);
void home_update_network(bool connected, int rssi);
void home_update_weather(bool configured, bool available,
                         const ha_weather_t *weather);
void home_update_timer(const kitchen_timer_view_t *view);
/* Redraw one room tile when its view changed (cheap no-op otherwise). */
void home_tile_render(int index);

void toast_show(const char *msg);

/* ---- dashboard_room.c: the v3 room screen -------------------------------- */

/* Build the group view of room `index` inside `root` (a full-screen screen
 * container created by the navigation code). */
void room_build(lv_obj_t *root, int index);
/* Forget every room handle (memset); call when the screen is deleted. */
void room_reset(void);
/* Redraw the open room screen when its view of light `index` changed. */
void room_render(int index);
/* Redraw a member bulb's tile (and the Light panel when it is selected)
 * when the room's Bulbs view shows it and its view changed. */
void room_render_bulb(int sub_index);
