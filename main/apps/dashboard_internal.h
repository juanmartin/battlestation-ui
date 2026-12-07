#pragma once

/*
 * Private interface between the dashboard sources. Not for other apps.
 *
 *   dashboard.c       state, HA command plumbing, FX engine, kitchen timer,
 *                     scenes, kept detail screens, lifecycle and timer
 *   dashboard_home.c  the UI v3 home screen (docs/UI_V3_SPEC.md section 5)
 *
 * Everything here runs on the LVGL task unless stated otherwise.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "ha_client.h"
#include "lvgl.h"

/* Quick palette slots (FX cycle colors) and the v2.3 detail palette. */
#define CARD_QUICK_COLORS 8
#define LIGHT_PALETTE_COUNT 16

typedef enum {
    LOCAL_FX_NONE = 0,
    LOCAL_FX_MIC_RHYTHM, /* ES7210 mic beats -> chosen cycle palette */
    LOCAL_FX_RAINBOW,    /* COLOR CYCLE: smooth multi-color crossfade */
} local_fx_mode_t;

/* Detail screens opened over the home screen. */
enum {
    CARD_CLOCK = 0,
    CARD_WEATHER,
    CARD_STATUS,
    CARD_LIGHT_0,
    CARD_LIGHT_1,
    CARD_LIGHT_2,
    CARD_LIGHT_3,
    /* Individual bulb screens for the two grouped panels. */
    CARD_LIGHT_SUBGROUP_0,
    CARD_LIGHT_SUBGROUP_1,
};

typedef struct {
    bool running;
    bool ringing;
    int duration_sec;
    int remaining_sec;
} kitchen_timer_view_t;

typedef struct {
    int index;

    /* v2.3 light detail handles (replaced by the room screen in M2). */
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
    lv_obj_t *detail_scene_btn;
    lv_obj_t *detail_script_status;
    lv_obj_t *detail_mic_btn;
    lv_obj_t *detail_mic_label;
    lv_obj_t *detail_cycle_btn;
    lv_obj_t *detail_cycle_label;
    lv_obj_t *detail_cycle_chips[CARD_QUICK_COLORS];
    lv_obj_t *detail_fx_title;      /* "MIC SENSITIVITY" or "FADE TIME" */
    lv_obj_t *detail_fx_slider;     /* mic sensitivity (MIC) or fade ms (CYCLE) */
    lv_obj_t *detail_fx_value_label;

    /* Free-choice color picker in the detail view. */
    lv_obj_t *detail_rgb_hex;
    lv_obj_t *detail_hue_slider;
    lv_obj_t *detail_sat_slider;
    lv_obj_t *detail_color_preview;
    lv_obj_t *detail_palette_tiles[LIGHT_PALETTE_COUNT];

    lv_obj_t *detail_title;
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
    uint32_t last_realtime_send_ms;
    bool applying;
    /* A finger is on a v3 brightness slider for this light (set on PRESSED,
     * cleared on RELEASED/PRESS_LOST); light_pull() then ignores HA echoes. */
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
/* Re-render every view of this light (v2.3 detail if open, home tile). */
void light_refresh(light_ui_t *light);
/* Power toggle; turning off stops local FX, turning on from below 5 %
 * restores 60 %. Queues the HA command and opens the pending window. */
void light_toggle_power(light_ui_t *light);
/* v3 brightness slider: 0 = off, 1..100 = on at max(1, pct * 255 / 100).
 * commit = false sends at most every REALTIME_SLIDER_INTERVAL_MS; commit =
 * true (release) always sends and opens the pending window. */
void light_set_brightness_pct(light_ui_t *light, int pct, bool commit);
/* Top-bar All off (same behaviour as the v2.3 ALL OFF button). */
void dash_all_off(void);

void kitchen_timer_snapshot(kitchen_timer_view_t *out);
void kitchen_timer_stop_alarm(void);
void format_countdown(int seconds, char *out, size_t size);
void label_set_if_changed(lv_obj_t *label, const char *text);

/* Deferred detail open (refused while another transition is pending). */
void detail_request_open(int kind);

/* ---- dashboard_home.c: the v3 home screen -------------------------------- */

/* Builds the home screen, then the Apps sheet and the toast, as children of
 * the dashboard root. Call once per mount. */
void home_build(lv_obj_t *dash_root);
/* Forget every home handle (the LVGL tree is deleted by the app manager). */
void home_reset(void);
lv_obj_t *home_root(void);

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
