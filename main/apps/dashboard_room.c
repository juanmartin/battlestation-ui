/*
 * UI v3 room screen, group view (docs/UI_V3_SPEC.md sections 6.1, 6.2, 6.4,
 * 6.5): header, brightness column, Light panel and Effects panel of one room.
 *
 * The navigation code in dashboard.c creates the full-screen container and
 * calls room_build(); every handle lives in s_room and is cleared with one
 * memset by room_reset() when the screen is deleted (section 8.2). Widgets
 * are built once and then only shown, hidden or restyled; room_render()
 * writes them only when the room's view changed (section 8.3). No shadows,
 * no clip_corner, no per-tick allocations. Everything runs on the LVGL task.
 */

#include "dashboard_internal.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bsp/esp-bsp.h"
#include "ui_theme.h"

/* U+2022 and U+00B0, the only non-ASCII glyphs in the v3 fonts. */
#define BULLET " \xE2\x80\xA2 "
#define DEGREE "\xC2\xB0"

/* While a local FX runs, colour-only repaints are spaced this far (8.3). */
#define FX_RENDER_MIN_MS 120u

/* Brightness column (6.2): panel 168 x 488, 1 px border, radius 28. */
#define COL_W 168
#define COL_H 488
#define COL_R 28
#define COL_FILL_W (COL_W - 2)
#define COL_FILL_H (COL_H - 2)
#define COL_FILL_R (COL_R - 1)

/* Light panel content box: 400 x 488 minus 1 px border and pad 20. */
#define LP_W 358
#define LP_H 446
/* Effects panel content box: 376 x 488 minus 1 px border and pad 16. */
#define FP_W 342
#define FP_H 454
#define OPT_W 336
#define OPT_H (FP_H - 284)

/* Horizontal sliders: 36 px track, 32 px knob. */
#define SLIDER_H 36
#define KNOB_INSET 17 /* main pad: keeps the knob inside a gradient track */

#define SWATCH_COUNT 8
#define PRESET_COUNT 3
#define TAB_NONE 0
#define TAB_WHITE 1
#define TAB_COLOR 2

/* The room's view: a repaint happens only when this changes. Built from a
 * zeroed struct, so memcmp also covers the padding. */
typedef struct {
    bool online;
    bool on;
    bool pending;
    bool dragging;
    bool rgb_ok;
    bool temp_ok;
    bool script_ok;
    bool script_running;
    bool bulb_active;
    bool local_fx; /* a firmware FX runs (stoppable without HA) */
    uint8_t pct;
    uint8_t tab;
    uint8_t fx_row;
    uint8_t cycle_mask;
    uint8_t mic_sens;
    uint8_t script_mode;
    uint8_t effect_count;
    uint16_t kelvin; /* rounded to 100 */
    uint16_t kmin;
    uint16_t kmax;
    uint16_t hue;
    uint16_t fade_ms;
    uint32_t rgb;
    char effect[HA_EFFECT_NAME_MAX];
    char effects[HA_EFFECT_COUNT][HA_EFFECT_NAME_MAX];
} room_view_t;

