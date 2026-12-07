#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "lvgl.h"

/* Shared UI palette (RGB hex, see docs/UI_V2_SPEC.md). */
#define UI_COLOR_BG 0x080C11
#define UI_COLOR_CARD 0x121821
#define UI_COLOR_CARD_ALT 0x161E2A
#define UI_COLOR_ELEVATED 0x1B2533
#define UI_COLOR_PRESSED 0x233042
#define UI_COLOR_BORDER 0x243142
#define UI_COLOR_BORDER_HI 0x36485E
#define UI_COLOR_TEXT 0xF1F5F9
#define UI_COLOR_MUTED 0x94A3B8
#define UI_COLOR_DIM 0x64748B
#define UI_COLOR_CYAN 0x22D3EE
#define UI_COLOR_GREEN 0x4ADE80
#define UI_COLOR_AMBER 0xFBBF24
#define UI_COLOR_RED 0xF87171
#define UI_COLOR_PURPLE 0xE879F9
#define UI_COLOR_SCRIM 0x000000  /* Settings editor overlay (70 %)   */
#define UI_COLOR_EDITOR 0x151B23 /* Settings editor panel            */

lv_obj_t *ui_theme_card(lv_obj_t *parent, int x, int y, int w, int h);
lv_obj_t *ui_theme_label(lv_obj_t *parent, const char *text, const lv_font_t *font,
                         uint32_t color, int x, int y);

/* Rounded status/tag pill. The width follows the text; use
 * ui_theme_pill_set() to change text and colors together. */
lv_obj_t *ui_theme_pill(lv_obj_t *parent, const char *text, uint32_t bg_hex,
                        uint32_t border_hex, uint32_t text_hex, int x, int y,
                        int h, lv_obj_t **out_label);
void ui_theme_pill_set(lv_obj_t *pill, lv_obj_t *label, const char *text,
                       uint32_t bg_hex, uint32_t border_hex, uint32_t text_hex);

/* 4 px top accent strip inside a card; recolor it at runtime. */
lv_obj_t *ui_theme_accent_bar(lv_obj_t *card, uint32_t color_hex);

/* Rounded square orb with an accent border and a centered glyph/text. */
lv_obj_t *ui_theme_icon_badge(lv_obj_t *parent, int x, int y, int size,
                              uint32_t accent_hex, const char *symbol_or_text,
                              const lv_font_t *font, lv_obj_t **out_label);

/* 2700..6500 K -> warm amber .. neutral .. cool daylight. */
void ui_theme_kelvin_to_rgb(int kelvin, uint8_t out_rgb[3]);

/* Procedural, preallocated weather icon (spec 14.2). STATIC has 7 shapes
 * and never moves (forecast minis); CHIP (9 shapes, top bar) and HERO (11,
 * weather detail) loop with lv_anim on their own children. set() never
 * allocates or deletes objects; it re-poses and re-arms only when the
 * condition or `animate` changed since the last call, so calling it on
 * every refresh is free (R4). Deleting the icon deletes its animations. */
typedef enum {
    UI_WX_STATIC = 0,
    UI_WX_CHIP,
    UI_WX_HERO,
} ui_wx_rich_t;
lv_obj_t *ui_theme_weather_icon_create(lv_obj_t *parent, int x, int y, int size,
                                       ui_wx_rich_t rich);
void ui_theme_weather_icon_set(lv_obj_t *icon, const char *condition,
                               bool animate);

/* Procedural 4-bar Wi-Fi signal meter. */
lv_obj_t *ui_theme_wifi_bars_create(lv_obj_t *parent, int x, int y);
void ui_theme_wifi_bars_set(lv_obj_t *bars, bool connected, int rssi);

/* Procedural per-panel light fixture orb (0 quincho, 1 living, 2 cuarto,
 * 3 DJ). Flat: no shadow or glow, so a recolor only repaints the orb. */
lv_obj_t *ui_theme_fixture_icon_create(lv_obj_t *parent, int index, int x,
                                       int y, int size);
void ui_theme_fixture_icon_set(lv_obj_t *orb, bool on, const uint8_t rgb[3]);
/* Pending pulse (14.3): the orb's lit shapes (leaves) pulse bg_opa
 * 60..100 %, 700 ms each way, until called with on = false. */
void ui_theme_fixture_icon_pulse(lv_obj_t *orb, bool on);

/* ---- Motion (spec section 14) --------------------------------------------
 * R6 gate: Settings "Animations" and the display on, set by the dashboard.
 * Off: no loops and no one-shots (every change is instant). */
