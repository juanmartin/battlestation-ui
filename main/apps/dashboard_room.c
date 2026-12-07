/*
 * UI v3 room screen (docs/UI_V3_SPEC.md section 6): header, then either the
 * group view (brightness column, Light panel, Effects panel; 6.2, 6.4, 6.5)
 * or, for Quincho and Living, the Bulbs view (member bulb tiles and a Light
 * panel for the selected bulb; 6.3). The Group/Bulbs segment switches the
 * two modes by showing and hiding widgets; the Bulbs view is built on the
 * first Bulbs tap of each open, which keeps opening a room quick.
 *
 * The navigation code in dashboard.c creates the full-screen container and
 * calls room_build(); every handle lives in s_room and is cleared with one
 * memset by room_reset() when the screen is deleted (section 8.2).
 * room_render() and room_render_bulb() write widgets only when a view
 * changed (section 8.3). No timers or async calls, no shadows, no
 * clip_corner, no opa layers, no per-tick allocations. Everything runs on
 * the LVGL task.
 *
 * Motion (section 14), lv_anim only and gated by ui3_motion_on(): the
 * column and bulb tile level/colour tweens (var = the column / the tile),
 * the header orb crossfade (var = the orb), the power pill crossfade (var =
 * the pill) and knob nudge (var = the knob), the pending orb pulse and the
 * running effect's live dot (var = their leaf shapes). Each callback
 * touches only its var and that object's children and maps var back to
 * s_room by comparing handles, so a reset handle makes it a no-op (R1).
 */

#include "dashboard_internal.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bsp/esp-bsp.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "ui_theme.h"

static const char *TAG = "room";

/* U+2022 and U+00B0, the only non-ASCII glyphs in the v3 fonts. */
#define BULLET " \xE2\x80\xA2 "
#define DEGREE "\xC2\xB0"

/* While a local FX runs, colour-only repaints are spaced this far (8.3). */
#define FX_RENDER_MIN_MS 120u

#define BODY_Y 88
#define BODY_H 488

/* Brightness column (6.2): panel 168 x 488, 1 px border, radius 28. */
#define COL_W 168
#define COL_R 28
#define COL_FILL_W (COL_W - 2)
#define COL_FILL_H (BODY_H - 2)
#define COL_FILL_R (COL_R - 1)

/* Light panel (6.4): group at x 208 (w 400), bulb at x 632 (w 368);
 * content = w minus the 1 px border and pad 20. */
#define LP_PAD 20
#define LP_GROUP_X 208
#define LP_GROUP_W 400
#define LP_BULB_X 632
#define LP_BULB_W 368

/* Effects panel content box: 376 x 488 minus 1 px border and pad 16. */
#define FP_W 342
#define FP_H 454
#define OPT_W 336
#define OPT_H (FP_H - 284)

/* Bulbs view (6.3): tiles container, gap 12. */
#define BULBS_X 24
#define BULBS_W 592
#define BULBS_GAP 12
#define BULB_HEADER_H 132
#define BULB_FILL_R 23

/* Horizontal sliders: 36 px track, 32 px knob. */
#define SLIDER_H 36
#define KNOB_INSET 17 /* main pad: keeps the knob inside a gradient track */

/* Power circle "on" tint: UI3_BG at 16 %. */
#define POWER_CIRCLE_OPA ((lv_opa_t)41)
/* 14.3 timings: level 260 ms, colour 300 ms, power pill 180 ms, FX live
 * dot 1.2 s each way; the knob nudges in from 10 px. */
#define LEVEL_MS 260u
#define COLOR_MS 300u
#define POWER_MS 180u
#define KNOB_NUDGE 10
#define FX_DOT_PULSE_MS 1200u
/* Unselected cycle chips. */
#define CHIP_DIM_OPA ((lv_opa_t)89)

#define SWATCH_COUNT 8
#define PRESET_COUNT 3
#define TAB_NONE 0
#define TAB_WHITE 1
#define TAB_COLOR 2
#define MODE_GROUP 0
#define MODE_BULBS 1
#define BULB_MAX HA_SUBLIGHT_QUINCHO_COUNT

/* Group-level view (header, brightness column, Effects panel). Built from
 * a zeroed struct, so memcmp also covers the padding. */
typedef struct {
    bool online;
    bool on;
    bool pending;
    bool dragging;
    bool rgb_ok;
    bool script_ok;
    bool script_running;
    bool bulb_active;
    bool local_fx; /* a firmware FX runs (stoppable without HA) */
    uint8_t pct;
    uint8_t fx_row;
    uint8_t cycle_mask;
    uint8_t mic_sens;
    uint8_t script_mode;
    uint8_t effect_count;
    uint16_t fade_ms;
    uint32_t rgb;
    char effect[HA_EFFECT_NAME_MAX];
    char effects[HA_EFFECT_COUNT][HA_EFFECT_NAME_MAX];
} room_view_t;

/* What a Light panel shows for its target (group light or selected bulb). */
typedef struct {
    bool available;
    bool rgb_ok;
    bool temp_ok;
    bool dragging;
    uint8_t tab;
    int8_t target; /* selected bulb, or -1 for the group */
    uint16_t kelvin; /* rounded to 100 */
    uint16_t kmin;
    uint16_t kmax;
    uint16_t hue;
} lp_view_t;

/* One Light panel (6.4): the group's, or the Bulbs view's. */
typedef struct {
    lv_obj_t *panel;
    bool bulb; /* edits the selected bulb instead of the group light */
    int w;     /* content width */
    uint8_t tab;
    lv_obj_t *title;
    lv_obj_t *tabs;
    lv_obj_t *tab_white;
    lv_obj_t *tab_color;
    lv_obj_t *white_sec;
    lv_obj_t *k_value;
    lv_obj_t *k_name;
    lv_obj_t *k_slider;
    lv_obj_t *preset[PRESET_COUNT];
    int preset_sel;
    lv_obj_t *color_sec;
    lv_obj_t *swatch[SWATCH_COUNT];
    lv_obj_t *swatch_check[SWATCH_COUNT];
    int swatch_sel;
    lv_obj_t *hue_value;
    lv_obj_t *hue_slider;
    lv_obj_t *note;
    lv_obj_t *blocker; /* bulb panel: covers it while the bulb is unavailable */
    lp_view_t view;
    bool view_valid;
    uint32_t last_render_ms;
} lp_ui_t;

/* One bulb tile of the Bulbs view (6.3). */
typedef struct {
    bool online;
    bool on;
    bool pending;
    bool dragging;
    bool selected;
    bool white;
    bool plain; /* brightness only: no Kelvin, no colour */
    uint8_t pct;
    uint16_t kelvin; /* rounded to 100 */
    uint16_t hue;
    uint32_t rgb;
} bulb_view_t;

typedef struct {
    lv_obj_t *tile;
    ui3_fill_t fill;
    lv_obj_t *slider;
    lv_obj_t *header;
    lv_obj_t *name;
    lv_obj_t *state;
    lv_obj_t *power;
    lv_obj_t *power_label;
    lv_obj_t *percent;
    bulb_view_t view;
    bool view_valid;
    ui3_tween_t tw; /* shown level (0..1000) and colour */
    bool painted;
    bool painted_on;
    uint32_t painted_rgb;
} bulb_tile_t;

/* Every room handle, cleared with one memset (section 8.2). */
typedef struct {
    lv_obj_t *root;
    int index;
    int mode;
    int bulb_first;
    int bulb_count; /* 0: no Bulbs view */
    int bulb_sel;   /* sub_index of the selected bulb */

    /* Header (6.1). */
    lv_obj_t *orb;
    lv_obj_t *sub;
    lv_obj_t *seg_group;
    lv_obj_t *seg_bulbs;
    lv_obj_t *power;
    lv_obj_t *power_circle;
    lv_obj_t *power_text;

    /* Group view: brightness column (6.2), Light panel, Effects panel. */
    lv_obj_t *col;
    ui3_fill_t fill;
    lv_obj_t *bri_slider;
    lv_obj_t *bri_pct;
    lp_ui_t lp_group;
    lv_obj_t *fx_panel;
    lv_obj_t *row[FX_ROW_COUNT];
    lv_obj_t *row_ring[FX_ROW_COUNT];
    lv_obj_t *row_dot[FX_ROW_COUNT];
    lv_obj_t *opt[FX_ROW_COUNT];
    lv_obj_t *cycle_caps;
    lv_obj_t *cycle_chip[CARD_QUICK_COLORS];
    lv_obj_t *cycle_check[CARD_QUICK_COLORS];
    lv_obj_t *fade_label;
    lv_obj_t *fade_slider;
    lv_obj_t *mic_value;
    lv_obj_t *mic_slider;
    lv_obj_t *ha_btn[2];
    lv_obj_t *ha_status;
    lv_obj_t *ha_stop;
    lv_obj_t *fx_btn[HA_EFFECT_COUNT];
    lv_obj_t *fx_btn_label[HA_EFFECT_COUNT];
    int fx_btn_sel;
    lv_obj_t *fx_none;

    /* Bulbs view (6.3). */
    lv_obj_t *bulbs;
    bulb_tile_t bulb[BULB_MAX];
    lp_ui_t lp_bulb;

    /* Offline: a translucent touch blocker over the body. */
    lv_obj_t *blocker;

    room_view_t view;
    bool view_valid;
    uint32_t last_render_ms;

    /* Shown values of the 14.3 tweens. */
    ui3_tween_t col_tw;
    ui3_tween_t orb_tw;
    ui3_tween_t pill_tw;
} room_ui_t;

static room_ui_t s_room;

static const struct {
    int hue;
    const char *name;
} k_swatches[SWATCH_COUNT] = {
    {0, "Red"},    {28, "Orange"}, {52, "Yellow"}, {130, "Green"},
    {188, "Cyan"}, {222, "Blue"},  {275, "Purple"}, {320, "Pink"},
};

static const struct {
    int kelvin;
    const char *name;
} k_presets[PRESET_COUNT] = {
    {2700, "Warm"},
    {4000, "Neutral"},
    {6500, "Daylight"},
};

static const struct {
    const char *name;
    const char *desc;
} k_fx_rows[FX_ROW_COUNT] = {
    [FX_ROW_OFF] = {"Off", "Steady light"},
    [FX_ROW_CYCLE] = {"Color cycle", "Glides through chosen colors"},
    [FX_ROW_MIC] = {"Mic rhythm", "Follows beats from the panel mic"},
    [FX_ROW_HA] = {"Home Assistant FX", "Scene or animate script"},
    [FX_ROW_BULB] = {"Bulb effects", "The bulb's built-in list"},
};

/* Light colours, not theme: the Kelvin track and the hue rainbow show what
 * the bulb will do. */
static const uint32_t k_kelvin_track[2] = {0xFFB66E, 0xCDE8FF};
static const uint32_t k_rainbow[7] = {
    0xFF0000, 0xFFFF00, 0x00FF00, 0x00FFFF, 0x0000FF, 0xFF00FF, 0xFF0000,
};

/* Shared knob of the horizontal sliders (32 x 32 on a 36 px slider). */
static lv_style_t s_knob;
static bool s_styles_ready;

/* ------------------------------------------------------------------------- */
/* Helpers                                                                   */
/* ------------------------------------------------------------------------- */

static uint32_t rgb_hex(const uint8_t rgb[3])
{
    return ((uint32_t)rgb[0] << 16) | ((uint32_t)rgb[1] << 8) | rgb[2];
}

