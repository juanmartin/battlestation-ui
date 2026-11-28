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

/* Procedural, preallocated weather icon. set() only shows/hides and moves
 * existing children; it never allocates or deletes objects. */
lv_obj_t *ui_theme_weather_icon_create(lv_obj_t *parent, int x, int y, int size);
void ui_theme_weather_icon_set(lv_obj_t *icon, const char *condition,
                               uint32_t tick);

/* Procedural 4-bar Wi-Fi signal meter. */
lv_obj_t *ui_theme_wifi_bars_create(lv_obj_t *parent, int x, int y);
void ui_theme_wifi_bars_set(lv_obj_t *bars, bool connected, int rssi);

/* Procedural per-panel light fixture orb (0 quincho, 1 living, 2 cuarto,
 * 3 DJ). */
lv_obj_t *ui_theme_fixture_icon_create(lv_obj_t *parent, int index, int x,
                                       int y, int size);
void ui_theme_fixture_icon_set(lv_obj_t *orb, bool on, const uint8_t rgb[3]);