/* Every room handle, cleared with one memset (section 8.2). */
typedef struct {
    lv_obj_t *root;
    int index;
    uint8_t tab;

    /* Header (6.1). */
    lv_obj_t *orb;
    lv_obj_t *sub;
    lv_obj_t *power;
    lv_obj_t *power_circle;
    lv_obj_t *power_text;

    /* Brightness column (6.2). */
    ui3_fill_t fill;
    lv_obj_t *bri_slider;
    lv_obj_t *bri_caps;
    lv_obj_t *bri_pct;

    /* Light panel (6.4). */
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

    /* Effects panel (6.5). */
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

    /* Offline: a translucent touch blocker over the body. */
    lv_obj_t *blocker;

    room_view_t view;
    bool view_valid;
    uint32_t last_render_ms;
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

static lv_obj_t *section(lv_obj_t *parent, int x, int y, int w, int h)
{
    lv_obj_t *obj = ui3_plain(parent, x, y, w, h);
    /* Selection rings and outlines reach up to 6 px outside the box; the
     * panel padding has room for them. */
    ui3_overflow(obj, UI3_RING_EXTENT);
    return obj;
}

/* 36 px horizontal slider with the shared knob. */
static lv_obj_t *hslider(lv_obj_t *parent, int x, int y, int w, int min,
                         int max, lv_event_cb_t cb)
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
    if (cb != NULL) {
        lv_obj_add_event_cb(slider, cb, LV_EVENT_PRESSED, NULL);
        lv_obj_add_event_cb(slider, cb, LV_EVENT_VALUE_CHANGED, NULL);
        lv_obj_add_event_cb(slider, cb, LV_EVENT_RELEASED, NULL);
        lv_obj_add_event_cb(slider, cb, LV_EVENT_PRESS_LOST, NULL);
    }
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
    if (cb != NULL) {
        lv_obj_add_flag(btn, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_style(btn, &ui3_st_pressed, LV_STATE_PRESSED);
        lv_obj_add_event_cb(btn, cb, LV_EVENT_CLICKED, user_data);
    }
    return btn;
}

/* Selected: bg TEXT, text BG. The selected segment is not clickable, so a
 * press never paints the pressed style under its dark text. */
static void seg_select(lv_obj_t *btn, bool selected, bool clickable)
{
    ui3_set_bg_opa(btn, selected ? LV_OPA_COVER : LV_OPA_TRANSP);
    ui3_set_text_color(btn, selected ? UI3_BG : UI3_TEXT);
    ui3_set_clickable(btn, clickable && !selected);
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

static int clampi(int v, int lo, int hi)
{
    return v < lo ? lo : v > hi ? hi : v;
}

static int room_kmin(const light_ui_t *light)
{
    return light->min_color_temp_k > 0 ? light->min_color_temp_k : 2700;
}

static int room_kmax(const light_ui_t *light)
{
    const int kmin = room_kmin(light);
    return light->max_color_temp_k > kmin ? light->max_color_temp_k : 6500;
}

/* A colour that may be a white. ha_client does not expose HA's color_mode,
 * and HA's rgb_color for a very warm white (2000-2200 K) is as saturated as
 * a real orange, so saturation alone cannot tell them apart: anything in the
 * warm-white hue band counts as white, as does anything unsaturated. */
static bool looks_white(int hue, int sat)
{
    return sat < 80 || (hue >= 15 && hue <= 45);
}

/* Initial tab: White whenever Kelvin is supported, unless the colour is
 * clearly not a white; Color for RGB-only lights. */
static uint8_t pick_tab(const light_ui_t *light)
{
    const bool rgb_ok = light_supports_rgb(light);
    const bool temp_ok = light_supports_temp(light);
    if (rgb_ok && (!temp_ok || !looks_white(light->hue, light->sat))) {
        return TAB_COLOR;
    }
    return temp_ok ? TAB_WHITE : TAB_NONE;
}

static bool tab_supported(const light_ui_t *light, uint8_t tab)
{
    return (tab == TAB_WHITE && light_supports_temp(light)) ||
           (tab == TAB_COLOR && light_supports_rgb(light));
}

static light_ui_t *room_light(void)
{
    return s_room.root != NULL ? dash_light(s_room.index) : NULL;
}

/* ------------------------------------------------------------------------- */
/* Event callbacks                                                           */
/* ------------------------------------------------------------------------- */

static void back_cb(lv_event_t *e)
{
    (void)e;
    detail_request_close();
}

static void bulbs_cb(lv_event_t *e)
{
    (void)e;
    /* Until M3 the bulbs view is the v2.3 individual-bulbs screen. */
    detail_request_replace(SCREEN_BULBS_0 + s_room.index);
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
    light_ui_t *light = room_light();
    const uint8_t tab = (uint8_t)(intptr_t)lv_event_get_user_data(e);
    if (light == NULL || tab == s_room.tab || !tab_supported(light, tab)) {
        return;
    }
    s_room.tab = tab;
    /* Switching the tab switches the light's mode right away (6.4). */
    if (tab == TAB_WHITE) {
        light_set_kelvin(light, light->color_temp_k, true);
    } else {
        light_set_hue(light, light->hue, true);
    }
    light_refresh(light);
}

static void kelvin_slider_cb(lv_event_t *e)
{
    light_ui_t *light = room_light();
    if (light == NULL || s_room.k_slider == NULL) {
        return;
    }
    const lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_PRESSED) {
        light->dragging = true;
        return;
    }
    const int kelvin = (int)lv_slider_get_value(s_room.k_slider) * 100;
    if (code == LV_EVENT_VALUE_CHANGED) {
        light_set_kelvin(light, kelvin, false);
        room_render(s_room.index);
    } else if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
        light->dragging = false;
        light_set_kelvin(light, kelvin, true);
        light_refresh(light);
    }
}