static void styles_init(void)
{
    if (s_styles_ready) {
        return;
    }
    s_styles_ready = true;
    lv_style_init(&s_knob);
    lv_style_set_bg_color(&s_knob, lv_color_hex(UI3_TEXT));
    lv_style_set_bg_opa(&s_knob, LV_OPA_COVER);
    lv_style_set_border_color(&s_knob, lv_color_hex(UI3_BG));
    lv_style_set_border_width(&s_knob, 3);
    lv_style_set_border_opa(&s_knob, LV_OPA_COVER);
    lv_style_set_radius(&s_knob, LV_RADIUS_CIRCLE);
    lv_style_set_pad_all(&s_knob, -2);
}

/* A label without its own text color: it inherits the parent's. */
static lv_obj_t *text_label(lv_obj_t *parent, const char *text,
                            const lv_font_t *font)
{
    lv_obj_t *label = lv_label_create(parent);
    lv_label_set_text(label, text);
    lv_obj_set_style_text_font(label, font, 0);
    return label;
}

static void wrap_label(lv_obj_t *label, int width)
{
    lv_label_set_long_mode(label, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_width(label, width);
}

static void dot_label(lv_obj_t *label, int width)
{
    lv_label_set_long_mode(label, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_width(label, width);
}

static lv_obj_t *section(lv_obj_t *parent, int x, int y, int w, int h)
{
    lv_obj_t *obj = ui3_plain(parent, x, y, w, h);
    /* Selection rings and outlines reach up to 6 px outside the box; the
     * panel padding has room for them. */
    ui3_overflow(obj, UI3_RING_EXTENT);
    return obj;
}

static void add_slider_events(lv_obj_t *slider, lv_event_cb_t cb,
                              void *user_data)
{
    lv_obj_add_event_cb(slider, cb, LV_EVENT_PRESSED, user_data);
    lv_obj_add_event_cb(slider, cb, LV_EVENT_VALUE_CHANGED, user_data);
    lv_obj_add_event_cb(slider, cb, LV_EVENT_RELEASED, user_data);
    lv_obj_add_event_cb(slider, cb, LV_EVENT_PRESS_LOST, user_data);
}

/* 36 px horizontal slider with the shared knob. */
static lv_obj_t *hslider(lv_obj_t *parent, int x, int y, int w, int min,
                         int max, lv_event_cb_t cb, void *user_data)
{
    lv_obj_t *slider = lv_slider_create(parent);
    lv_obj_remove_style_all(slider);
    lv_obj_set_pos(slider, x, y);
    lv_obj_set_size(slider, w, SLIDER_H);
    lv_slider_set_range(slider, min, max);
    lv_slider_set_value(slider, min, LV_ANIM_OFF);
    lv_obj_remove_flag(slider,
                       LV_OBJ_FLAG_SCROLL_CHAIN | LV_OBJ_FLAG_SCROLL_ON_FOCUS);
    lv_obj_set_style_radius(slider, SLIDER_H / 2, LV_PART_MAIN);
    lv_obj_set_style_radius(slider, SLIDER_H / 2, LV_PART_INDICATOR);
    lv_obj_add_style(slider, &s_knob, LV_PART_KNOB);
    add_slider_events(slider, cb, user_data);
    return slider;
}

static void slider_sync(lv_obj_t *slider, int value)
{
    if (slider != NULL && lv_slider_get_value(slider) != value) {
        lv_slider_set_value(slider, value, LV_ANIM_OFF);
    }
}

static void set_indicator_bg(lv_obj_t *slider, uint32_t hex)
{
    if (slider != NULL &&
        ui3_hex(lv_obj_get_style_bg_color(slider, LV_PART_INDICATOR)) != hex) {
        lv_obj_set_style_bg_color(slider, lv_color_hex(hex),
                                  LV_PART_INDICATOR);
    }
}

static void set_outline_width(lv_obj_t *obj, int width)
{
    if (obj != NULL &&
        lv_obj_get_style_outline_width(obj, LV_PART_MAIN) != width) {
        lv_obj_set_style_outline_width(obj, width, 0);
    }
}

/* Segmented control (6.1): chip container, pad `pad`, gap 4. */
static lv_obj_t *seg_create(lv_obj_t *parent, int h, int pad)
{
    lv_obj_t *seg = ui3_plain(parent, 0, 0, LV_SIZE_CONTENT, h);
    lv_obj_add_style(seg, &ui3_st_chip, 0);
    lv_obj_set_style_pad_all(seg, pad, 0);
    lv_obj_set_flex_flow(seg, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(seg, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(seg, 4, 0);
    return seg;
}

static lv_obj_t *seg_button(lv_obj_t *seg, int h, const char *text,
                            lv_event_cb_t cb, void *user_data)
{
    lv_obj_t *btn = ui3_plain(seg, 0, 0, LV_SIZE_CONTENT, h);
    lv_obj_set_style_radius(btn, h / 2, 0);
    lv_obj_set_style_pad_hor(btn, 22, 0);
    lv_obj_set_style_bg_color(btn, lv_color_hex(UI3_TEXT), 0);
    lv_obj_set_style_bg_opa(btn, LV_OPA_TRANSP, 0);
    lv_obj_set_style_text_color(btn, lv_color_hex(UI3_TEXT), 0);
    lv_obj_set_flex_flow(btn, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(btn, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    text_label(btn, text, &lv_font_montserrat_14);
    lv_obj_add_flag(btn, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_style(btn, &ui3_st_pressed, LV_STATE_PRESSED);
    lv_obj_add_event_cb(btn, cb, LV_EVENT_CLICKED, user_data);
    return btn;
}

/* Selected: bg TEXT, text BG. The selected segment is not clickable, so a
 * press never paints the pressed style under its dark text. */
static void seg_select(lv_obj_t *btn, bool selected)
{
    ui3_set_bg_opa(btn, selected ? LV_OPA_COVER : LV_OPA_TRANSP);
    ui3_set_text_color(btn, selected ? UI3_BG : UI3_TEXT);
    ui3_set_clickable(btn, !selected);
}

/* Power button colours shared by the header pill and the bulb tiles. */
static void power_colors(lv_obj_t *btn, lv_obj_t *text_owner, bool on,
                         uint32_t rgb)
{
    ui3_set_bg(btn, on ? rgb : UI3_SURFACE_2);
    ui3_set_border_color(btn, on ? rgb : UI3_BORDER);
    ui3_set_text_color(text_owner, on ? UI3_BG : UI3_TEXT);
}

static int clampi(int v, int lo, int hi)
{
    return v < lo ? lo : v > hi ? hi : v;
}

static int pct_of(int brightness)
{
    return clampi((brightness * 100 + 127) / 255, 1, 100);
}

static int round100(int v)
{
    return ((v + 50) / 100) * 100;
}

static int hue_distance(int a, int b)
{
    int d = abs(a - b) % 360;
    return d > 180 ? 360 - d : d;
}

static int nearest_swatch(int hue)
{
    int best = 0;
    for (int i = 1; i < SWATCH_COUNT; i++) {
        if (hue_distance(hue, k_swatches[i].hue) <
            hue_distance(hue, k_swatches[best].hue)) {
            best = i;
        }
    }
    return best;
}

static const char *kelvin_name(int kelvin)
{
    return kelvin < 3300 ? "Warm" : kelvin < 5000 ? "Neutral" : "Daylight";
}

/* A colour that may be a white, for when HA's color_mode is unknown. HA's
 * rgb_color for a very warm white is strongly saturated (Tanner
 * Helland's curve, which HA uses: 2200 K -> sat ~85 %, 2000 K -> ~94 %), so
 * a plain saturation threshold opens those whites on the Color tab. In the
 * warm-white hue band (15..45 deg) only a near-full saturation (>= 97 %,
 * what the panel's own swatches and hue slider send) counts as a colour.
 * Whites below ~1900 K reach 100 % and still read as a colour. */
static bool looks_white(int hue, int sat)
{
    return sat < 80 || (hue >= 15 && hue <= 45 && sat < 97);
}

/* HA's color_mode decides: color_temp -> White; hs, rgb, rgbw, rgbww or xy
 * -> Color. Unknown or other modes fall back to looks_white(). RGB-only
 * lights always get Color, Kelvin-only lights White. */
static uint8_t pick_tab(bool rgb_ok, bool temp_ok, uint32_t mode, int hue,
                        int sat)
{
    bool color;
    if (mode == HA_COLOR_MODE_COLOR_TEMP) {
        color = false;
    } else if ((mode & (HA_COLOR_MODE_HS | HA_COLOR_MODE_RGB |
                        HA_COLOR_MODE_RGBW | HA_COLOR_MODE_RGBWW |
                        HA_COLOR_MODE_XY)) != 0) {
        color = true;
    } else {
        color = !looks_white(hue, sat);
    }
    if (rgb_ok && (!temp_ok || color)) {
        return TAB_COLOR;
    }
    return temp_ok ? TAB_WHITE : TAB_NONE;
}

static light_ui_t *room_light(void)
{
    return s_room.root != NULL ? dash_light(s_room.index) : NULL;
}

static sublight_t *selected_bulb(void)
{
    return s_room.root != NULL && s_room.bulb_count > 0
               ? dash_sublight(s_room.bulb_sel)
               : NULL;
}

/* ------------------------------------------------------------------------- */
/* Light panel target: the group light or the selected bulb                  */
/* ------------------------------------------------------------------------- */

typedef struct {
    bool available; /* false: the selected bulb is unavailable */
    bool rgb_ok;
    bool temp_ok;
    bool dragging;
    bool local_fx;
    uint32_t color_mode;
    int kelvin;
    int kmin;
    int kmax;
    int hue;
    int sat;
} lp_target_t;

static void kelvin_range(uint16_t min_k, uint16_t max_k, int *kmin, int *kmax)
{
    *kmin = min_k > 0 ? min_k : 2700;
    *kmax = max_k > *kmin ? max_k : 6500;
}

static bool lp_target(const lp_ui_t *lp, lp_target_t *t)
{
    memset(t, 0, sizeof(*t));
    if (lp->bulb) {
        const sublight_t *sub = selected_bulb();
        if (sub == NULL) {
            return false;
        }
        t->available = sub->available;
        t->rgb_ok = sublight_supports_rgb(sub);
        t->temp_ok = sublight_supports_temp(sub);
        t->dragging = sub->dragging;
        t->color_mode = sub->color_mode;
        kelvin_range(sub->min_color_temp_k, sub->max_color_temp_k, &t->kmin,
                     &t->kmax);
        t->kelvin = sub->color_temp_k;
        t->hue = sub->hue;
        t->sat = sub->sat;
        return true;
    }
    const light_ui_t *light = room_light();
    if (light == NULL) {
        return false;
    }
    t->available = true; /* the room blocker covers an offline HA */
    t->rgb_ok = light_supports_rgb(light);
    t->temp_ok = light_supports_temp(light);
    t->dragging = light->dragging;
    t->local_fx = light->local_fx != LOCAL_FX_NONE;
    t->color_mode = light->color_mode;
    kelvin_range(light->min_color_temp_k, light->max_color_temp_k, &t->kmin,
                 &t->kmax);
    t->kelvin = light->color_temp_k;
    t->hue = light->hue;
    t->sat = light->sat;
    return true;
}

static void lp_set_dragging(const lp_ui_t *lp, bool dragging)
{
    if (lp->bulb) {
        sublight_t *sub = selected_bulb();
        if (sub != NULL) {
            sub->dragging = dragging;
        }
    } else {
        light_ui_t *light = room_light();
        if (light != NULL) {
            light->dragging = dragging;
        }
    }
}

static void lp_send_kelvin(const lp_ui_t *lp, int kelvin, bool commit)
{
    if (lp->bulb) {
        sublight_t *sub = selected_bulb();
        if (sub != NULL) {
            sublight_set_kelvin(sub, kelvin, commit);
        }
    } else {
        light_ui_t *light = room_light();
        if (light != NULL) {
            light_set_kelvin(light, kelvin, commit);
        }
    }
}

static void lp_send_hue(const lp_ui_t *lp, int hue, bool commit)
{
    if (lp->bulb) {
        sublight_t *sub = selected_bulb();
        if (sub != NULL) {
            sublight_set_hue(sub, hue, commit);
        }
    } else {
        light_ui_t *light = room_light();
        if (light != NULL) {
            light_set_hue(light, hue, commit);
        }
    }
}

static void lp_render(lp_ui_t *lp);

/* Repaint after a Light panel change. While the finger moves only the
 * edited views repaint; a commit refreshes the group views too (a bulb
 * edit stops the group's firmware FX). */
static void lp_changed(lp_ui_t *lp, bool commit)
{
    light_ui_t *light = room_light();
    if (lp->bulb) {
        room_render_bulb(s_room.bulb_sel);
        if (commit && light != NULL) {
            light_refresh(light);
        }
    } else if (commit && light != NULL) {
        light_refresh(light);
    } else {
        room_render(s_room.index);
    }
}

/* ------------------------------------------------------------------------- */
/* Event callbacks                                                           */
/* ------------------------------------------------------------------------- */

static void room_loops(void);
static void room_tweens_settle(bool all);

static void mode_apply(void)
{
    const bool bulbs = s_room.mode == MODE_BULBS;
    ui3_show(s_room.col, !bulbs);
    ui3_show(s_room.lp_group.panel, !bulbs);
    ui3_show(s_room.fx_panel, !bulbs);
    ui3_show(s_room.bulbs, bulbs);
    ui3_show(s_room.lp_bulb.panel, bulbs);
    if (s_room.seg_group != NULL) {
        seg_select(s_room.seg_group, !bulbs);
        seg_select(s_room.seg_bulbs, bulbs);
    }
    room_tweens_settle(false); /* the hidden view lands now (R7) */
    room_loops(); /* the live dot sits in the (hidden) Effects panel */
}

static void back_cb(lv_event_t *e)
{
    (void)e;
    detail_request_close();
}

static void bulbs_view_ensure(void);

static void mode_cb(lv_event_t *e)
{
    const int mode = (int)(intptr_t)lv_event_get_user_data(e);
    if (s_room.root == NULL || mode == s_room.mode ||
        (mode == MODE_BULBS && s_room.bulb_count == 0)) {
        return;
    }
    if (mode == MODE_BULBS) {
        bulbs_view_ensure();
    }
    s_room.mode = mode;
    mode_apply();
}

static void power_cb(lv_event_t *e)
{
    (void)e;
    light_ui_t *light = room_light();
    if (light == NULL) {
        return;
    }
    light_toggle_power(light);
    light_refresh(light);
}

/* Same rules as the tile slider: dragging flag, 0 = off, throttled realtime
 * sends while the finger moves, commit on release. */
static void bri_slider_cb(lv_event_t *e)
{
    light_ui_t *light = room_light();
    if (light == NULL || s_room.bri_slider == NULL) {
        return;
    }
    const lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_PRESSED) {
        light->dragging = true;
        return;
    }
    const int pct = (int)lv_slider_get_value(s_room.bri_slider);
    if (code == LV_EVENT_VALUE_CHANGED) {
        light_set_brightness_pct(light, pct, false);
        room_render(s_room.index);
    } else if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
        light->dragging = false;
        light_set_brightness_pct(light, pct, true);
        light_refresh(light);
    }
}

static void tab_cb(lv_event_t *e)
{
    lp_ui_t *lp = (lp_ui_t *)lv_event_get_user_data(e);
    lp_target_t t;
    if (lp == NULL || !lp_target(lp, &t)) {
        return;
    }
    const uint8_t tab = lv_event_get_current_target(e) == lp->tab_white
                            ? TAB_WHITE
                            : TAB_COLOR;
    if (tab == lp->tab || (tab == TAB_WHITE && !t.temp_ok) ||
        (tab == TAB_COLOR && !t.rgb_ok)) {
        return;
    }
    lp->tab = tab;
    /* Switching the tab switches the light's mode right away (6.4). */
    if (tab == TAB_WHITE) {
        lp_send_kelvin(lp, t.kelvin, true);
    } else {
        lp_send_hue(lp, t.hue, true);
    }
    lp_changed(lp, true);
}

static void kelvin_slider_cb(lv_event_t *e)
{
    lp_ui_t *lp = (lp_ui_t *)lv_event_get_user_data(e);
    if (lp == NULL || lp->k_slider == NULL) {
        return;
    }
    const lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_PRESSED) {
        lp_set_dragging(lp, true);
        return;
    }
    const int kelvin = (int)lv_slider_get_value(lp->k_slider) * 100;
    if (code == LV_EVENT_VALUE_CHANGED) {
        lp_send_kelvin(lp, kelvin, false);
        lp_changed(lp, false);
    } else if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
        lp_set_dragging(lp, false);
        lp_send_kelvin(lp, kelvin, true);
        lp_changed(lp, true);
    }
}

static void preset_cb(lv_event_t *e)
{
    lp_ui_t *lp = (lp_ui_t *)lv_event_get_user_data(e);
    if (lp == NULL) {
        return;
    }
    const void *target = lv_event_get_current_target(e);
    for (int i = 0; i < PRESET_COUNT; i++) {
        if (lp->preset[i] == target) {
            lp_send_kelvin(lp, k_presets[i].kelvin, true);
            lp_changed(lp, true);
            return;
        }
    }
}

static void swatch_cb(lv_event_t *e)
{
    lp_ui_t *lp = (lp_ui_t *)lv_event_get_user_data(e);
    if (lp == NULL) {
        return;
    }
    const void *target = lv_event_get_current_target(e);
    for (int i = 0; i < SWATCH_COUNT; i++) {
        if (lp->swatch[i] == target) {
            lp_send_hue(lp, k_swatches[i].hue, true);
            lp_changed(lp, true);
            return;
        }
    }
}

static void hue_slider_cb(lv_event_t *e)
{
    lp_ui_t *lp = (lp_ui_t *)lv_event_get_user_data(e);
    if (lp == NULL || lp->hue_slider == NULL) {
        return;
    }
    const lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_PRESSED) {
        lp_set_dragging(lp, true);
        return;
    }
    const int hue = (int)lv_slider_get_value(lp->hue_slider);
    if (code == LV_EVENT_VALUE_CHANGED) {
        lp_send_hue(lp, hue, false);
        lp_changed(lp, false);
    } else if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
        lp_set_dragging(lp, false);
        lp_send_hue(lp, hue, true);
        lp_changed(lp, true);
    }
}

static void fx_row_cb(lv_event_t *e)
{
    light_ui_t *light = room_light();
    const int row = (int)(intptr_t)lv_event_get_user_data(e);
    if (light == NULL || row < 0 || row >= FX_ROW_COUNT) {
        return;
    }
    light_fx_select(light, (fx_row_t)row, s_room.lp_group.tab == TAB_WHITE);
    light_refresh(light);
}

static void cycle_chip_cb(lv_event_t *e)
{
    light_ui_t *light = room_light();
    const int i = (int)(intptr_t)lv_event_get_user_data(e);
    if (light == NULL) {
        return;
    }
    if (!light_cycle_toggle(light, i)) {
        toast_show("Keep at least 2 colors in the cycle");
        return;
    }
    room_render(s_room.index);
}

/* Fade (tenths of a second) and mic sensitivity: local settings, no HA. The
 * dragging flag still keeps the slider out of the render sync. */
static void fx_slider_cb(lv_event_t *e)
{
    light_ui_t *light = room_light();
    lv_obj_t *slider = lv_event_get_current_target_obj(e);
    if (light == NULL || slider == NULL) {
        return;
    }
    const lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_PRESSED) {
        light->dragging = true;
        return;
    }
    const int value = (int)lv_slider_get_value(slider);
    if (slider == s_room.fade_slider) {
        light_set_cycle_fade(light, value * 100);
    } else {
        light_set_mic_sensitivity(light, value);
    }
    if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
        light->dragging = false;
    }
    room_render(s_room.index);
}