void ui3_motion_set(bool on);
bool ui3_motion_on(void);
/* lv_anim exec callback: bg_opa of var (a leaf object). */
void ui3_anim_bg_opa(void *obj, int32_t v);
/* Infinite bg_opa ping-pong hi -> lo -> hi, ms each way. A pulse already
 * running on obj is left alone (R4). stop() deletes it and rests at rest. */
void ui3_pulse_start(lv_obj_t *obj, lv_opa_t lo, lv_opa_t hi, uint32_t ms,
                     uint32_t delay);
void ui3_pulse_stop(lv_obj_t *obj, lv_opa_t rest);

/* One-shot level + colour tween (14.3: tile fill 260 ms, colour 300 ms,
 * ease-out). The state lives in static storage beside the widget handles.
 * var is the widget that owns the painted objects (a tile, the room
 * column, the power pill); its exec callback maps var back to its state by
 * comparing handles, so a handle that a reset already cleared makes it a
 * no-op (R1). The exec calls ui3_tween_step() and then paints tw->lvl and
 * tw->rgb. */
#define UI3_TWEEN_END 1024
typedef struct {
    int lvl; /* shown level, 0..1000 */
    uint32_t rgb; /* shown colour */
    int from_lvl;
    int to_lvl;
    uint32_t from_rgb;
    uint32_t to_rgb;
} ui3_tween_t;
/* From what is shown now to (lvl, rgb) over ms; replaces a running tween
 * on var (a retarget starts from the current frame). */
void ui3_tween_to(ui3_tween_t *tw, lv_obj_t *var, lv_anim_exec_xcb_t exec,
                  int lvl, uint32_t rgb, uint32_t ms);
/* Instant (drag, FX colour, motion off, first paint): deletes the tween on
 * var and makes (lvl, rgb) the shown value. The caller paints. */
void ui3_tween_jump(ui3_tween_t *tw, lv_obj_t *var, lv_anim_exec_xcb_t exec,
                    int lvl, uint32_t rgb);
void ui3_tween_step(ui3_tween_t *tw, int32_t v);
/* ui3_set_selected() plus, when animate, the 14.3 ring fade-in:
 * outline_opa 0 -> 100 % over 200 ms (local style on obj, var = obj). */
void ui3_set_selected_fade(lv_obj_t *obj, bool selected, bool animate);
/* One-shot translate_x from `from` px back to 0, ease-out (var = obj). */
void ui3_nudge_x(lv_obj_t *obj, int from, uint32_t ms);

/* ------------------------------------------------------------------------- */
/* UI v3 (docs/UI_V3_SPEC.md section 3)                                      */
/* ------------------------------------------------------------------------- */

#define UI3_BG 0x0D0F12         /* screen background            */
#define UI3_SURFACE 0x16191E    /* tiles, panels, chips          */
#define UI3_SURFACE_2 0x1E2229  /* buttons inside panels         */
#define UI3_SURFACE_3 0x262B33  /* selected row, slider track    */
#define UI3_BORDER 0x2A2F37     /* 1 px borders                  */
#define UI3_RING 0x4A505A       /* unselected radio / empty dot  */
#define UI3_TEXT 0xF3F2EF       /* primary text, selection ring  */
#define UI3_MUTED 0xA3A9B2      /* secondary text                */
#define UI3_DIM 0x858C96        /* off-state text, chevrons      */
#define UI3_OK 0x4ADE80
#define UI3_WARN 0xFBBF24
#define UI3_ERR 0xF87171
#define UI3_ERR_BG 0x1C1416     /* offline card                  */
#define UI3_ERR_BORDER 0x5B2A2E
#define UI3_WARN_BG 0x2A2416    /* running timer chip            */
#define UI3_ERR_ICON 0x2E1A1D   /* offline card icon disc        */
#define UI3_SCRIM 0x050608      /* modal scrim (Apps sheet)      */

/* Shared v3 styles. Initialised once by ui_theme_v3_init() and never freed;
 * attach them with lv_obj_add_style() instead of per-object local styles. */
extern lv_style_t ui3_st_panel;       /* surface, 1 px border, radius 24  */
extern lv_style_t ui3_st_chip;        /* pill chip, pad hor 16            */
extern lv_style_t ui3_st_btn;         /* surface 2 button, radius 16      */
extern lv_style_t ui3_st_pressed;     /* add with LV_STATE_PRESSED        */
extern lv_style_t ui3_st_sel_ring;    /* 2 px outline selection ring      */
extern lv_style_t ui3_st_caps;        /* small caps label                 */
extern lv_style_t ui3_st_transparent; /* invisible container              */

