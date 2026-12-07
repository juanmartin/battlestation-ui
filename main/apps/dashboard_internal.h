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

/* Commands HA has not confirmed yet (F5). Each command sets its bits and
 * keeps the values it sent, with ha_client's report counter at that time
 * per bit; the pull adopts a field only while its bit is clear. A bit
 * clears when a report from HA after its send carries the sent value (RGB
 * within 8 per channel, Kelvin within 100, brightness within 3), never on
 * ha_client's own optimistic update; or when the window runs out. A report
 * that does not match is a stale echo and is not adopted while the bit is
 * set. A command that changes nothing gets no report from HA: those bits
 * (`noop`) clear on the last report once the sends settle. */
#define PEND_POWER (1u << 0)
#define PEND_BRI (1u << 1)
#define PEND_TEMP (1u << 2)
#define PEND_RGB (1u << 3)
#define PEND_EFFECT (1u << 4)
#define PEND_SCRIPT (1u << 5)
#define PEND_BIT_COUNT 6

typedef struct {
    uint8_t mask;
    bool on;
    bool script;
    uint8_t script_mode;
    uint8_t rgb[3];
    int brightness;
    int kelvin;
    uint32_t sent_ms;  /* last command that set a bit */
    uint32_t until_ms; /* every bit clears at this time */
    /* Per bit: ha_light_state_t.report_seq (script_report_seq for
     * PEND_SCRIPT) at the bit's last send. */
    uint32_t seq[PEND_BIT_COUNT];
    uint8_t noop; /* bits whose every send carried HA's last report */
    char effect[HA_EFFECT_NAME_MAX];
} pend_t;

/* Logic state of one room light. Widget handles live in the home tile and
 * room screen handle groups (section 8.2), never here. */
typedef struct {
    int index;

    int hue; /* 0..359, derived from rgb when HA state is adopted */
    int sat;

    bool on;
    int brightness;
    uint32_t color_modes;
    /* HA's color_mode now (one HA_COLOR_MODE_* bit, 0 unknown); set
     * optimistically by White/Color commands. */
    uint32_t color_mode;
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
    /* pend.mask != 0: what the views show as "Sending...". */
    bool pending;
    pend_t pend;
    uint32_t last_realtime_send_ms;
    bool applying;
    /* Last ha_light_state_t.external_off_seq seen (F3). */
    uint16_t off_seq;
    bool off_seq_valid;
    /* A finger is on a v3 slider of this light (brightness, Kelvin or hue;
     * set on PRESSED, cleared on RELEASED/PRESS_LOST); light_pull() then
     * ignores HA echoes. */
    bool dragging;

    /* Firmware-driven animations (independent of the HA scripts). */
    local_fx_mode_t local_fx;
    /* A local FX stopped and left the bulb at its last level (Mic rhythm
     * pulses it): the next command carries `brightness` explicitly with
     * PEND_BRI, which clears this. Until then the pull keeps `brightness`
     * while the light is off. */
    bool bri_restore;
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
    uint32_t color_mode; /* as light_ui_t.color_mode */
    uint16_t min_color_temp_k;
    uint16_t max_color_temp_k;
    int color_temp_k;
    int hue; /* 0..359, derived from rgb when HA state is adopted */
    int sat;
    uint8_t rgb[3];
    bool pending; /* pend.mask != 0 */
    pend_t pend;  /* PEND_POWER/BRI/TEMP/RGB only */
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
/* Any effect drives the light's colour: firmware FX, HA script or a bulb
 * effect. Views paint instantly then (no tweens, spec 14.3 / R7). */
bool light_fx_drives(const light_ui_t *light);
/* The display is off with the dashboard mounted (a light FX keeps the
 * screensaver away): renders are skipped, the FX engine keeps sending. */
bool dash_ui_paused(void);
/* Re-render every view of this light (home tile, room screen if open). */
void light_refresh(light_ui_t *light);
/* Power toggle; turning off stops local FX and the HA script, turning on
 * from below 5 % restores 60 %. Queues the HA command and opens the pending
 * window (PEND_POWER, plus PEND_BRI when on). */
void light_toggle_power(light_ui_t *light);
/* v3 brightness slider: 0 = off, 1..100 = on at max(1, pct * 255 / 100).
 * commit = false sends at most every REALTIME_SLIDER_INTERVAL_MS and keeps
 * a 2.5 s pending window (F4); commit = true (release) always sends and
 * opens the 5 s window. Brightness never stops a running FX. */
void light_set_brightness_pct(light_ui_t *light, int pct, bool commit);
/* White at this Kelvin / color at this hue (saturation 100). Same realtime
 * rule as brightness; both stop a local FX and a running HA script on the
 * first event (F6). */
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
/* Motion gate or home visibility changed (14.1 R6): re-derive the home
 * loops (weather chip, pending orbs, FX dots) from the stored views. */
void home_motion_refresh(void);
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
/* Motion gate changed (R6): re-derive the room loops from the stored view. */
void room_motion_refresh(void);