static void ha_mode_cb(lv_event_t *e)
{
    light_ui_t *light = room_light();
    const int mode = (int)(intptr_t)lv_event_get_user_data(e);
    if (light == NULL) {
        return;
    }
    light_script_start(light, mode == HA_SCRIPT_ANIMATE ? HA_SCRIPT_ANIMATE
                                                        : HA_SCRIPT_SCENE);
    light_refresh(light);
}

static void ha_stop_cb(lv_event_t *e)
{
    (void)e;
    light_ui_t *light = room_light();
    if (light == NULL) {
        return;
    }
    light_script_stop(light);
    light_refresh(light);
}

static void bulb_fx_cb(lv_event_t *e)
{
    light_ui_t *light = room_light();
    const int i = (int)(intptr_t)lv_event_get_user_data(e);
    if (light == NULL) {
        return;
    }
    const bool white = s_room.lp_group.tab == TAB_WHITE;
    if (i < 0) {
        light_bulb_effect(light, NULL, white);
    } else if (i < light->effect_count && i < HA_EFFECT_COUNT &&
               light->effects[i][0] != '\0') {
        light_bulb_effect(light, light->effects[i], white);
    }
    light_refresh(light);
}

/* Bulbs view: header tap selects the bulb the Light panel edits. */
static void bulb_select_cb(lv_event_t *e)
{
    const int sub_index = (int)(intptr_t)lv_event_get_user_data(e);
    sublight_t *sub = dash_sublight(sub_index);
    /* An unavailable bulb cannot be selected (its header is not clickable
     * either; this covers a tap that raced the render). */
    if (s_room.root == NULL || sub == NULL || sub_index == s_room.bulb_sel ||
        !sub->available) {
        return;
    }
    const int old = s_room.bulb_sel;
    s_room.bulb_sel = sub_index;
    s_room.lp_bulb.tab =
        pick_tab(sublight_supports_rgb(sub), sublight_supports_temp(sub),
                 sub->color_mode, sub->hue, sub->sat);
    room_render_bulb(old);
    room_render_bulb(sub_index);
}

static void bulb_power_cb(lv_event_t *e)
{
    const int sub_index = (int)(intptr_t)lv_event_get_user_data(e);
    sublight_t *sub = dash_sublight(sub_index);
    light_ui_t *light = room_light();
    if (sub == NULL || light == NULL) {
        return;
    }
    sublight_toggle_power(sub);
    room_render_bulb(sub_index);
    light_refresh(light);
}

static void bulb_slider_cb(lv_event_t *e)
{
    const int sub_index = (int)(intptr_t)lv_event_get_user_data(e);
    sublight_t *sub = dash_sublight(sub_index);
    lv_obj_t *slider = lv_event_get_current_target_obj(e);
    if (s_room.root == NULL || sub == NULL || slider == NULL) {
        return;
    }
    const lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_PRESSED) {
        sub->dragging = true;
        return;
    }
    const int pct = (int)lv_slider_get_value(slider);
    if (code == LV_EVENT_VALUE_CHANGED) {
        sublight_set_brightness_pct(sub, pct, false);
        room_render_bulb(sub_index);
    } else if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
        sub->dragging = false;
        sublight_set_brightness_pct(sub, pct, true);
        room_render_bulb(sub_index);
        light_ui_t *light = room_light();
        if (light != NULL) {
            light_refresh(light);
        }
    }
}

/* ------------------------------------------------------------------------- */
/* Build                                                                     */
/* ------------------------------------------------------------------------- */