static void preset_cb(lv_event_t *e)
{
    light_ui_t *light = room_light();
    const int i = (int)(intptr_t)lv_event_get_user_data(e);
    if (light == NULL || i < 0 || i >= PRESET_COUNT) {
        return;
    }
    light_set_kelvin(light, k_presets[i].kelvin, true);
    light_refresh(light);
}

static void swatch_cb(lv_event_t *e)
{
    light_ui_t *light = room_light();
    const int i = (int)(intptr_t)lv_event_get_user_data(e);
    if (light == NULL || i < 0 || i >= SWATCH_COUNT) {
        return;
    }
    light_set_hue(light, k_swatches[i].hue, true);
    light_refresh(light);
}

static void hue_slider_cb(lv_event_t *e)
{
    light_ui_t *light = room_light();
    if (light == NULL || s_room.hue_slider == NULL) {
        return;
    }
    const lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_PRESSED) {
        light->dragging = true;
        return;
    }
    const int hue = (int)lv_slider_get_value(s_room.hue_slider);
    if (code == LV_EVENT_VALUE_CHANGED) {
        light_set_hue(light, hue, false);
        room_render(s_room.index);
    } else if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
        light->dragging = false;
        light_set_hue(light, hue, true);
        light_refresh(light);
    }
}

static void fx_row_cb(lv_event_t *e)
{
    light_ui_t *light = room_light();
    const int row = (int)(intptr_t)lv_event_get_user_data(e);
    if (light == NULL || row < 0 || row >= FX_ROW_COUNT) {
        return;
    }
    light_fx_select(light, (fx_row_t)row, s_room.tab == TAB_WHITE);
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

static void fade_slider_cb(lv_event_t *e)
{
    light_ui_t *light = room_light();
    if (light == NULL || s_room.fade_slider == NULL ||
        lv_event_get_code(e) != LV_EVENT_VALUE_CHANGED) {
        return;
    }
    /* Tenths of a second. */
    light_set_cycle_fade(light,
                         (int)lv_slider_get_value(s_room.fade_slider) * 100);
    room_render(s_room.index);
}

static void mic_slider_cb(lv_event_t *e)
{
    light_ui_t *light = room_light();
    if (light == NULL || s_room.mic_slider == NULL ||
        lv_event_get_code(e) != LV_EVENT_VALUE_CHANGED) {
        return;
    }
    light_set_mic_sensitivity(light,
                              (int)lv_slider_get_value(s_room.mic_slider));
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
    const bool white = s_room.tab == TAB_WHITE;
    if (i < 0) {
        light_bulb_effect(light, NULL, white);
    } else if (i < light->effect_count && i < HA_EFFECT_COUNT &&
               light->effects[i][0] != '\0') {
        light_bulb_effect(light, light->effects[i], white);
    }
    light_refresh(light);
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

    if (index == 0 || index == 1) {
        lv_obj_t *seg = seg_create(right, 56, 5);
        lv_obj_t *group = seg_button(seg, 44, "Group", NULL, NULL);
        seg_select(group, true, false);
        seg_button(seg, 44, index == 0 ? "Bulbs (4)" : "Bulbs (2)", bulbs_cb,
                   NULL);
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
    lv_obj_t *col = ui3_panel(root, 24, 88, COL_W, COL_H, COL_R);
    ui3_fill_create(&s_room.fill, col, COL_FILL_W, COL_FILL_H, COL_FILL_R);
    s_room.bri_slider = ui3_level_slider(col, COL_FILL_W, COL_FILL_H);
    lv_obj_add_event_cb(s_room.bri_slider, bri_slider_cb, LV_EVENT_PRESSED,
                        NULL);
    lv_obj_add_event_cb(s_room.bri_slider, bri_slider_cb,
                        LV_EVENT_VALUE_CHANGED, NULL);
    lv_obj_add_event_cb(s_room.bri_slider, bri_slider_cb, LV_EVENT_RELEASED,
                        NULL);
    lv_obj_add_event_cb(s_room.bri_slider, bri_slider_cb,
                        LV_EVENT_PRESS_LOST, NULL);
    /* Labels are not clickable: touches reach the slider below them. */
    s_room.bri_caps = ui3_caps(col, "BRIGHTNESS", 20, 20);
    s_room.bri_pct =
        ui3_label(col, "Off", &lv_font_montserrat_48, UI3_DIM, 20, 42);
}

/* Six two-stop segments under a transparent slider (6.4). The two end
 * segments are pills whose inner rounded corners hide under their
 * neighbours; gradient stops keep the hue mapping linear between the knob
 * centres at both ends. */
static void rainbow_build(lv_obj_t *parent, int y)
{
    static const uint32_t k_stops[7] = {
        0xFF0000, 0xFFFF00, 0x00FF00, 0x00FFFF, 0x0000FF, 0xFF00FF, 0xFF0000,
    };
    const int r = SLIDER_H / 2;
    const int seg = (LP_W - 2 * KNOB_INSET) / 6;
    const int x0 = KNOB_INSET;
    const int end_w = KNOB_INSET + seg + r;

    /* Segment 5 first: segment 4 is drawn over its left extension. */
    for (int pass = 0; pass < 6; pass++) {
        const int i = pass == 0 ? 5 : pass - 1;
        int x = x0 + i * seg;
        int w = seg;
        int radius = 0;
        int main_stop = 0;
        int grad_stop = 255;
        if (i == 0) {
            x = 0;
            w = end_w;
            radius = r;
            main_stop = 255 * KNOB_INSET / end_w;
            grad_stop = 255 * (KNOB_INSET + seg) / end_w;
        } else if (i == 5) {
            x = x0 + 5 * seg - r;
            w = LP_W - x;
            radius = r;
            main_stop = 255 * r / w;
            grad_stop = 255 * (r + seg) / w;
        }
        lv_obj_t *strip = ui3_plain(parent, x, y, w, SLIDER_H);
        lv_obj_set_style_radius(strip, radius, 0);
        lv_obj_set_style_bg_opa(strip, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(strip, lv_color_hex(k_stops[i]), 0);
        lv_obj_set_style_bg_grad_color(strip, lv_color_hex(k_stops[i + 1]), 0);
        lv_obj_set_style_bg_grad_dir(strip, LV_GRAD_DIR_HOR, 0);
        if (main_stop != 0) {
            lv_obj_set_style_bg_main_stop(strip, main_stop, 0);
        }
        if (grad_stop != 255) {
            lv_obj_set_style_bg_grad_stop(strip, grad_stop, 0);
        }
    }
}

static void light_panel_build(lv_obj_t *root, int index)
{
    lv_obj_t *panel = ui3_panel(root, 208, 88, 400, 488, 24);
    lv_obj_set_style_pad_all(panel, 20, 0);

    ui3_caps(panel, "LIGHT", 0, 0);
    ui3_label(panel, index <= 1 ? "Whole group" : dash_room_name(index),
              &lv_font_montserrat_20, UI3_TEXT, 0, 20);

    s_room.tabs = seg_create(panel, 52, 4);
    lv_obj_align(s_room.tabs, LV_ALIGN_TOP_RIGHT, 0, 0);
    s_room.tab_white = seg_button(s_room.tabs, 42, "White", tab_cb,
                                  (void *)(intptr_t)TAB_WHITE);
    s_room.tab_color = seg_button(s_room.tabs, 42, "Color", tab_cb,
                                  (void *)(intptr_t)TAB_COLOR);

    /* White section (y 72). */
    s_room.white_sec = section(panel, 0, 72, LP_W, 200);
    lv_obj_t *k_row = ui3_plain(s_room.white_sec, 0, 0, LV_SIZE_CONTENT,
                                LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(k_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(k_row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_END,
                          LV_FLEX_ALIGN_END);
    lv_obj_set_style_pad_column(k_row, 8, 0);
    s_room.k_value = ui3_label(k_row, "4000", &lv_font_montserrat_48,
                               UI3_TEXT, 0, 0);
    s_room.k_name = ui3_label(k_row, "K" BULLET "Neutral",
                              &lv_font_montserrat_20, UI3_MUTED, 0, 0);
    /* Lift the small text towards the large text's baseline. */
    lv_obj_set_style_pad_bottom(s_room.k_name, 7, 0);

    s_room.k_slider = hslider(s_room.white_sec, 0, 146 - 72, LP_W, 27, 65,
                              kelvin_slider_cb);
    lv_obj_set_style_bg_opa(s_room.k_slider, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_bg_color(s_room.k_slider, lv_color_hex(0xFFB66E),
                              LV_PART_MAIN);
    lv_obj_set_style_bg_grad_color(s_room.k_slider, lv_color_hex(0xCDE8FF),
                                   LV_PART_MAIN);
    lv_obj_set_style_bg_grad_dir(s_room.k_slider, LV_GRAD_DIR_HOR,
                                 LV_PART_MAIN);
    lv_obj_set_style_pad_hor(s_room.k_slider, KNOB_INSET, LV_PART_MAIN);

    lv_obj_t *presets = ui3_plain(s_room.white_sec, 0, 200 - 72, LP_W, 60);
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
        lv_obj_add_event_cb(btn, preset_cb, LV_EVENT_CLICKED,
                            (void *)(intptr_t)i);
        s_room.preset[i] = btn;
    }
    s_room.preset_sel = -1;

    /* Color section (y 72). */
    s_room.color_sec = section(panel, 0, 72, LP_W, 206);
    for (int i = 0; i < SWATCH_COUNT; i++) {
        lv_obj_t *sw = ui3_plain(s_room.color_sec, (i % 4) * 92,
                                 (i / 4) * 72, 80, 60);
        lv_obj_add_flag(sw, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_style_radius(sw, 16, 0);
        lv_obj_set_style_bg_opa(sw, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(
            sw, lv_color_hsv_to_rgb((uint16_t)k_swatches[i].hue, 100, 100), 0);
        lv_obj_set_style_outline_color(sw, lv_color_hex(UI3_TEXT), 0);
        lv_obj_set_style_outline_opa(sw, LV_OPA_COVER, 0);
        lv_obj_set_style_outline_pad(sw, 3, 0);
        lv_obj_set_style_outline_width(sw, 0, 0);
        lv_obj_add_event_cb(sw, swatch_cb, LV_EVENT_CLICKED,
                            (void *)(intptr_t)i);
        lv_obj_t *check =
            ui3_label(sw, LV_SYMBOL_OK, &lv_font_montserrat_20, UI3_BG, 0, 0);
        lv_obj_center(check);
        lv_obj_add_flag(check, LV_OBJ_FLAG_HIDDEN);
        s_room.swatch[i] = sw;
        s_room.swatch_check[i] = check;
    }
    s_room.swatch_sel = -1;

    ui3_caps(s_room.color_sec, "HUE", 0, 216 - 72);
    s_room.hue_value = ui3_label(s_room.color_sec, "", &lv_font_montserrat_14,
                                 UI3_TEXT, 0, 216 - 72);
    lv_obj_set_width(s_room.hue_value, LP_W);
    lv_obj_set_style_text_align(s_room.hue_value, LV_TEXT_ALIGN_RIGHT, 0);

    rainbow_build(s_room.color_sec, 242 - 72);
    s_room.hue_slider =
        hslider(s_room.color_sec, 0, 242 - 72, LP_W, 0, 359, hue_slider_cb);
    lv_obj_set_style_pad_hor(s_room.hue_slider, KNOB_INSET, LV_PART_MAIN);

    char note[48];
    if (index == 0 || index == 1) {
        snprintf(note, sizeof(note), "Applies to all %s.",
                 dash_room_members(index));
    } else {
        snprintf(note, sizeof(note), "Applies to %s.", dash_room_name(index));
    }
    s_room.note =
        ui3_label(panel, note, &lv_font_montserrat_14, UI3_MUTED, 0, 0);
    lv_obj_align(s_room.note, LV_ALIGN_BOTTOM_LEFT, 0, 0);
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
                           int max, lv_event_cb_t cb)
{
    lv_obj_t *slider = hslider(parent, x, y, w, min, max, NULL);
    lv_obj_set_style_bg_opa(slider, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_bg_color(slider, lv_color_hex(UI3_SURFACE_3),
                              LV_PART_MAIN);
    lv_obj_set_style_bg_opa(slider, LV_OPA_COVER, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(slider, lv_color_hex(UI3_TEXT),
                              LV_PART_INDICATOR);
    lv_obj_add_event_cb(slider, cb, LV_EVENT_VALUE_CHANGED, NULL);
    return slider;
}

static void effects_panel_build(lv_obj_t *root, int index)
{
    lv_obj_t *panel = ui3_panel(root, 624, 88, 376, 488, 24);
    lv_obj_set_style_pad_all(panel, 16, 0);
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
        lv_obj_t *desc = ui3_label(row, k_fx_rows[r].desc,
                                   &lv_font_montserrat_14, UI3_MUTED, 44, 25);
        lv_label_set_long_mode(desc, LV_LABEL_LONG_MODE_DOTS);
        lv_obj_set_width(desc, FP_W - 56);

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
        lv_obj_set_style_bg_color(chip, lv_color_hex(rgb_hex(dash_cycle_rgb(i))),
                                  0);
        lv_obj_set_style_outline_color(chip, lv_color_hex(UI3_TEXT), 0);
        lv_obj_set_style_outline_opa(chip, LV_OPA_COVER, 0);
        lv_obj_set_style_outline_pad(chip, 2, 0);
        lv_obj_set_style_outline_width(chip, 0, 0);
        lv_obj_set_style_opa(chip, (lv_opa_t)89, 0);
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
    s_room.fade_slider = fx_slider(box, 100, 128, OPT_W - 100 - 16,
                                   CYCLE_FADE_MS_MIN / 100,
                                   CYCLE_FADE_MS_MAX / 100, fade_slider_cb);

    /* mic */
    box = option_box(panel);
    s_room.opt[FX_ROW_MIC] = box;
    ui3_caps(box, "SENSITIVITY", 0, 0);
    s_room.mic_value =
        ui3_label(box, "", &lv_font_montserrat_14, UI3_TEXT, 0, 0);
    lv_obj_set_width(s_room.mic_value, OPT_W);
    lv_obj_set_style_text_align(s_room.mic_value, LV_TEXT_ALIGN_RIGHT, 0);
    s_room.mic_slider = fx_slider(box, 16, 28, OPT_W - 32, MIC_SENSITIVITY_MIN,
                                  MIC_SENSITIVITY_MAX, mic_slider_cb);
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
        lv_label_set_long_mode(label, LV_LABEL_LONG_MODE_DOTS);
        lv_obj_set_width(label, 148);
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

void room_build(lv_obj_t *root, int index)
{
    if (root == NULL || index < 0 || index >= HA_LIGHT_COUNT) {
        return;
    }
    ui_theme_v3_init();
    styles_init();
    memset(&s_room, 0, sizeof(s_room));
    s_room.index = index;

    const light_ui_t *light = dash_light(index);
    s_room.tab = pick_tab(light);

    header_build(root, index);
    brightness_build(root);
    light_panel_build(root, index);
    effects_panel_build(root, index);

    /* Offline: dims the body and swallows its touches; Back still works. */
    s_room.blocker = ui3_plain(root, 0, 80, BSP_LCD_H_RES, 520);
    lv_obj_add_flag(s_room.blocker, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_bg_color(s_room.blocker, lv_color_hex(UI3_BG), 0);
    lv_obj_set_style_bg_opa(s_room.blocker, LV_OPA_50, 0);
    lv_obj_add_flag(s_room.blocker, LV_OBJ_FLAG_HIDDEN);

    s_room.root = root;
    room_render(index);
}

void room_reset(void)
{
    memset(&s_room, 0, sizeof(s_room));
}

/* ------------------------------------------------------------------------- */
/* Render                                                                    */
/* ------------------------------------------------------------------------- */

static void view_build(const light_ui_t *light, room_view_t *v)
{
    memset(v, 0, sizeof(*v));
    v->online = ha_client_state() != HA_OFFLINE;
    v->on = light->on;
    v->pending = light->pending;
    v->dragging = light->dragging;
    v->rgb_ok = light_supports_rgb(light);
    v->temp_ok = light_supports_temp(light);
    v->script_ok = light->script_available;
    v->script_running = light->script_running;
    v->script_mode = (uint8_t)light->script_mode;
    v->bulb_active = light_bulb_effect_active(light);
    v->local_fx = light->local_fx != LOCAL_FX_NONE;
    if (light->on) {
        v->pct = (uint8_t)clampi((light->brightness * 100 + 127) / 255, 1, 100);
    }
    v->tab = s_room.tab;
    v->fx_row = (uint8_t)light_fx_row(light);
    v->cycle_mask = light->cycle_mask;
    v->mic_sens = (uint8_t)clampi(light->mic_sensitivity, MIC_SENSITIVITY_MIN,
                                  MIC_SENSITIVITY_MAX);
    v->effect_count = (uint8_t)clampi(light->effect_count, 0, HA_EFFECT_COUNT);
    v->kmin = (uint16_t)room_kmin(light);
    v->kmax = (uint16_t)room_kmax(light);
    v->kelvin = (uint16_t)(((clampi(light->color_temp_k, v->kmin, v->kmax) +
                             50) / 100) * 100);
    v->hue = (uint16_t)clampi(light->hue, 0, 359);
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
        const uint8_t rgb[3] = {(uint8_t)(v->rgb >> 16), (uint8_t)(v->rgb >> 8),
                                (uint8_t)v->rgb};
        ui_theme_fixture_icon_set(s_room.orb, v->on, rgb);
        if (v->on) {
            ui3_set_bg(s_room.power, v->rgb);
            ui3_set_border_color(s_room.power, v->rgb);
            ui3_set_text_color(s_room.power, UI3_BG);
            ui3_set_bg(s_room.power_circle, UI3_BG);
            ui3_set_bg_opa(s_room.power_circle, (lv_opa_t)41);
        } else {
            ui3_set_bg(s_room.power, UI3_SURFACE_2);
            ui3_set_border_color(s_room.power, UI3_BORDER);
            ui3_set_text_color(s_room.power, UI3_TEXT);
            ui3_set_bg(s_room.power_circle, UI3_SURFACE_3);
            ui3_set_bg_opa(s_room.power_circle, LV_OPA_COVER);
        }
    }
    if (first || old->on != v->on) {
        label_set_if_changed(s_room.power_text, v->on ? "On" : "Off");
    }
}

static void render_brightness(const room_view_t *v, const room_view_t *old,
                              bool first)
{
    const int h = v->on ? v->pct * COL_FILL_H / 100 : 0;
    ui3_fill_set(&s_room.fill, h, ui3_mix(v->rgb, UI3_SURFACE, 30), v->rgb);

    if (first || old->on != v->on) {
        ui3_set_text_color(s_room.bri_pct, v->on ? UI3_TEXT : UI3_DIM);
    }
    char text[8];
    if (v->on) {
        snprintf(text, sizeof(text), "%d%%", v->pct);
    } else {
        snprintf(text, sizeof(text), "Off");
    }
    label_set_if_changed(s_room.bri_pct, text);

    if (!v->dragging) {
        slider_sync(s_room.bri_slider, v->on ? v->pct : 0);
    }
}

static void render_light_panel(const room_view_t *v, const room_view_t *old,
                               bool first)
{
    if (first || old->rgb_ok != v->rgb_ok || old->temp_ok != v->temp_ok ||
        old->tab != v->tab) {
        ui3_show(s_room.tabs, v->rgb_ok || v->temp_ok);
        ui3_show(s_room.tab_white, v->temp_ok);
        ui3_show(s_room.tab_color, v->rgb_ok);
        seg_select(s_room.tab_white, v->tab == TAB_WHITE, true);
        seg_select(s_room.tab_color, v->tab == TAB_COLOR, true);
        ui3_show(s_room.white_sec, v->tab == TAB_WHITE);
        ui3_show(s_room.color_sec, v->tab == TAB_COLOR);
    }

    if (v->tab == TAB_WHITE) {
        char text[24];
        snprintf(text, sizeof(text), "%d", v->kelvin);
        label_set_if_changed(s_room.k_value, text);
        snprintf(text, sizeof(text), "K" BULLET "%s", kelvin_name(v->kelvin));
        label_set_if_changed(s_room.k_name, text);

        const int lo = (v->kmin + 99) / 100;
        const int hi = v->kmax / 100 > lo ? v->kmax / 100 : lo + 1;
        if (lv_slider_get_min_value(s_room.k_slider) != lo ||
            lv_slider_get_max_value(s_room.k_slider) != hi) {
            lv_slider_set_range(s_room.k_slider, lo, hi);
        }
        if (!v->dragging) {
            slider_sync(s_room.k_slider, clampi(v->kelvin / 100, lo, hi));
        }

        int sel = -1;
        for (int i = 0; i < PRESET_COUNT && sel < 0; i++) {
            const int k = clampi(k_presets[i].kelvin, v->kmin, v->kmax);
            if (((k + 50) / 100) * 100 == v->kelvin) {
                sel = i;
            }
        }
        if (sel != s_room.preset_sel) {
            if (s_room.preset_sel >= 0) {
                ui3_set_selected(s_room.preset[s_room.preset_sel], false);
            }
            if (sel >= 0) {
                ui3_set_selected(s_room.preset[sel], true);
            }
            s_room.preset_sel = sel;
        }
    } else if (v->tab == TAB_COLOR) {
        const int near = nearest_swatch(v->hue);
        const int sel =
            hue_distance(v->hue, k_swatches[near].hue) <= 5 ? near : -1;
        if (sel != s_room.swatch_sel) {
            if (s_room.swatch_sel >= 0) {
                lv_obj_set_style_outline_width(s_room.swatch[s_room.swatch_sel],
                                               0, 0);
                ui3_show(s_room.swatch_check[s_room.swatch_sel], false);
            }
            if (sel >= 0) {
                lv_obj_set_style_outline_width(s_room.swatch[sel], 3, 0);
                ui3_show(s_room.swatch_check[sel], true);
            }
            s_room.swatch_sel = sel;
        }

        char text[32];
        snprintf(text, sizeof(text), "%s" BULLET "%d" DEGREE,
                 k_swatches[near].name, v->hue);
        label_set_if_changed(s_room.hue_value, text);
        if (!v->dragging) {
            slider_sync(s_room.hue_slider, v->hue);
        }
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
                            sel ? LV_OPA_COVER : (lv_opa_t)89);
                if (lv_obj_get_style_outline_width(s_room.cycle_chip[i],
                                                   LV_PART_MAIN) !=
                    (sel ? 2 : 0)) {
                    lv_obj_set_style_outline_width(s_room.cycle_chip[i],
                                                   sel ? 2 : 0, 0);
                }
                ui3_show(s_room.cycle_check[i], sel);
            }
        }
        snprintf(text, sizeof(text), "Fade %d.%d s", v->fade_ms / 1000,
                 (v->fade_ms % 1000) / 100);
        label_set_if_changed(s_room.fade_label, text);
        slider_sync(s_room.fade_slider, v->fade_ms / 100);
        set_indicator_bg(s_room.fade_slider, v->rgb);
        break;
    case FX_ROW_MIC:
        snprintf(text, sizeof(text), "%d%%", v->mic_sens);
        label_set_if_changed(s_room.mic_value, text);
        slider_sync(s_room.mic_slider, v->mic_sens);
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
    if (s_room.root == NULL || index != s_room.index) {
        return;
    }
    const light_ui_t *light = dash_light(index);
    if (light == NULL) {
        return;
    }
    /* Capabilities can arrive after the screen opened: keep a usable tab. */
    if (!tab_supported(light, s_room.tab)) {
        s_room.tab = pick_tab(light);
    }

    room_view_t v;
    view_build(light, &v);
    if (s_room.view_valid && memcmp(&v, &s_room.view, sizeof(v)) == 0) {
        return;
    }

    const uint32_t now = lv_tick_get();
    if (s_room.view_valid && light->local_fx != LOCAL_FX_NONE &&
        (uint32_t)(now - s_room.last_render_ms) < FX_RENDER_MIN_MS) {
        /* The engine moves rgb and the hue derived from it together. */
        room_view_t same = v;
        same.rgb = s_room.view.rgb;
        same.hue = s_room.view.hue;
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
    render_light_panel(&v, &old, first);
    render_effects(&v, &old, first);
}