/* Idempotent; the helpers below call it themselves. */
void ui_theme_v3_init(void);

/* v3 objects start from lv_obj_remove_style_all(): the default theme's card
 * style (padding, border_post, scrollbars, transitions) never applies. All
 * of them are non-scrollable. Panels are not clickable; buttons are. */
lv_obj_t *ui3_panel(lv_obj_t *parent, int x, int y, int w, int h, int radius);
lv_obj_t *ui3_button(lv_obj_t *parent, int x, int y, int w, int h, int radius,
                     const char *text, const lv_font_t *font,
                     lv_obj_t **out_label);
lv_obj_t *ui3_label(lv_obj_t *parent, const char *text, const lv_font_t *font,
                    uint32_t color, int x, int y);
lv_obj_t *ui3_caps(lv_obj_t *parent, const char *text, int x, int y);
/* Selection ring on/off. Call it only when the selection changes. */
void ui3_set_selected(lv_obj_t *obj, bool selected);

/* Bare object: no theme styles, not clickable, not scrollable. */
lv_obj_t *ui3_plain(lv_obj_t *parent, int x, int y, int w, int h);
/* Filled circle (radius circle, opaque bg). */
lv_obj_t *ui3_dot(lv_obj_t *parent, int x, int y, int size, uint32_t hex);
/* Clickable pill chip (ui3_st_chip + pressed), h 52, content width, laying
 * out its children in a centered row with an 8 px gap. */
#define UI3_CHIP_H 52
lv_obj_t *ui3_chip(lv_obj_t *parent, lv_event_cb_t cb, void *user_data);

/* Let children draw up to `extent` px outside obj (selection rings,
 * outlines). LVGL clips children to the parent's coords plus the parent's
 * own ext draw size, so OVERFLOW_VISIBLE alone does nothing for a plain
 * container; this sets both. */
#define UI3_RING_EXTENT 6
void ui3_overflow(lv_obj_t *obj, int extent);

/* Change-only setters: each compares with the current value first, so a
 * repeated call never invalidates or allocates. */
void ui3_show(lv_obj_t *obj, bool visible);
void ui3_set_clickable(lv_obj_t *obj, bool clickable);
void ui3_set_bg(lv_obj_t *obj, uint32_t hex);
void ui3_set_bg_opa(lv_obj_t *obj, lv_opa_t opa);
void ui3_set_border_color(lv_obj_t *obj, uint32_t hex);
void ui3_set_border_width(lv_obj_t *obj, int width);
void ui3_set_text_color(lv_obj_t *obj, uint32_t hex);
void ui3_set_opa(lv_obj_t *obj, lv_opa_t opa);

uint32_t ui3_hex(lv_color_t c);
/* Channel-wise a * pct_a % + b * (100 - pct_a) %. */
uint32_t ui3_mix(uint32_t a, uint32_t b, int pct_a);

/*
 * Level fill for a rounded panel (spec 5.2), three opaque parts that never
 * need clipping. w x h_max is the panel's inner area, r its inner radius:
 *   cap_bottom  pill of height min(h, 2r); below 2r it is inset by
 *               r - hc / 2 per side so its corners stay inside the panel's
 *               rounded bottom corners
 *   body        square, from the fill top (top + r while cap_top shows) down
 *               to h_max - r; shown when h > 2r
 *   cap_top     pill of height 2r at the fill top; shown when h > h_max - r
 * The 3 px accent line (border side top) sits on the topmost part; below
 * 8 px the cap takes the accent color instead.
 */
typedef struct {
    lv_obj_t *cap_bottom;
    lv_obj_t *body;
    lv_obj_t *cap_top;
    int w;
    int h_max;
    int r;
    int h; /* -1 until the first ui3_fill_set() */
    uint32_t rgb;
    uint32_t accent;
} ui3_fill_t;

void ui3_fill_create(ui3_fill_t *f, lv_obj_t *parent, int w, int h_max, int r);
void ui3_fill_set(ui3_fill_t *f, int h, uint32_t rgb, uint32_t accent);

/* Invisible vertical 0..100 slider covering a fill (all parts transparent,
 * no extra click area, no scroll chaining). */
lv_obj_t *ui3_level_slider(lv_obj_t *parent, int w, int h);