static void header_build(lv_obj_t *root, int index)
{
    lv_obj_t *back = ui3_chip(root, back_cb, NULL);
    lv_obj_set_pos(back, 24, 16);
    lv_obj_set_size(back, 56, 56);
    lv_obj_set_style_pad_hor(back, 0, 0);
    text_label(back, LV_SYMBOL_LEFT, &lv_font_montserrat_20);

    s_room.orb = ui_theme_fixture_icon_create(root, index, 94, 20, 48);
    ui3_label(root, dash_room_name(index), &lv_font_montserrat_28, UI3_TEXT,
              156, 16);
    s_room.sub = ui3_label(root, dash_room_members(index),
                           &lv_font_montserrat_14, UI3_MUTED, 156, 52);

    lv_obj_t *right = ui3_plain(root, 480, 16, 520, 56);
    lv_obj_set_flex_flow(right, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(right, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(right, 14, 0);

    if (s_room.bulb_count > 0) {
        char text[24];
        snprintf(text, sizeof(text), "Bulbs (%d)", s_room.bulb_count);
        lv_obj_t *seg = seg_create(right, 56, 5);
        s_room.seg_group = seg_button(seg, 44, "Group", mode_cb,
                                      (void *)(intptr_t)MODE_GROUP);
        s_room.seg_bulbs = seg_button(seg, 44, text, mode_cb,
                                      (void *)(intptr_t)MODE_BULBS);
    }

    /* Power pill: 40 px circle with the symbol, then On / Off. */
    s_room.power = ui3_plain(right, 0, 0, LV_SIZE_CONTENT, 56);
    lv_obj_add_flag(s_room.power, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_style(s_room.power, &ui3_st_chip, 0);
    lv_obj_add_style(s_room.power, &ui3_st_pressed, LV_STATE_PRESSED);
    lv_obj_set_style_pad_left(s_room.power, 7, 0);
    lv_obj_set_style_pad_right(s_room.power, 24, 0);
    lv_obj_set_flex_flow(s_room.power, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(s_room.power, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(s_room.power, 10, 0);
    lv_obj_add_event_cb(s_room.power, power_cb, LV_EVENT_CLICKED, NULL);

    s_room.power_circle = ui3_plain(s_room.power, 0, 0, 40, 40);
    lv_obj_set_style_radius(s_room.power_circle, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(s_room.power_circle, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(s_room.power_circle,
                              lv_color_hex(UI3_SURFACE_3), 0);
    lv_obj_t *sym = text_label(s_room.power_circle, LV_SYMBOL_POWER,
                               &lv_font_montserrat_20);
    lv_obj_center(sym);
    s_room.power_text = text_label(s_room.power, "Off", &lv_font_montserrat_20);
}

static void brightness_build(lv_obj_t *root)
{
    s_room.col = ui3_panel(root, 24, BODY_Y, COL_W, BODY_H, COL_R);
    ui3_fill_create(&s_room.fill, s_room.col, COL_FILL_W, COL_FILL_H,
                    COL_FILL_R);
    s_room.bri_slider = ui3_level_slider(s_room.col, COL_FILL_W, COL_FILL_H);
    add_slider_events(s_room.bri_slider, bri_slider_cb, NULL);
    /* Labels are not clickable: touches reach the slider below them. */
    ui3_caps(s_room.col, "BRIGHTNESS", 20, 20);
    s_room.bri_pct =
        ui3_label(s_room.col, "Off", &lv_font_montserrat_48, UI3_DIM, 20, 42);
}

/* Six two-stop segments under a transparent slider (6.4), spanning the
 * knob's travel (KNOB_INSET .. KNOB_INSET + 6 * seg). The two end segments
 * are pills whose inner rounded corners hide under their neighbours;
 * gradient stops keep the hue mapping linear. Returns the slider's right
 * pad that matches the travel. */
static int rainbow_build(lv_obj_t *parent, int y, int w)
{
    const int r = SLIDER_H / 2;
    const int seg = (w - 2 * KNOB_INSET) / 6;
    const int x0 = KNOB_INSET;
    const int end_w = KNOB_INSET + seg + r;

    /* Segment 5 first: segment 4 is drawn over its left extension. */
    for (int pass = 0; pass < 6; pass++) {
        const int i = pass == 0 ? 5 : pass - 1;
        int x = x0 + i * seg;
        int sw = seg;
        int radius = 0;
        int main_stop = 0;
        int grad_stop = 255;
        if (i == 0) {
            x = 0;
            sw = end_w;
            radius = r;
            main_stop = 255 * KNOB_INSET / end_w;
            grad_stop = 255 * (KNOB_INSET + seg) / end_w;
        } else if (i == 5) {
            x = x0 + 5 * seg - r;
            sw = w - x;
            radius = r;
            main_stop = 255 * r / sw;
            grad_stop = 255 * (r + seg) / sw;
        }
        lv_obj_t *strip = ui3_plain(parent, x, y, sw, SLIDER_H);
        lv_obj_set_style_radius(strip, radius, 0);
        lv_obj_set_style_bg_opa(strip, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(strip, lv_color_hex(k_rainbow[i]), 0);
        lv_obj_set_style_bg_grad_color(strip, lv_color_hex(k_rainbow[i + 1]),
                                       0);
        lv_obj_set_style_bg_grad_dir(strip, LV_GRAD_DIR_HOR, 0);
        if (main_stop != 0) {
            lv_obj_set_style_bg_main_stop(strip, main_stop, 0);
        }
        if (grad_stop != 255) {
            lv_obj_set_style_bg_grad_stop(strip, grad_stop, 0);
        }
    }
    return w - KNOB_INSET - 6 * seg;
}

static void lp_build(lp_ui_t *lp, lv_obj_t *root, int x, int outer_w,
                     bool bulb, int index)
{
    const int w = outer_w - 2 - 2 * LP_PAD;
    lp->bulb = bulb;
    lp->w = w;
    lp->preset_sel = -1;
    lp->swatch_sel = -1;

    lp->panel = ui3_panel(root, x, BODY_Y, outer_w, BODY_H, 24);
    lv_obj_set_style_pad_all(lp->panel, LP_PAD, 0);

    ui3_caps(lp->panel, "LIGHT", 0, 0);
    lp->title = ui3_label(lp->panel,
                          bulb         ? ""
                          : index <= 1 ? "Whole group"
                                       : dash_room_name(index),
                          &lv_font_montserrat_20, UI3_TEXT, 0, 20);

    lp->tabs = seg_create(lp->panel, 52, 4);
    lv_obj_align(lp->tabs, LV_ALIGN_TOP_RIGHT, 0, 0);
    lp->tab_white = seg_button(lp->tabs, 42, "White", tab_cb, lp);
    lp->tab_color = seg_button(lp->tabs, 42, "Color", tab_cb, lp);

    /* White section (y 72). */
    lp->white_sec = section(lp->panel, 0, 72, w, 200);
    lv_obj_t *k_row =
        ui3_plain(lp->white_sec, 0, 0, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(k_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(k_row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_END,
                          LV_FLEX_ALIGN_END);
    lv_obj_set_style_pad_column(k_row, 8, 0);
    lp->k_value =
        ui3_label(k_row, "4000", &lv_font_montserrat_48, UI3_TEXT, 0, 0);
    lp->k_name = ui3_label(k_row, "K" BULLET "Neutral", &lv_font_montserrat_20,
                           UI3_MUTED, 0, 0);
    /* Lift the small text towards the large text's baseline. */
    lv_obj_set_style_pad_bottom(lp->k_name, 7, 0);

    lp->k_slider =
        hslider(lp->white_sec, 0, 146 - 72, w, 27, 65, kelvin_slider_cb, lp);
    lv_obj_set_style_bg_opa(lp->k_slider, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_bg_color(lp->k_slider, lv_color_hex(k_kelvin_track[0]),
                              LV_PART_MAIN);
    lv_obj_set_style_bg_grad_color(lp->k_slider,
                                   lv_color_hex(k_kelvin_track[1]),
                                   LV_PART_MAIN);
    lv_obj_set_style_bg_grad_dir(lp->k_slider, LV_GRAD_DIR_HOR, LV_PART_MAIN);
    lv_obj_set_style_pad_hor(lp->k_slider, KNOB_INSET, LV_PART_MAIN);

    lv_obj_t *presets = ui3_plain(lp->white_sec, 0, 200 - 72, w, 60);
    ui3_overflow(presets, UI3_RING_EXTENT);
    lv_obj_set_flex_flow(presets, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(presets, 10, 0);
    for (int i = 0; i < PRESET_COUNT; i++) {
        lv_obj_t *btn = ui3_button(presets, 0, 0, 10, 60, 16, NULL, NULL, NULL);
        lv_obj_set_flex_grow(btn, 1);
        lv_obj_set_flex_flow(btn, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_flex_align(btn, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER,
                              LV_FLEX_ALIGN_CENTER);
        text_label(btn, k_presets[i].name, &lv_font_montserrat_14);
        char text[16];
        snprintf(text, sizeof(text), "%d K", k_presets[i].kelvin);
        lv_obj_t *k = text_label(btn, text, &lv_font_montserrat_14);
        lv_obj_set_style_text_color(k, lv_color_hex(UI3_MUTED), 0);
        lv_obj_add_event_cb(btn, preset_cb, LV_EVENT_CLICKED, lp);
        lp->preset[i] = btn;
    }

    /* Color section (y 72). */
    lp->color_sec = section(lp->panel, 0, 72, w, 206);
    const int sw_w = (w - 3 * 12) / 4;
    for (int i = 0; i < SWATCH_COUNT; i++) {
        lv_obj_t *sw = ui3_plain(lp->color_sec, (i % 4) * (sw_w + 12),
                                 (i / 4) * 72, sw_w, 60);
        lv_obj_add_flag(sw, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_style_radius(sw, 16, 0);
        lv_obj_set_style_bg_opa(sw, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(
            sw, lv_color_hsv_to_rgb((uint16_t)k_swatches[i].hue, 100, 100), 0);
        lv_obj_set_style_outline_color(sw, lv_color_hex(UI3_TEXT), 0);
        lv_obj_set_style_outline_opa(sw, LV_OPA_COVER, 0);
        lv_obj_set_style_outline_pad(sw, 3, 0);
        lv_obj_set_style_outline_width(sw, 0, 0);
        lv_obj_add_event_cb(sw, swatch_cb, LV_EVENT_CLICKED, lp);
        lv_obj_t *check =
            ui3_label(sw, LV_SYMBOL_OK, &lv_font_montserrat_20, UI3_BG, 0, 0);
        lv_obj_center(check);
        lv_obj_add_flag(check, LV_OBJ_FLAG_HIDDEN);
        lp->swatch[i] = sw;
        lp->swatch_check[i] = check;
    }

    ui3_caps(lp->color_sec, "HUE", 0, 216 - 72);
    lp->hue_value = ui3_label(lp->color_sec, "", &lv_font_montserrat_14,
                              UI3_TEXT, 0, 216 - 72);
    lv_obj_set_width(lp->hue_value, w);
    lv_obj_set_style_text_align(lp->hue_value, LV_TEXT_ALIGN_RIGHT, 0);

    const int pad_right = rainbow_build(lp->color_sec, 242 - 72, w);
    lp->hue_slider =
        hslider(lp->color_sec, 0, 242 - 72, w, 0, 359, hue_slider_cb, lp);
    lv_obj_set_style_pad_left(lp->hue_slider, KNOB_INSET, LV_PART_MAIN);
    lv_obj_set_style_pad_right(lp->hue_slider, pad_right, LV_PART_MAIN);

    char note[48] = "";
    if (!bulb && (index == 0 || index == 1)) {
        snprintf(note, sizeof(note), "Applies to all %s.",
                 dash_room_members(index));
    } else if (!bulb) {
        snprintf(note, sizeof(note), "Applies to %s.", dash_room_name(index));
    }
    lp->note = ui3_label(lp->panel, note, &lv_font_montserrat_14, UI3_MUTED,
                         0, 0);
    wrap_label(lp->note, w);
    lv_obj_align(lp->note, LV_ALIGN_BOTTOM_LEFT, 0, 0);

    if (bulb) {
        /* Covers the whole panel (padding included) and swallows touches
         * while the selected bulb is unavailable; a plain 50 % fill, no
         * opacity layer. */
        lp->blocker =
            ui3_plain(lp->panel, -LP_PAD, -LP_PAD, outer_w - 2, BODY_H - 2);
        lv_obj_add_flag(lp->blocker, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_style_radius(lp->blocker, 24, 0);
        lv_obj_set_style_bg_color(lp->blocker, lv_color_hex(UI3_BG), 0);
        lv_obj_set_style_bg_opa(lp->blocker, LV_OPA_50, 0);
        lv_obj_add_flag(lp->blocker, LV_OBJ_FLAG_HIDDEN);
    }
}

static lv_obj_t *option_box(lv_obj_t *panel)
{
    lv_obj_t *box = section(panel, 4, 284, OPT_W, OPT_H);
    lv_obj_add_flag(box, LV_OBJ_FLAG_HIDDEN);
    return box;
}

/* FX sliders show a filled indicator, so the knob is not inset: callers
 * leave 16 px free at both ends for it. */
static lv_obj_t *fx_slider(lv_obj_t *parent, int x, int y, int w, int min,
                           int max)
{
    lv_obj_t *slider = hslider(parent, x, y, w, min, max, fx_slider_cb, NULL);
    lv_obj_set_style_bg_opa(slider, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_bg_color(slider, lv_color_hex(UI3_SURFACE_3),
                              LV_PART_MAIN);
    lv_obj_set_style_bg_opa(slider, LV_OPA_COVER, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(slider, lv_color_hex(UI3_TEXT),
                              LV_PART_INDICATOR);
    return slider;
}

static void effects_panel_build(lv_obj_t *root, int index)
{
    lv_obj_t *panel = ui3_panel(root, 624, BODY_Y, 376, BODY_H, 24);
    lv_obj_set_style_pad_all(panel, 16, 0);
    s_room.fx_panel = panel;
    ui3_caps(panel, "EFFECTS", 4, 0);

    for (int r = 0; r < FX_ROW_COUNT; r++) {
        lv_obj_t *row = ui3_plain(panel, 0, 28 + r * 48, FP_W, 44);
        lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_style_radius(row, 14, 0);
        lv_obj_set_style_bg_color(row, lv_color_hex(UI3_SURFACE_3), 0);
        lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0);
        lv_obj_add_style(row, &ui3_st_pressed, LV_STATE_PRESSED);
        lv_obj_add_event_cb(row, fx_row_cb, LV_EVENT_CLICKED,
                            (void *)(intptr_t)r);

        lv_obj_t *ring = ui3_plain(row, 12, 12, 20, 20);
        lv_obj_set_style_radius(ring, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_border_width(ring, 2, 0);
        lv_obj_set_style_border_opa(ring, LV_OPA_COVER, 0);
        lv_obj_set_style_border_color(ring, lv_color_hex(UI3_RING), 0);
        lv_obj_t *dot = ui3_dot(ring, 4, 4, 8, UI3_TEXT);
        lv_obj_add_flag(dot, LV_OBJ_FLAG_HIDDEN);

        ui3_label(row, k_fx_rows[r].name, &lv_font_montserrat_20, UI3_TEXT,
                  44, 3);
        dot_label(ui3_label(row, k_fx_rows[r].desc, &lv_font_montserrat_14,
                            UI3_MUTED, 44, 25),
                  FP_W - 56);

        s_room.row[r] = row;
        s_room.row_ring[r] = ring;
        s_room.row_dot[r] = dot;
    }

    lv_obj_t *divider = ui3_plain(panel, 0, 272, FP_W, 1);
    lv_obj_set_style_bg_opa(divider, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(divider, lv_color_hex(UI3_BORDER), 0);

    char text[64];

    /* off */
    lv_obj_t *box = option_box(panel);
    s_room.opt[FX_ROW_OFF] = box;
    if (index == 0 || index == 1) {
        snprintf(text, sizeof(text), "Pick an effect. It runs on all %s.",
                 dash_room_members(index));
    } else {
        snprintf(text, sizeof(text), "Pick an effect. It runs on %s.",
                 dash_room_name(index));
    }
    wrap_label(ui3_label(box, text, &lv_font_montserrat_14, UI3_MUTED, 0, 0),
               OPT_W);

    /* cycle */
    box = option_box(panel);
    s_room.opt[FX_ROW_CYCLE] = box;
    s_room.cycle_caps = ui3_caps(box, "", 0, 0);
    for (int i = 0; i < CARD_QUICK_COLORS; i++) {
        lv_obj_t *chip =
            ui3_plain(box, (i % 4) * 86, 24 + (i / 4) * 52, 78, 44);
        lv_obj_add_flag(chip, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_style_radius(chip, 14, 0);
        lv_obj_set_style_bg_opa(chip, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(chip,
                                  lv_color_hex(rgb_hex(dash_cycle_rgb(i))), 0);
        lv_obj_set_style_outline_color(chip, lv_color_hex(UI3_TEXT), 0);
        lv_obj_set_style_outline_opa(chip, LV_OPA_COVER, 0);
        lv_obj_set_style_outline_pad(chip, 2, 0);
        lv_obj_set_style_outline_width(chip, 0, 0);
        lv_obj_set_style_opa(chip, CHIP_DIM_OPA, 0);
        lv_obj_add_event_cb(chip, cycle_chip_cb, LV_EVENT_CLICKED,
                            (void *)(intptr_t)i);
        lv_obj_t *check =
            ui3_label(chip, LV_SYMBOL_OK, &lv_font_montserrat_20, UI3_BG, 0, 0);
        lv_obj_center(check);
        lv_obj_add_flag(check, LV_OBJ_FLAG_HIDDEN);
        s_room.cycle_chip[i] = chip;
        s_room.cycle_check[i] = check;
    }
    s_room.fade_label = ui3_label(box, "", &lv_font_montserrat_14, UI3_TEXT,
                                  0, 128 + 9);
    lv_obj_set_width(s_room.fade_label, 84);
    s_room.fade_slider =
        fx_slider(box, 100, 128, OPT_W - 100 - 16, CYCLE_FADE_MS_MIN / 100,
                  CYCLE_FADE_MS_MAX / 100);

    /* mic */
    box = option_box(panel);
    s_room.opt[FX_ROW_MIC] = box;
    ui3_caps(box, "SENSITIVITY", 0, 0);
    s_room.mic_value =
        ui3_label(box, "", &lv_font_montserrat_14, UI3_TEXT, 0, 0);
    lv_obj_set_width(s_room.mic_value, OPT_W);
    lv_obj_set_style_text_align(s_room.mic_value, LV_TEXT_ALIGN_RIGHT, 0);
    s_room.mic_slider = fx_slider(box, 16, 28, OPT_W - 32, MIC_SENSITIVITY_MIN,
                                  MIC_SENSITIVITY_MAX);
    wrap_label(ui3_label(box,
                         "A quiet room holds the color. Each beat steps to "
                         "the next cycle color.",
                         &lv_font_montserrat_14, UI3_MUTED, 0, 80),
               OPT_W);

    /* ha */
    box = option_box(panel);
    s_room.opt[FX_ROW_HA] = box;
    s_room.ha_btn[0] = ui3_button(box, 0, 0, 163, 52, 16, "Scene",
                                  &lv_font_montserrat_20, NULL);
    s_room.ha_btn[1] = ui3_button(box, 173, 0, 163, 52, 16, "Animate",
                                  &lv_font_montserrat_20, NULL);
    lv_obj_add_event_cb(s_room.ha_btn[0], ha_mode_cb, LV_EVENT_CLICKED,
                        (void *)(intptr_t)HA_SCRIPT_SCENE);
    lv_obj_add_event_cb(s_room.ha_btn[1], ha_mode_cb, LV_EVENT_CLICKED,
                        (void *)(intptr_t)HA_SCRIPT_ANIMATE);
    s_room.ha_status =
        ui3_label(box, "", &lv_font_montserrat_14, UI3_MUTED, 0, 64);
    wrap_label(s_room.ha_status, OPT_W);
    s_room.ha_stop = ui3_button(box, 0, 112, 120, 48, 16, "Stop",
                                &lv_font_montserrat_20, NULL);
    lv_obj_add_event_cb(s_room.ha_stop, ha_stop_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_add_flag(s_room.ha_stop, LV_OBJ_FLAG_HIDDEN);

    /* bulb */
    box = option_box(panel);
    s_room.opt[FX_ROW_BULB] = box;
    for (int i = 0; i < HA_EFFECT_COUNT; i++) {
        lv_obj_t *label = NULL;
        lv_obj_t *btn =
            ui3_button(box, (i % 2) * 172, (i / 2) * 60, 164, 52, 16, "",
                       &lv_font_montserrat_14, &label);
        dot_label(label, 148);
        lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_center(label);
        lv_obj_add_event_cb(btn, bulb_fx_cb, LV_EVENT_CLICKED,
                            (void *)(intptr_t)i);
        lv_obj_add_flag(btn, LV_OBJ_FLAG_HIDDEN);
        s_room.fx_btn[i] = btn;
        s_room.fx_btn_label[i] = label;
    }
    s_room.fx_btn_sel = -1;
    s_room.fx_none = ui3_button(box, 0, 120, OPT_W, 44, 16, "None",
                                &lv_font_montserrat_14, NULL);
    lv_obj_add_event_cb(s_room.fx_none, bulb_fx_cb, LV_EVENT_CLICKED,
                        (void *)(intptr_t)-1);
    lv_obj_add_flag(s_room.fx_none, LV_OBJ_FLAG_HIDDEN);
}

/* One bulb tile (6.3): the home tile pattern, smaller. */
static void bulb_tile_build(bulb_tile_t *t, lv_obj_t *parent, int w,
                            int sub_index)
{
    void *ud = (void *)(intptr_t)sub_index;
    const int fill_w = w - 2;

    t->tile = ui3_panel(parent, 0, 0, w, BODY_H, 24);
    ui3_fill_create(&t->fill, t->tile, fill_w, BODY_H - 2, BULB_FILL_R);
    t->slider = ui3_level_slider(t->tile, fill_w, BODY_H - 2);
    add_slider_events(t->slider, bulb_slider_cb, ud);

    /* Header: tap selects the bulb. Its children are not clickable. */
    t->header = ui3_plain(t->tile, 0, 0, fill_w, BULB_HEADER_H);
    lv_obj_add_flag(t->header, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(t->header, bulb_select_cb, LV_EVENT_CLICKED, ud);
    t->name = ui3_label(t->header, dash_sublight_name(sub_index),
                        &lv_font_montserrat_20, UI3_DIM, 16, 80);
    dot_label(t->name, fill_w - 32);
    t->state = ui3_label(t->header, "", &lv_font_montserrat_14, UI3_MUTED, 16,
                         106);
    dot_label(t->state, fill_w - 32);

    t->power = ui3_button(t->tile, 16, 16, 52, 52, LV_RADIUS_CIRCLE,
                          LV_SYMBOL_POWER, &lv_font_montserrat_20,
                          &t->power_label);
    lv_obj_add_event_cb(t->power, bulb_power_cb, LV_EVENT_CLICKED, ud);

    t->percent =
        ui3_label(t->tile, "Off", &lv_font_montserrat_28, UI3_DIM, 0, 0);
    lv_obj_align(t->percent, LV_ALIGN_BOTTOM_LEFT, 16, -12);
}

static void bulbs_build(lv_obj_t *root)
{
    const int count = s_room.bulb_count;
    const int w = (BULBS_W - BULBS_GAP * (count - 1)) / count;

    s_room.bulbs = ui3_plain(root, BULBS_X, BODY_Y, BULBS_W, BODY_H);
    /* The selected tile's ring reaches 4 px outside the container. */
    ui3_overflow(s_room.bulbs, UI3_RING_EXTENT);
    lv_obj_set_flex_flow(s_room.bulbs, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(s_room.bulbs, BULBS_GAP, 0);
    for (int i = 0; i < count; i++) {
        bulb_tile_build(&s_room.bulb[i], s_room.bulbs, w,
                        s_room.bulb_first + i);
    }
}

/* Objects in a tree, for the build-time log line. */
static uint32_t obj_count(lv_obj_t *obj)
{
    uint32_t n = 1;
    const uint32_t children = lv_obj_get_child_count(obj);
    for (uint32_t i = 0; i < children; i++) {
        n += obj_count(lv_obj_get_child(obj, (int32_t)i));
    }
    return n;
}

void room_build(lv_obj_t *root, int index)
{
    if (root == NULL || index < 0 || index >= HA_LIGHT_COUNT) {
        return;
    }
    const int64_t t0 = esp_timer_get_time();
    ui_theme_v3_init();
    styles_init();
    memset(&s_room, 0, sizeof(s_room));
    s_room.index = index;
    s_room.mode = MODE_GROUP;
    s_room.bulb_first = dash_room_bulb_first(index);
    s_room.bulb_count = clampi(dash_room_bulb_count(index), 0, BULB_MAX);
    s_room.bulb_sel = s_room.bulb_first;

    const light_ui_t *light = dash_light(index);
    s_room.lp_group.tab =
        pick_tab(light_supports_rgb(light), light_supports_temp(light),
                 light->color_mode, light->hue, light->sat);

    header_build(root, index);
    brightness_build(root);
    lp_build(&s_room.lp_group, root, LP_GROUP_X, LP_GROUP_W, false, index);
    effects_panel_build(root, index);
    /* The Bulbs view waits for the first Bulbs tap (bulbs_view_ensure). */

    /* Offline: dims the body and swallows its touches; Back still works. */
    s_room.blocker = ui3_plain(root, 0, 80, BSP_LCD_H_RES, 520);
    lv_obj_add_flag(s_room.blocker, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_bg_color(s_room.blocker, lv_color_hex(UI3_BG), 0);
    lv_obj_set_style_bg_opa(s_room.blocker, LV_OPA_50, 0);
    lv_obj_add_flag(s_room.blocker, LV_OBJ_FLAG_HIDDEN);

    s_room.root = root;
    mode_apply();
    room_render(index);
    ESP_LOGI(TAG, "room %d built in %d ms (%u objects)", index,
             (int)((esp_timer_get_time() - t0 + 500) / 1000),
             (unsigned)obj_count(root));
}

/* The Bulbs view (6.3), built once per open on the first Bulbs tap; later
 * taps only show it again. */
static void bulbs_view_ensure(void)
{
    if (s_room.root == NULL || s_room.bulb_count == 0 ||
        s_room.bulbs != NULL) {
        return;
    }
    const int64_t t0 = esp_timer_get_time();

    /* Start on the first bulb that can be edited. */
    for (int i = 0; i < s_room.bulb_count; i++) {
        const sublight_t *sub = dash_sublight(s_room.bulb_first + i);
        if (sub != NULL && sub->available) {
            s_room.bulb_sel = s_room.bulb_first + i;
            break;
        }
    }
    const sublight_t *sub = dash_sublight(s_room.bulb_sel);
    s_room.lp_bulb.tab =
        pick_tab(sublight_supports_rgb(sub), sublight_supports_temp(sub),
                 sub->color_mode, sub->hue, sub->sat);
    bulbs_build(s_room.root);
    lp_build(&s_room.lp_bulb, s_room.root, LP_BULB_X, LP_BULB_W, true,
             s_room.index);
    /* The offline blocker stays above everything in the body. */
    lv_obj_move_foreground(s_room.blocker);
    for (int i = 0; i < s_room.bulb_count; i++) {
        room_render_bulb(s_room.bulb_first + i);
    }
    ESP_LOGI(TAG, "room %d bulbs view built in %d ms (%u objects)",
             s_room.index, (int)((esp_timer_get_time() - t0 + 500) / 1000),
             (unsigned)obj_count(s_room.root));
}

void room_reset(void)
{
    memset(&s_room, 0, sizeof(s_room));
}

/* ------------------------------------------------------------------------- */
/* Render: Light panel                                                       */
/* ------------------------------------------------------------------------- */

static void lp_render_white(lp_ui_t *lp, const lp_view_t *v)
{
    char text[24];
    snprintf(text, sizeof(text), "%d", v->kelvin);
    label_set_if_changed(lp->k_value, text);
    snprintf(text, sizeof(text), "K" BULLET "%s", kelvin_name(v->kelvin));
    label_set_if_changed(lp->k_name, text);

    const int lo = (v->kmin + 99) / 100;
    const int hi = v->kmax / 100 > lo ? v->kmax / 100 : lo + 1;
    if (lv_slider_get_min_value(lp->k_slider) != lo ||
        lv_slider_get_max_value(lp->k_slider) != hi) {
        lv_slider_set_range(lp->k_slider, lo, hi);
    }
    if (!v->dragging) {
        slider_sync(lp->k_slider, clampi(v->kelvin / 100, lo, hi));
    }

    int sel = -1;
    for (int i = 0; i < PRESET_COUNT && sel < 0; i++) {
        if (round100(clampi(k_presets[i].kelvin, v->kmin, v->kmax)) ==
            v->kelvin) {
            sel = i;
        }
    }
    if (sel != lp->preset_sel) {
        if (lp->preset_sel >= 0) {
            ui3_set_selected(lp->preset[lp->preset_sel], false);
        }
        if (sel >= 0) {
            ui3_set_selected(lp->preset[sel], true);
        }
        lp->preset_sel = sel;
    }
}

static void lp_render_color(lp_ui_t *lp, const lp_view_t *v)
{
    const int near = nearest_swatch(v->hue);
    const int sel =
        hue_distance(v->hue, k_swatches[near].hue) <= 5 ? near : -1;
    if (sel != lp->swatch_sel) {
        if (lp->swatch_sel >= 0) {
            set_outline_width(lp->swatch[lp->swatch_sel], 0);
            ui3_show(lp->swatch_check[lp->swatch_sel], false);
        }
        if (sel >= 0) {
            set_outline_width(lp->swatch[sel], 3);
            ui3_show(lp->swatch_check[sel], true);
        }
        lp->swatch_sel = sel;
    }

    char text[32];
    snprintf(text, sizeof(text), "%s" BULLET "%d" DEGREE,
             k_swatches[near].name, v->hue);
    label_set_if_changed(lp->hue_value, text);
    if (!v->dragging) {
        slider_sync(lp->hue_slider, v->hue);
    }
}

static void lp_render(lp_ui_t *lp)
{
    lp_target_t t;
    if (lp->panel == NULL || !lp_target(lp, &t)) {
        return;
    }
    /* Capabilities can arrive after the screen opened: keep a usable tab. */
    if ((lp->tab == TAB_WHITE && !t.temp_ok) ||
        (lp->tab == TAB_COLOR && !t.rgb_ok) || lp->tab == TAB_NONE) {
        lp->tab = pick_tab(t.rgb_ok, t.temp_ok, t.color_mode, t.hue, t.sat);
    }

    lp_view_t v;
    memset(&v, 0, sizeof(v));
    v.available = t.available;
    v.rgb_ok = t.rgb_ok;
    v.temp_ok = t.temp_ok;
    v.dragging = t.dragging;
    v.tab = lp->tab;
    v.target = (int8_t)(lp->bulb ? s_room.bulb_sel : -1);
    v.kmin = (uint16_t)t.kmin;
    v.kmax = (uint16_t)t.kmax;
    v.kelvin = (uint16_t)round100(clampi(t.kelvin, t.kmin, t.kmax));
    v.hue = (uint16_t)clampi(t.hue, 0, 359);
    if (lp->view_valid && memcmp(&v, &lp->view, sizeof(v)) == 0) {
        return;
    }

    /* The FX engine moves the group's hue on every send: a hue-only change
     * during FX repaints at most every FX_RENDER_MIN_MS. */
    const uint32_t now = lv_tick_get();
    if (lp->view_valid && t.local_fx &&
        (uint32_t)(now - lp->last_render_ms) < FX_RENDER_MIN_MS) {
        lp_view_t same = v;
        same.hue = lp->view.hue;
        if (memcmp(&same, &lp->view, sizeof(same)) == 0) {
            return;
        }
    }

    const bool first = !lp->view_valid;
    const lp_view_t old = lp->view;
    lp->view = v;
    lp->view_valid = true;
    lp->last_render_ms = now;

    if (lp->bulb && (first || old.target != v.target ||
                     old.available != v.available)) {
        const char *name = dash_sublight_name(v.target);
        char note[64];
        if (v.available) {
            snprintf(note, sizeof(note),
                     "Only %s. Effects run on the whole group.", name);
        } else {
            snprintf(note, sizeof(note), "%s is unavailable.", name);
        }
        label_set_if_changed(lp->title, name);
        label_set_if_changed(lp->note, note);
        /* (c) Like the bulb tile: no input while the bulb is unavailable. */
        ui3_show(lp->blocker, !v.available);
    }

    if (first || old.rgb_ok != v.rgb_ok || old.temp_ok != v.temp_ok ||
        old.tab != v.tab) {
        ui3_show(lp->tabs, v.rgb_ok || v.temp_ok);
        ui3_show(lp->tab_white, v.temp_ok);
        ui3_show(lp->tab_color, v.rgb_ok);
        seg_select(lp->tab_white, v.tab == TAB_WHITE);
        seg_select(lp->tab_color, v.tab == TAB_COLOR);
        ui3_show(lp->white_sec, v.tab == TAB_WHITE);
        ui3_show(lp->color_sec, v.tab == TAB_COLOR);
    }

    if (v.tab == TAB_WHITE) {
        lp_render_white(lp, &v);
    } else if (v.tab == TAB_COLOR) {
        lp_render_color(lp, &v);
    }
}

/* ------------------------------------------------------------------------- */
/* Render: group view                                                        */
/* ------------------------------------------------------------------------- */

static void view_build(const light_ui_t *light, room_view_t *v)
{
    memset(v, 0, sizeof(*v));
    v->online = ha_client_state() != HA_OFFLINE;
    v->on = light->on;
    /* A drag send is pending too (F4), but "Sending..." only shows once
     * the finger is up. */
    v->pending = light->pending && !light->dragging;
    v->dragging = light->dragging;
    v->rgb_ok = light_supports_rgb(light);
    v->script_ok = light->script_available;
    v->script_running = light->script_running;
    v->script_mode = (uint8_t)light->script_mode;
    v->bulb_active = light_bulb_effect_active(light);
    v->local_fx = light->local_fx != LOCAL_FX_NONE;
    if (light->on) {
        v->pct = (uint8_t)pct_of(light->brightness);
    }
    v->fx_row = (uint8_t)light_fx_row(light);
    v->cycle_mask = light->cycle_mask;
    v->mic_sens = (uint8_t)clampi(light->mic_sensitivity, MIC_SENSITIVITY_MIN,
                                  MIC_SENSITIVITY_MAX);
    v->effect_count = (uint8_t)clampi(light->effect_count, 0, HA_EFFECT_COUNT);
    v->fade_ms = (uint16_t)clampi(light->cycle_fade_ms, CYCLE_FADE_MS_MIN,
                                  CYCLE_FADE_MS_MAX);
    uint8_t rgb[3];
    light_active_rgb(light, rgb);
    v->rgb = rgb_hex(rgb);
    if (v->bulb_active) {
        strlcpy(v->effect, light->effect, sizeof(v->effect));
    }
    for (int i = 0; i < v->effect_count; i++) {
        strlcpy(v->effects[i], light->effects[i], sizeof(v->effects[i]));
    }
}

static bool room_motion_on(void)
{
    return ui3_motion_on() && s_room.root != NULL;
}

/* Any effect drives the room's colour (R7): no colour/level tweens. */
static bool room_fx_drives(const room_view_t *v)
{
    return v->local_fx || v->script_running || v->bulb_active;
}

/* Pending orb pulse and the running effect's live dot (14.3). The room
 * header has no effect name, so the dot is the selected Effects row's
 * radio dot. At most 2 loops on this screen. */
static void room_loops(void)
{
    if (!s_room.view_valid) {
        return;
    }
    const room_view_t *v = &s_room.view;
    const bool motion = room_motion_on();
    ui_theme_fixture_icon_pulse(s_room.orb, motion && v->pending);
    const bool group = s_room.mode == MODE_GROUP;
    for (int r = 0; r < FX_ROW_COUNT; r++) {
        if (motion && group && v->online && r == v->fx_row &&
            r != FX_ROW_OFF) {
            ui3_pulse_start(s_room.row_dot[r], LV_OPA_40, LV_OPA_COVER,
                            FX_DOT_PULSE_MS, 0);
        } else {
            ui3_pulse_stop(s_room.row_dot[r], LV_OPA_COVER);
        }
    }
}

static void orb_paint(void)
{
    const uint32_t rgb = s_room.orb_tw.rgb;
    const uint8_t c[3] = {(uint8_t)(rgb >> 16), (uint8_t)(rgb >> 8),
                          (uint8_t)rgb};
    ui_theme_fixture_icon_set(s_room.orb, s_room.view.on, c);
}

static void orb_tween_cb(void *var, int32_t v)
{
    if (var == NULL || var != s_room.orb || !s_room.view_valid) {
        return;
    }
    ui3_tween_step(&s_room.orb_tw, v);
    orb_paint();
}

/* The pill's own background and border (bg_color on the pill makes no
 * layer); its knob and text are styled in render_header. */
static void pill_paint(void)
{
    const uint32_t bg = s_room.pill_tw.rgb;
    ui3_set_bg(s_room.power, bg);
    ui3_set_border_color(s_room.power, s_room.view.on ? bg : UI3_BORDER);
}

static void pill_tween_cb(void *var, int32_t v)
{
    if (var == NULL || var != s_room.power || !s_room.view_valid) {
        return;
    }
    ui3_tween_step(&s_room.pill_tw, v);
    pill_paint();
}

static void render_header(const room_view_t *v, const room_view_t *old,
                          bool first)
{
    char text[48];
    if (!v->online) {
        snprintf(text, sizeof(text), "Unavailable");
    } else if (v->pending) {
        snprintf(text, sizeof(text), "Sending...");
    } else if (v->on) {
        snprintf(text, sizeof(text), "%s" BULLET "%d%%",
                 dash_room_members(s_room.index), v->pct);
    } else {
        snprintf(text, sizeof(text), "%s" BULLET "Off",
                 dash_room_members(s_room.index));
    }
    label_set_if_changed(s_room.sub, text);

    if (first || old->online != v->online || old->local_fx != v->local_fx) {
        /* Offline, the pill still turns the room off while a firmware FX
         * runs: stopping it needs no HA (the blocker covers the body). */
        const bool power_ok = v->online || v->local_fx;
        ui3_set_opa(s_room.power, power_ok ? LV_OPA_COVER : LV_OPA_50);
        ui3_set_clickable(s_room.power, power_ok);
        ui3_show(s_room.blocker, !v->online);
    }

    if (first || old->on != v->on || old->rgb != v->rgb) {
        /* 14.3: the orb and the pill crossfade (a firmware FX driving the
         * colour, a drag and motion off are instant); on/off restyles the
         * orb at once while the pill fades and its knob slides in. */
        const bool motion = !first && room_motion_on() && !v->dragging &&
                            !room_fx_drives(v);
        const bool power_change = !first && old->on != v->on;
        if (motion && !power_change) {
            ui3_tween_to(&s_room.orb_tw, s_room.orb, orb_tween_cb, 0, v->rgb,
                         COLOR_MS);
        } else {
            ui3_tween_jump(&s_room.orb_tw, s_room.orb, orb_tween_cb, 0,
                           v->rgb);
            orb_paint();
        }
        const uint32_t pill_bg = v->on ? v->rgb : UI3_SURFACE_2;
        if (motion) {
            ui3_tween_to(&s_room.pill_tw, s_room.power, pill_tween_cb, 0,
                         pill_bg, power_change ? POWER_MS : COLOR_MS);
        } else {
            ui3_tween_jump(&s_room.pill_tw, s_room.power, pill_tween_cb, 0,
                           pill_bg);
            pill_paint();
        }
        ui3_set_text_color(s_room.power, v->on ? UI3_BG : UI3_TEXT);
        ui3_set_bg(s_room.power_circle, v->on ? UI3_BG : UI3_SURFACE_3);
        ui3_set_bg_opa(s_room.power_circle,
                       v->on ? POWER_CIRCLE_OPA : LV_OPA_COVER);
        if (motion && power_change) {
            ui3_nudge_x(s_room.power_circle, v->on ? -KNOB_NUDGE : KNOB_NUDGE,
                        POWER_MS);
        }
    }
    if (first || old->on != v->on) {
        label_set_if_changed(s_room.power_text, v->on ? "On" : "Off");
    }
}

/* Percent for a tweened level: "Off" once a fade-out reaches 0. */
static void level_text(char *out, size_t size, int lvl, bool on)
{
    const int pct = (lvl + 5) / 10;
    if (on) {
        snprintf(out, size, "%d%%", pct < 1 ? 1 : pct);
    } else if (pct > 0) {
        snprintf(out, size, "%d%%", pct);
    } else {
        snprintf(out, size, "Off");
    }
}

static void col_paint(void)
{
    const uint32_t rgb = s_room.col_tw.rgb;
    ui3_fill_set(&s_room.fill, s_room.col_tw.lvl * COL_FILL_H / 1000,
                 ui3_mix(rgb, UI3_SURFACE, 30), rgb);
    char text[16];
    level_text(text, sizeof(text), s_room.col_tw.lvl, s_room.view.on);
    label_set_if_changed(s_room.bri_pct, text);
}

static void col_tween_cb(void *var, int32_t v)
{
    if (var == NULL || var != s_room.col || !s_room.view_valid) {
        return;
    }
    ui3_tween_step(&s_room.col_tw, v);
    col_paint();
}

static void render_brightness(const room_view_t *v, const room_view_t *old,
                              bool first)
{
    if (first || old->on != v->on) {
        ui3_set_text_color(s_room.bri_pct, v->on ? UI3_TEXT : UI3_DIM);
    }

    /* 14.3 as the home tile: tween unless dragging (R5), an effect drives
     * the colour (R7), first paint, motion off or the Bulbs view is up (the
     * column is hidden then). */
    const int to_lvl = v->on ? v->pct * 10 : 0;
    const bool tween = !first && !v->dragging && !room_fx_drives(v) &&
                       s_room.mode == MODE_GROUP && room_motion_on();
    if (!tween) {
        ui3_tween_jump(&s_room.col_tw, s_room.col, col_tween_cb, to_lvl,
                       v->rgb);
        col_paint();
    } else if (to_lvl != s_room.col_tw.to_lvl ||
               v->rgb != s_room.col_tw.to_rgb) {
        ui3_tween_to(&s_room.col_tw, s_room.col, col_tween_cb, to_lvl, v->rgb,
                     v->rgb != s_room.col_tw.to_rgb ? COLOR_MS : LEVEL_MS);
    }

    if (!v->dragging) {
        slider_sync(s_room.bri_slider, v->on ? v->pct : 0);
    }
}

static bool row_visible(const room_view_t *v, int r)
{
    if (r == v->fx_row) {
        return true;
    }
    switch (r) {
    case FX_ROW_CYCLE:
    case FX_ROW_MIC:
        return v->rgb_ok;
    case FX_ROW_HA:
        return v->script_ok;
    case FX_ROW_BULB:
        return v->effect_count > 0;
    default:
        return true;
    }
}

static void render_effects(const room_view_t *v, const room_view_t *old,
                           bool first)
{
    if (first || old->fx_row != v->fx_row || old->rgb_ok != v->rgb_ok ||
        old->script_ok != v->script_ok ||
        (old->effect_count > 0) != (v->effect_count > 0)) {
        int y = 28;
        for (int r = 0; r < FX_ROW_COUNT; r++) {
            const bool visible = row_visible(v, r);
            ui3_show(s_room.row[r], visible);
            if (visible) {
                if (lv_obj_get_y_aligned(s_room.row[r]) != y) {
                    lv_obj_set_y(s_room.row[r], y);
                }
                y += 48;
            }
            const bool sel = r == v->fx_row;
            ui3_set_bg_opa(s_room.row[r], sel ? LV_OPA_COVER : LV_OPA_TRANSP);
            ui3_set_border_color(s_room.row_ring[r], sel ? UI3_TEXT : UI3_RING);
            ui3_show(s_room.row_dot[r], sel);
            ui3_show(s_room.opt[r], sel);
        }
    }

    char text[64];
    switch (v->fx_row) {
    case FX_ROW_CYCLE:
        snprintf(text, sizeof(text), "COLORS IN THE CYCLE" BULLET "%d",
                 cycle_mask_count(v->cycle_mask));
        label_set_if_changed(s_room.cycle_caps, text);
        if (first || old->cycle_mask != v->cycle_mask ||
            old->fx_row != v->fx_row) {
            for (int i = 0; i < CARD_QUICK_COLORS; i++) {
                const bool sel = (v->cycle_mask & (1u << i)) != 0;
                ui3_set_opa(s_room.cycle_chip[i],
                            sel ? LV_OPA_COVER : CHIP_DIM_OPA);
                set_outline_width(s_room.cycle_chip[i], sel ? 2 : 0);
                ui3_show(s_room.cycle_check[i], sel);
            }
        }
        snprintf(text, sizeof(text), "Fade %d.%d s", v->fade_ms / 1000,
                 (v->fade_ms % 1000) / 100);
        label_set_if_changed(s_room.fade_label, text);
        if (!v->dragging) {
            slider_sync(s_room.fade_slider, v->fade_ms / 100);
        }
        set_indicator_bg(s_room.fade_slider, v->rgb);
        break;
    case FX_ROW_MIC:
        snprintf(text, sizeof(text), "%d%%", v->mic_sens);
        label_set_if_changed(s_room.mic_value, text);
        if (!v->dragging) {
            slider_sync(s_room.mic_slider, v->mic_sens);
        }
        set_indicator_bg(s_room.mic_slider, v->rgb);
        break;
    case FX_ROW_HA:
        for (int m = 0; m < 2; m++) {
            const bool running = v->script_running && v->script_mode == m;
            ui3_set_bg(s_room.ha_btn[m], running ? UI3_TEXT : UI3_SURFACE_2);
            ui3_set_text_color(s_room.ha_btn[m], running ? UI3_BG : UI3_TEXT);
            /* The running mode is not clickable: nothing to start. */
            ui3_set_clickable(s_room.ha_btn[m], !running);
        }
        if (v->script_running) {
            snprintf(text, sizeof(text), "Running %s FX in Home Assistant.",
                     dash_room_name(s_room.index));
        } else {
            snprintf(text, sizeof(text),
                     "Starts the %s FX script in Home Assistant.",
                     dash_room_name(s_room.index));
        }
        label_set_if_changed(s_room.ha_status, text);
        ui3_show(s_room.ha_stop, v->script_running);
        break;
    case FX_ROW_BULB: {
        int sel = -1;
        for (int i = 0; i < HA_EFFECT_COUNT; i++) {
            const bool shown = i < v->effect_count && v->effects[i][0] != '\0';
            ui3_show(s_room.fx_btn[i], shown);
            if (shown) {
                label_set_if_changed(s_room.fx_btn_label[i], v->effects[i]);
                if (sel < 0 && v->bulb_active &&
                    strcmp(v->effects[i], v->effect) == 0) {
                    sel = i;
                }
            }
        }
        if (sel != s_room.fx_btn_sel) {
            if (s_room.fx_btn_sel >= 0) {
                ui3_set_selected(s_room.fx_btn[s_room.fx_btn_sel], false);
            }
            if (sel >= 0) {
                ui3_set_selected(s_room.fx_btn[sel], true);
            }
            s_room.fx_btn_sel = sel;
        }
        ui3_show(s_room.fx_none, v->bulb_active);
        break;
    }
    default:
        break;
    }
}

void room_render(int index)
{
    if (s_room.root == NULL || index != s_room.index || dash_ui_paused()) {
        return;
    }
    const light_ui_t *light = dash_light(index);
    if (light == NULL) {
        return;
    }
    lp_render(&s_room.lp_group);

    room_view_t v;
    view_build(light, &v);
    if (s_room.view_valid && memcmp(&v, &s_room.view, sizeof(v)) == 0) {
        return;
    }

    const uint32_t now = lv_tick_get();
    if (s_room.view_valid && light->local_fx != LOCAL_FX_NONE &&
        (uint32_t)(now - s_room.last_render_ms) < FX_RENDER_MIN_MS) {
        room_view_t same = v;
        same.rgb = s_room.view.rgb;
        if (memcmp(&same, &s_room.view, sizeof(same)) == 0) {
            return; /* colour-only change during FX: wait for the next send */
        }
    }

    const bool first = !s_room.view_valid;
    const room_view_t old = s_room.view;
    s_room.view = v;
    s_room.view_valid = true;
    s_room.last_render_ms = now;

    render_header(&v, &old, first);
    render_brightness(&v, &old, first);
    render_effects(&v, &old, first);
    if (first || old.pending != v.pending || old.fx_row != v.fx_row ||
        old.online != v.online) {
        room_loops();
    }
}

void room_motion_refresh(void)
{
    if (s_room.root == NULL || !s_room.view_valid) {
        return;
    }
    if (!room_motion_on()) {
        /* Motion off mid-tween: land on the targets now. */
        ui3_tween_jump(&s_room.col_tw, s_room.col, col_tween_cb,
                       s_room.col_tw.to_lvl, s_room.col_tw.to_rgb);
        col_paint();
        ui3_tween_jump(&s_room.orb_tw, s_room.orb, orb_tween_cb, 0,
                       s_room.orb_tw.to_rgb);
        orb_paint();
        ui3_tween_jump(&s_room.pill_tw, s_room.power, pill_tween_cb, 0,
                       s_room.pill_tw.to_rgb);
        pill_paint();
        room_tweens_settle(true);
    }
    room_loops();
}

/* ------------------------------------------------------------------------- */
/* Render: Bulbs view                                                        */
/* ------------------------------------------------------------------------- */

static void bulb_view_build(const sublight_t *sub, bool selected,
                            bulb_view_t *v)
{
    memset(v, 0, sizeof(*v));
    v->online = ha_client_state() != HA_OFFLINE && sub->available;
    v->on = sub->on;
    v->pending = sub->pending && !sub->dragging;
    v->dragging = sub->dragging;
    v->selected = selected;
    if (sub->on) {
        v->pct = (uint8_t)pct_of(sub->brightness);
    }
    const bool rgb_ok = sublight_supports_rgb(sub);
    const bool temp_ok = sublight_supports_temp(sub);
    v->white = pick_tab(rgb_ok, temp_ok, sub->color_mode, sub->hue,
                        sub->sat) == TAB_WHITE;
    v->plain = !rgb_ok && !temp_ok;
    v->kelvin = (uint16_t)round100(sub->color_temp_k);
    v->hue = (uint16_t)clampi(sub->hue, 0, 359);

    /* As light_active_rgb(): a white or an unset RGB shows the Kelvin's
     * colour. */
    uint8_t rgb[3];
    if (!v->white && (sub->rgb[0] > 8 || sub->rgb[1] > 8 || sub->rgb[2] > 8)) {
        memcpy(rgb, sub->rgb, sizeof(rgb));
    } else {
        ui_theme_kelvin_to_rgb(sub->color_temp_k, rgb);
    }
    v->rgb = rgb_hex(rgb);
}

static void bulb_paint(bulb_tile_t *t)
{
    const bulb_view_t *v = &t->view;
    const uint32_t rgb = t->tw.rgb;
    uint32_t fill_rgb = ui3_mix(rgb, UI3_SURFACE, 30);
    uint32_t accent = rgb;
    if (!v->online) {
        fill_rgb = ui3_mix(ui3_mix(rgb, UI3_SURFACE, 10), UI3_BG, 50);
        accent = ui3_mix(rgb, UI3_BG, 50);
    }
    ui3_fill_set(&t->fill, t->tw.lvl * (BODY_H - 2) / 1000, fill_rgb, accent);
    if (v->on && (!t->painted || !t->painted_on || t->painted_rgb != rgb)) {
        ui3_set_bg(t->power, rgb);
        ui3_set_border_color(t->power, rgb);
    }
    t->painted = true;
    t->painted_on = v->on;
    t->painted_rgb = rgb;

    char text[16];
    level_text(text, sizeof(text), t->tw.lvl, v->on);
    label_set_if_changed(t->percent, text);
}

static bulb_tile_t *bulb_of(const void *var)
{
    for (int i = 0; i < BULB_MAX; i++) {
        if (var != NULL && s_room.bulb[i].tile == var) {
            return &s_room.bulb[i];
        }
    }
    return NULL;
}

/* var is the bulb tile. */
static void bulb_tween_cb(void *var, int32_t v)
{
    bulb_tile_t *t = bulb_of(var);
    if (t == NULL || !t->view_valid) {
        return;
    }
    ui3_tween_step(&t->tw, v);
    bulb_paint(t);
}

/* R7: only the visible Group/Bulbs view tweens. Land the hidden view's
 * tweens (every one when `all`, for motion off) on their targets now. */
static void room_tweens_settle(bool all)
{
    const bool group = s_room.mode == MODE_GROUP;
    if ((all || !group) && s_room.view_valid && s_room.col != NULL &&
        lv_anim_get(s_room.col, col_tween_cb) != NULL) {
        ui3_tween_jump(&s_room.col_tw, s_room.col, col_tween_cb,
                       s_room.col_tw.to_lvl, s_room.col_tw.to_rgb);
        col_paint();
    }
    if (!all && !group) {
        return;
    }
    for (int i = 0; i < s_room.bulb_count && i < BULB_MAX; i++) {
        bulb_tile_t *t = &s_room.bulb[i];
        if (t->tile != NULL && t->view_valid &&
            lv_anim_get(t->tile, bulb_tween_cb) != NULL) {
            ui3_tween_jump(&t->tw, t->tile, bulb_tween_cb, t->tw.to_lvl,
                           t->tw.to_rgb);
            bulb_paint(t);
        }
    }
}

static void bulb_tile_render(int i)
{
    bulb_tile_t *t = &s_room.bulb[i];
    const int sub_index = s_room.bulb_first + i;
    const sublight_t *sub = dash_sublight(sub_index);
    if (t->tile == NULL || sub == NULL) {
        return;
    }

    bulb_view_t v;
    bulb_view_build(sub, sub_index == s_room.bulb_sel, &v);
    if (t->view_valid && memcmp(&v, &t->view, sizeof(v)) == 0) {
        return;
    }
    const bool first = !t->view_valid;
    const bulb_view_t old = t->view;
    t->view = v;
    t->view_valid = true;

    if (first || old.selected != v.selected) {
        ui3_set_selected(t->tile, v.selected);
    }
    if (first || old.online != v.online) {
        /* Unavailable: pre-mixed 50 % like the home tile (no opa layer). */
        ui3_set_bg(t->tile,
                   v.online ? UI3_SURFACE : ui3_mix(UI3_SURFACE, UI3_BG, 50));
        ui3_set_border_color(
            t->tile, v.online ? UI3_BORDER : ui3_mix(UI3_BORDER, UI3_BG, 50));
        const lv_opa_t opa = v.online ? LV_OPA_COVER : LV_OPA_50;
        ui3_set_opa(t->header, opa);
        ui3_set_opa(t->power, opa);
        ui3_set_opa(t->percent, opa);
        ui3_set_clickable(t->slider, v.online);
        ui3_set_clickable(t->power, v.online);
        ui3_set_clickable(t->header, v.online);
    }

    if (first || old.on != v.on) {
        if (!v.on) {
            power_colors(t->power, t->power_label, false, v.rgb);
        } else {
            ui3_set_text_color(t->power_label, UI3_BG);
        }
        ui3_set_text_color(t->name, v.on ? UI3_TEXT : UI3_DIM);
        ui3_set_text_color(t->percent, v.on ? UI3_TEXT : UI3_DIM);
    }

    /* 14.3 as the home tile: an effect on the room (firmware FX, HA script,
     * bulb effect) drives every member bulb's colour, so their tiles stay
     * instant while it runs (R7); hidden in the Group view, they land
     * instantly too. */
    const light_ui_t *group = room_light();
    const int to_lvl = v.on ? v.pct * 10 : 0;
    const bool tween = !first && !v.dragging && old.online == v.online &&
                       group != NULL && !light_fx_drives(group) &&
                       s_room.mode == MODE_BULBS && room_motion_on();
    if (!tween) {
        ui3_tween_jump(&t->tw, t->tile, bulb_tween_cb, to_lvl, v.rgb);
        bulb_paint(t);
    } else if (to_lvl != t->tw.to_lvl || v.rgb != t->tw.to_rgb) {
        ui3_tween_to(&t->tw, t->tile, bulb_tween_cb, to_lvl, v.rgb,
                     v.rgb != t->tw.to_rgb ? COLOR_MS : LEVEL_MS);
    } else if (lv_anim_get(t->tile, bulb_tween_cb) == NULL) {
        bulb_paint(t);
    }

    char text[32];

    if (!v.online) {
        snprintf(text, sizeof(text), "Unavailable");
    } else if (v.pending) {
        snprintf(text, sizeof(text), "Sending...");
    } else if (!v.on) {
        snprintf(text, sizeof(text), "Off");
    } else if (v.plain) {
        snprintf(text, sizeof(text), "On");
    } else if (v.white) {
        snprintf(text, sizeof(text), "%s white", kelvin_name(v.kelvin));
    } else {
        snprintf(text, sizeof(text), "%s", k_swatches[nearest_swatch(v.hue)].name);
    }
    label_set_if_changed(t->state, text);

    /* Keep the invisible slider at the shown level so a drag starts there. */
    if (!v.dragging) {
        slider_sync(t->slider, v.on ? v.pct : 0);
    }
}

void room_render_bulb(int sub_index)
{
    if (s_room.root == NULL || s_room.bulb_count == 0 || dash_ui_paused()) {
        return;
    }
    const int i = sub_index - s_room.bulb_first;
    if (i < 0 || i >= s_room.bulb_count) {
        return;
    }
    bulb_tile_render(i);
    if (sub_index == s_room.bulb_sel) {
        lp_render(&s_room.lp_bulb);
    }
}
