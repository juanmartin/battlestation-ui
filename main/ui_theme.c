#include "ui_theme.h"

#include <string.h>

/* ------------------------------------------------------------------------- */
/* Base widgets                                                              */
/* ------------------------------------------------------------------------- */

lv_obj_t *ui_theme_card(lv_obj_t *parent, int x, int y, int w, int h)
{
    lv_obj_t *card = lv_obj_create(parent);
    lv_obj_set_pos(card, x, y);
    lv_obj_set_size(card, w, h);
    lv_obj_remove_flag(card, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(card, lv_color_hex(0x161F2C), 0);
    lv_obj_set_style_bg_grad_color(card, lv_color_hex(0x0F151E), 0);
    lv_obj_set_style_bg_grad_dir(card, LV_GRAD_DIR_VER, 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(card, 1, 0);
    lv_obj_set_style_border_color(card, lv_color_hex(UI_COLOR_BORDER), 0);
    lv_obj_set_style_radius(card, 16, 0);
    /* NOTE: LVGL 9.5's clip_corner path explodes the draw-task list on this
     * display (LVGL task never returns from the first frame), so corner
     * clipping is done by insetting the accent bar and inner glow instead. */
    lv_obj_set_style_shadow_width(card, 14, 0);
    lv_obj_set_style_shadow_ofs_y(card, 5, 0);
    lv_obj_set_style_shadow_color(card, lv_color_hex(0x000000), 0);
    lv_obj_set_style_shadow_opa(card, LV_OPA_40, 0);
    lv_obj_set_style_pad_all(card, 0, 0);
    return card;
}

lv_obj_t *ui_theme_label(lv_obj_t *parent, const char *text, const lv_font_t *font,
                         uint32_t color, int x, int y)
{
    lv_obj_t *label = lv_label_create(parent);
    lv_label_set_text(label, text);
    lv_obj_set_style_text_font(label, font, 0);
    lv_obj_set_style_text_color(label, lv_color_hex(color), 0);
    lv_obj_set_pos(label, x, y);
    return label;
}

/* ------------------------------------------------------------------------- */
/* Pills, accent bars and icon badges                                        */
/* ------------------------------------------------------------------------- */

static void pill_fit(lv_obj_t *pill, const char *text)
{
    if (pill == NULL || text == NULL) {
        return;
    }
    lv_point_t size = { 0, 0 };
    lv_text_get_size(&size, text, &lv_font_montserrat_14, 0, 0, LV_COORD_MAX,
                     LV_TEXT_FLAG_NONE);
    lv_obj_set_width(pill, size.x + 20);
}

lv_obj_t *ui_theme_pill(lv_obj_t *parent, const char *text, uint32_t bg_hex,
                        uint32_t border_hex, uint32_t text_hex, int x, int y,
                        int h, lv_obj_t **out_label)
{
    lv_obj_t *pill = lv_obj_create(parent);
    lv_obj_set_pos(pill, x, y);
    lv_obj_set_height(pill, h);
    lv_obj_remove_flag(pill, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(pill, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_bg_color(pill, lv_color_hex(bg_hex), 0);
    lv_obj_set_style_bg_opa(pill, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(pill, 1, 0);
    lv_obj_set_style_border_color(pill, lv_color_hex(border_hex), 0);
    lv_obj_set_style_radius(pill, h / 2, 0);
    lv_obj_set_style_pad_all(pill, 0, 0);

    lv_obj_t *label = ui_theme_label(pill, text, &lv_font_montserrat_14,
                                     text_hex, 0, 0);
    lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_center(label);

    pill_fit(pill, text);
    if (out_label != NULL) {
        *out_label = label;
    }
    return pill;
}

void ui_theme_pill_set(lv_obj_t *pill, lv_obj_t *label, const char *text,
                       uint32_t bg_hex, uint32_t border_hex, uint32_t text_hex)
{
    if (pill == NULL) {
        return;
    }
    if (label != NULL && text != NULL) {
        const char *current = lv_label_get_text(label);
        if (current == NULL || strcmp(current, text) != 0) {
            lv_label_set_text(label, text);
        }
        pill_fit(pill, text);
        lv_obj_set_style_text_color(label, lv_color_hex(text_hex), 0);
    }
    lv_obj_set_style_bg_color(pill, lv_color_hex(bg_hex), 0);
    lv_obj_set_style_border_color(pill, lv_color_hex(border_hex), 0);
}

lv_obj_t *ui_theme_accent_bar(lv_obj_t *card, uint32_t color_hex)
{
    lv_obj_t *bar = lv_obj_create(card);
    /* Inset so the straight bar never pokes past the card's 16 px corners. */
    const int card_w = lv_obj_get_width(card);
    const int inset = card_w > 64 ? 16 : 4;
    lv_obj_set_pos(bar, inset, 0);
    lv_obj_set_size(bar, card_w - inset * 2, 4);
    lv_obj_remove_flag(bar, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(bar, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_bg_color(bar, lv_color_hex(color_hex), 0);
    lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(bar, 0, 0);
    lv_obj_set_style_radius(bar, 2, 0);
    lv_obj_set_style_pad_all(bar, 0, 0);
    return bar;
}

lv_obj_t *ui_theme_icon_badge(lv_obj_t *parent, int x, int y, int size,
                              uint32_t accent_hex, const char *symbol_or_text,
                              const lv_font_t *font, lv_obj_t **out_label)
{
    const uint8_t r = (uint8_t)((accent_hex >> 16) & 0xffu);
    const uint8_t g = (uint8_t)((accent_hex >> 8) & 0xffu);
    const uint8_t b = (uint8_t)(accent_hex & 0xffu);

    lv_obj_t *badge = lv_obj_create(parent);
    lv_obj_set_pos(badge, x, y);
    lv_obj_set_size(badge, size, size);
    lv_obj_remove_flag(badge, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(badge, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_bg_color(badge,
                              lv_color_make((uint8_t)(r / 5u), (uint8_t)(g / 5u),
                                            (uint8_t)(b / 5u)),
                              0);
    lv_obj_set_style_bg_opa(badge, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(badge, 1, 0);
    lv_obj_set_style_border_color(badge, lv_color_hex(accent_hex), 0);
    lv_obj_set_style_radius(badge, size >= 56 ? 18 : 12, 0);
    lv_obj_set_style_shadow_width(badge, 16, 0);
    lv_obj_set_style_shadow_color(badge, lv_color_hex(accent_hex), 0);
    lv_obj_set_style_shadow_opa(badge, LV_OPA_40, 0);
    lv_obj_set_style_pad_all(badge, 0, 0);

    lv_obj_t *label = ui_theme_label(badge, symbol_or_text, font, accent_hex,
                                     0, 0);
    lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_center(label);

    if (out_label != NULL) {
        *out_label = label;
    }
    return badge;
}

/* ------------------------------------------------------------------------- */
/* Kelvin -> RGB                                                             */
/* ------------------------------------------------------------------------- */

void ui_theme_kelvin_to_rgb(int kelvin, uint8_t out_rgb[3])
{
    static const uint8_t warm[3] = { 255, 182, 110 };
    static const uint8_t neutral[3] = { 255, 240, 225 };
    static const uint8_t cool[3] = { 205, 232, 255 };

    if (out_rgb == NULL) {
        return;
    }
    if (kelvin < 2700) {
        kelvin = 2700;
    } else if (kelvin > 6500) {
        kelvin = 6500;
    }

    if (kelvin <= 4650) {
        const int span = 4650 - 2700;
        const int pos = kelvin - 2700;
        for (int i = 0; i < 3; i++) {
            out_rgb[i] = (uint8_t)(warm[i] +
                                   ((int)neutral[i] - (int)warm[i]) * pos / span);
        }
    } else {
        const int span = 6500 - 4650;
        const int pos = kelvin - 4650;
        for (int i = 0; i < 3; i++) {
            out_rgb[i] = (uint8_t)(neutral[i] +
                                   ((int)cool[i] - (int)neutral[i]) * pos / span);
        }
    }
}

/* ------------------------------------------------------------------------- */
/* Procedural weather icon                                                   */
/* ------------------------------------------------------------------------- */

/* Seven shapes cover every condition: a weather view full of icons (1 hero +
 * 6 hourly + 7 daily) used to allocate 308 objects just for the glyphs. */
enum {
    WX_SUN_OR_MOON = 0, /* Sun disc (amber) or Moon disc (sky blue) */
    WX_MOON_CUT,        /* Crescent cutout or sun halo ring */
    WX_CLOUD_BACK,      /* Back cloud pill */
    WX_CLOUD_MAIN,      /* Main white cloud pill */
    WX_CLOUD_PUFF,      /* Top cloud dome circle */
    WX_PRECIP_A,        /* Raindrop 1 / Lightning bolt / Wind bar 1 */
    WX_PRECIP_B,        /* Raindrop 2 / Lightning core / Wind bar 2 */
    WX_CHILD_COUNT,     /* 7 children total instead of 21! */
};

static lv_obj_t *wx_shape(lv_obj_t *parent, int x, int y, int w, int h,
                          int radius, uint32_t color)
{
    if (w < 1) {
        w = 1;
    }
    if (h < 1) {
        h = 1;
    }
    /* One shared style for the invariants; only color and radius stay local.
     * The weather view builds ~300 of these shapes, so keeping the per-object
     * style list short saves tens of KB of internal RAM. */
    static lv_style_t shape_style;
    static bool shape_style_ready;
    if (!shape_style_ready) {
        lv_style_init(&shape_style);
        lv_style_set_bg_opa(&shape_style, LV_OPA_COVER);
        lv_style_set_border_width(&shape_style, 0);
        lv_style_set_pad_all(&shape_style, 0);
        shape_style_ready = true;
    }

    lv_obj_t *shape = lv_obj_create(parent);
    lv_obj_set_pos(shape, x, y);
    lv_obj_set_size(shape, w, h);
    lv_obj_remove_flag(shape, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(shape, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_style(shape, &shape_style, 0);
    lv_obj_set_style_bg_color(shape, lv_color_hex(color), 0);
    lv_obj_set_style_radius(shape, radius, 0);
    return shape;
}

static void wx_show(lv_obj_t *obj, bool visible)
{
    if (visible) {
        lv_obj_remove_flag(obj, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(obj, LV_OBJ_FLAG_HIDDEN);
    }
}

lv_obj_t *ui_theme_weather_icon_create(lv_obj_t *parent, int x, int y, int size)
{
    if (size < 24) {
        size = 24;
    }

    lv_obj_t *icon = lv_obj_create(parent);
    lv_obj_set_pos(icon, x, y);
    lv_obj_set_size(icon, size, size);
    lv_obj_remove_flag(icon, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(icon, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_bg_opa(icon, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(icon, 0, 0);
    lv_obj_set_style_radius(icon, 0, 0);
    lv_obj_set_style_pad_all(icon, 0, 0);

    const int s = size;
    const int cloud_radius = s * 11 / 100;

    /* Sun disc / moon disc. */
    wx_shape(icon, s * 24 / 100, s * 16 / 100, s * 38 / 100, s * 38 / 100,
             LV_RADIUS_CIRCLE, 0xFBBF24);
    /* Crescent cutout (moon) or halo ring (sun); recolored per condition. */
    wx_shape(icon, s * 32 / 100, s * 10 / 100, s * 38 / 100, s * 38 / 100,
             LV_RADIUS_CIRCLE, UI_COLOR_CARD);

    /* Cloud: a back slate pill, the white main pill and one dome. */
    wx_shape(icon, s * 8 / 100, s * 44 / 100, s * 46 / 100, s * 22 / 100,
             cloud_radius, 0x64748B);
    wx_shape(icon, s * 30 / 100, s * 46 / 100, s * 56 / 100, s * 24 / 100,
             cloud_radius, 0xE2E8F0);
    wx_shape(icon, s * 36 / 100, s * 32 / 100, s * 28 / 100, s * 28 / 100,
             LV_RADIUS_CIRCLE, 0xE2E8F0);

    /* Precipitation / wind placeholders; ui_theme_weather_icon_set() resizes
     * and recolors them for rain, lightning, wind and fog. */
    wx_shape(icon, s * 36 / 100, s * 74 / 100, s * 4 / 100, s * 11 / 100,
             s * 2 / 100, 0x38BDF8);
    wx_shape(icon, s * 54 / 100, s * 74 / 100, s * 4 / 100, s * 11 / 100,
             s * 2 / 100, 0x38BDF8);

    ui_theme_weather_icon_set(icon, "sunny", 0);
    return icon;
}

void ui_theme_weather_icon_set(lv_obj_t *icon, const char *condition,
                               uint32_t tick)
{
    if (icon == NULL) {
        return;
    }
    if (lv_obj_get_child_count(icon) < WX_CHILD_COUNT) {
        return;
    }
    if (condition == NULL) {
        condition = "";
    }

    bool sun = false;
    bool moon = false;
    bool clouds = false;
    bool rain = false;
    bool bolt = false;
    bool wind = false;
    bool fog = false;

    if (strcmp(condition, "sunny") == 0 || strcmp(condition, "clear") == 0) {
        sun = true;
    } else if (strcmp(condition, "clear-night") == 0) {
        moon = true;
    } else if (strcmp(condition, "partlycloudy") == 0) {
        sun = true;
        clouds = true;
    } else if (strcmp(condition, "cloudy") == 0) {
        clouds = true;
    } else if (strcmp(condition, "rainy") == 0 ||
               strcmp(condition, "pouring") == 0 ||
               strcmp(condition, "snowy") == 0 ||
               strcmp(condition, "snowy-rainy") == 0 ||
               strcmp(condition, "hail") == 0) {
        clouds = true;
        rain = true;
    } else if (strcmp(condition, "lightning") == 0) {
        clouds = true;
        bolt = true;
    } else if (strcmp(condition, "lightning-rainy") == 0) {
        clouds = true;
        bolt = true;
        rain = true;
    } else if (strcmp(condition, "windy") == 0 ||
               strcmp(condition, "windy-variant") == 0) {
        clouds = true;
        wind = true;
    } else if (strcmp(condition, "fog") == 0) {
        clouds = true;
        fog = true;
    } else if (condition[0] != '\0') {
        clouds = true;
    }

    /* The style width is valid right after creation; the coords only after
     * the first layout pass, so an icon set before that would be drawn at
     * the 24 px minimum. */
    int s = (int)lv_obj_get_style_width(icon, LV_PART_MAIN);
    if (LV_COORD_IS_SPEC(s)) {
        s = lv_obj_get_width(icon);
    }
    if (s < 24) {
        s = 24;
    }
    const int moon_d = s * 38 / 100;
    const int cut_d = s * 38 / 100;
    const int halo_d = s * 46 / 100;

    lv_obj_t *sun_moon = lv_obj_get_child(icon, WX_SUN_OR_MOON);
    lv_obj_t *cut = lv_obj_get_child(icon, WX_MOON_CUT);

    /* Sun disc or moon disc. The cut shape doubles as the sun's halo ring. */
    wx_show(sun_moon, sun || moon);
    if (sun) {
        lv_obj_set_pos(sun_moon, s * 24 / 100, s * 16 / 100);
        lv_obj_set_size(sun_moon, s * 38 / 100, s * 38 / 100);
        lv_obj_set_style_bg_color(sun_moon, lv_color_hex(0xFBBF24), 0);
    } else if (moon) {
        lv_obj_set_pos(sun_moon, s * 22 / 100, s * 14 / 100);
        lv_obj_set_size(sun_moon, moon_d, moon_d);
        lv_obj_set_style_bg_color(sun_moon, lv_color_hex(0x38BDF8), 0);
    }

    wx_show(cut, sun || moon);
    if (sun) {
        lv_obj_set_pos(cut, s * 20 / 100, s * 12 / 100);
        lv_obj_set_size(cut, halo_d, halo_d);
        lv_obj_set_style_bg_opa(cut, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(cut, s / 28 > 1 ? s / 28 : 1, 0);
        lv_obj_set_style_border_color(cut, lv_color_hex(0xFBBF24), 0);
    } else if (moon) {
        /* Opaque cutout painted in the parent's own background color. */
        const lv_color_t parent_bg =
            lv_obj_get_style_bg_color(lv_obj_get_parent(icon), LV_PART_MAIN);
        const uint32_t cut_hex = ((uint32_t)parent_bg.red << 16) |
                                 ((uint32_t)parent_bg.green << 8) |
                                 (uint32_t)parent_bg.blue;
        lv_obj_set_pos(cut, s * 32 / 100, s * 10 / 100);
        lv_obj_set_size(cut, cut_d, cut_d);
        lv_obj_set_style_bg_opa(cut, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(cut, lv_color_hex(cut_hex), 0);
        lv_obj_set_style_border_width(cut, 0, 0);
    }

    /* Clouds. */
    for (int i = WX_CLOUD_BACK; i <= WX_CLOUD_PUFF; i++) {
        wx_show(lv_obj_get_child(icon, i), clouds);
    }

    /* Two shared shapes cover rain, lightning, wind and fog. */
    lv_obj_t *precip_a = lv_obj_get_child(icon, WX_PRECIP_A);
    lv_obj_t *precip_b = lv_obj_get_child(icon, WX_PRECIP_B);
    const bool precip_visible = rain || bolt || wind || fog;
    wx_show(precip_a, precip_visible);
    wx_show(precip_b, precip_visible);

    const int drop_w = s * 4 / 100 > 2 ? s * 4 / 100 : 2;
    const int drop_h = s * 11 / 100 > 4 ? s * 11 / 100 : 4;
    const int bar_h = s * 6 / 100 > 2 ? s * 6 / 100 : 2;
    if (rain) {
        lv_obj_set_size(precip_a, drop_w, drop_h);
        lv_obj_set_size(precip_b, drop_w, drop_h);
        lv_obj_set_style_radius(precip_a, drop_w / 2, 0);
        lv_obj_set_style_radius(precip_b, drop_w / 2, 0);
        lv_obj_set_style_bg_color(precip_a, lv_color_hex(0x38BDF8), 0);
        lv_obj_set_style_bg_color(precip_b, lv_color_hex(0x38BDF8), 0);
    } else if (bolt) {
        lv_obj_set_size(precip_a, s * 20 / 100, s * 24 / 100);
        lv_obj_set_size(precip_b, s * 5 / 100 > 2 ? s * 5 / 100 : 2,
                        s * 12 / 100);
        lv_obj_set_style_radius(precip_a, s * 5 / 100, 0);
        lv_obj_set_style_radius(precip_b, 2, 0);
        lv_obj_set_style_bg_color(precip_a, lv_color_hex(0xFBBF24), 0);
        lv_obj_set_style_bg_color(precip_b, lv_color_hex(0xFFF7D6), 0);
    } else {
        lv_obj_set_size(precip_a, s * 52 / 100, bar_h);
        lv_obj_set_size(precip_b, s * 50 / 100, bar_h);
        lv_obj_set_style_radius(precip_a, 3, 0);
        lv_obj_set_style_radius(precip_b, 3, 0);
        const uint32_t wind_hex = fog ? 0x94A3B8 : 0x22D3EE;
        lv_obj_set_style_bg_color(precip_a, lv_color_hex(wind_hex), 0);
        lv_obj_set_style_bg_color(precip_b, lv_color_hex(wind_hex), 0);
    }

    int bob = s / 100 + 1;
    if (bob > 2) {
        bob = 2;
    }
    const int dx = ((tick / 8u) & 1u) != 0u ? bob : -bob;

    lv_obj_t *child = lv_obj_get_child(icon, WX_CLOUD_BACK);
    lv_obj_set_pos(child, s * 8 / 100 + dx, s * 44 / 100);
    child = lv_obj_get_child(icon, WX_CLOUD_MAIN);
    lv_obj_set_pos(child, s * 30 / 100 - dx, s * 46 / 100);
    child = lv_obj_get_child(icon, WX_CLOUD_PUFF);
    lv_obj_set_pos(child, s * 36 / 100 - dx, s * 32 / 100);

    if (rain) {
        const int drop_x[2] = { 36, 56 };
        for (int i = 0; i < 2; i++) {
            const int step = (int)((tick / 3u + (uint32_t)i * 2u) % 4u);
            child = lv_obj_get_child(icon, WX_PRECIP_A + i);
            lv_obj_set_pos(child, s * drop_x[i] / 100,
                           s * 72 / 100 + step * (s / 40 > 0 ? s / 40 : 1));
        }
    } else if (bolt) {
        child = lv_obj_get_child(icon, WX_PRECIP_A);
        lv_obj_set_pos(child, s * 44 / 100, s * 60 / 100);
        child = lv_obj_get_child(icon, WX_PRECIP_B);
        lv_obj_set_pos(child, s * 50 / 100, s * 66 / 100);
    } else {
        const int wave = (int)((tick / 6u) % 3u) * bob;
        child = lv_obj_get_child(icon, WX_PRECIP_A);
        lv_obj_set_pos(child, s * 12 / 100 + wave, s * 72 / 100);
        child = lv_obj_get_child(icon, WX_PRECIP_B);
        lv_obj_set_pos(child, s * 36 / 100 - wave, s * 82 / 100);
    }
}

/* ------------------------------------------------------------------------- */
/* Procedural Wi-Fi bars                                                     */
/* ------------------------------------------------------------------------- */

lv_obj_t *ui_theme_wifi_bars_create(lv_obj_t *parent, int x, int y)
{
    lv_obj_t *bars = lv_obj_create(parent);
    lv_obj_set_pos(bars, x, y);
    lv_obj_set_size(bars, 25, 22);
    lv_obj_remove_flag(bars, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(bars, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_bg_opa(bars, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(bars, 0, 0);
    lv_obj_set_style_radius(bars, 0, 0);
    lv_obj_set_style_pad_all(bars, 0, 0);

    static const int heights[4] = { 6, 11, 16, 22 };
    for (int i = 0; i < 4; i++) {
        lv_obj_t *bar = lv_obj_create(bars);
        lv_obj_set_pos(bar, i * 7, 22 - heights[i]);
        lv_obj_set_size(bar, 4, heights[i]);
        lv_obj_remove_flag(bar, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_remove_flag(bar, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_style_bg_color(bar, lv_color_hex(0x263244), 0);
        lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(bar, 0, 0);
        lv_obj_set_style_radius(bar, 1, 0);
        lv_obj_set_style_pad_all(bar, 0, 0);
    }
    ui_theme_wifi_bars_set(bars, false, 0);
    return bars;
}

void ui_theme_wifi_bars_set(lv_obj_t *bars, bool connected, int rssi)
{
    if (bars == NULL) {
        return;
    }

    int active = 0;
    if (connected) {
        if (rssi >= -60) {
            active = 4;
        } else if (rssi >= -70) {
            active = 3;
        } else if (rssi >= -80) {
            active = 2;
        } else {
            active = 1;
        }
    }
    const uint32_t on_color =
        (connected && rssi <= -72) ? UI_COLOR_AMBER : UI_COLOR_GREEN;

    for (int i = 0; i < 4; i++) {
        lv_obj_t *bar = lv_obj_get_child(bars, i);
        if (bar == NULL) {
            continue;
        }
        /* Setting a style always invalidates; skip unchanged bars. */
        const lv_color_t want = lv_color_hex(i < active ? on_color : 0x263244);
        if (!lv_color_eq(lv_obj_get_style_bg_color(bar, LV_PART_MAIN), want)) {
            lv_obj_set_style_bg_color(bar, want, 0);
        }
    }
}

/* ------------------------------------------------------------------------- */
/* Procedural light fixture icons                                            */
/* ------------------------------------------------------------------------- */

enum {
    FIX_ROLE_FILL = 1,
    FIX_ROLE_RING,
    FIX_ROLE_MUTED,
};

static int fixture_pct(int size, int pct)
{
    return (size * pct + 50) / 100;
}

static lv_obj_t *fixture_shape(lv_obj_t *orb, int x, int y, int w, int h,
                               int radius, int role, bool filled)
{
    lv_obj_t *shape = lv_obj_create(orb);
    lv_obj_set_pos(shape, x, y);
    lv_obj_set_size(shape, w, h);
    lv_obj_remove_flag(shape, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(shape, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_bg_color(shape, lv_color_hex(0x64748B), 0);
    lv_obj_set_style_bg_opa(shape, filled ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(shape, role == FIX_ROLE_RING ? 2 : 0, 0);
    lv_obj_set_style_border_color(shape, lv_color_hex(0x64748B), 0);
    lv_obj_set_style_radius(shape, radius, 0);
    lv_obj_set_style_pad_all(shape, 0, 0);
    lv_obj_set_user_data(shape, (void *)(intptr_t)role);
    return shape;
}

lv_obj_t *ui_theme_fixture_icon_create(lv_obj_t *parent, int index, int x,
                                       int y, int size)
{
    if (size < 24) {
        size = 24;
    }
    lv_obj_t *orb = lv_obj_create(parent);
    lv_obj_set_pos(orb, x, y);
    lv_obj_set_size(orb, size, size);
    lv_obj_remove_flag(orb, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(orb, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_bg_color(orb, lv_color_hex(UI_COLOR_CARD_ALT), 0);
    lv_obj_set_style_bg_opa(orb, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(orb, 1, 0);
    lv_obj_set_style_border_color(orb, lv_color_hex(0x2A3748), 0);
    lv_obj_set_style_radius(orb, size * 13 / 46, 0);
    lv_obj_set_style_pad_all(orb, 0, 0);

    const int s = size;
    if (index == 0) {
        const int d = fixture_pct(s, 22);
        const int gap = fixture_pct(s, 8);
        const int start = (s - (2 * d + gap)) / 2;
        fixture_shape(orb, start, start, d, d, LV_RADIUS_CIRCLE,
                      FIX_ROLE_FILL, true);
        fixture_shape(orb, start + d + gap, start, d, d, LV_RADIUS_CIRCLE,
                      FIX_ROLE_FILL, true);
        fixture_shape(orb, start, start + d + gap, d, d, LV_RADIUS_CIRCLE,
                      FIX_ROLE_FILL, true);
        fixture_shape(orb, start + d + gap, start + d + gap, d, d,
                      LV_RADIUS_CIRCLE, FIX_ROLE_FILL, true);
    } else if (index == 1) {
        const int w = fixture_pct(s, 26);
        const int h = fixture_pct(s, 35);
        const int top = fixture_pct(s, 21);
        const int x1 = fixture_pct(s, 18);
        const int x2 = fixture_pct(s, 56);
        const int stem_w = fixture_pct(s, 9);
        const int stem_h = fixture_pct(s, 17);
        fixture_shape(orb, x1, top, w, h, w / 2, FIX_ROLE_FILL, true);
        fixture_shape(orb, x2, top, w, h, w / 2, FIX_ROLE_FILL, true);
        fixture_shape(orb, x1 + w / 2 - 1, top + h, stem_w, stem_h, 1,
                      FIX_ROLE_MUTED, true);
        fixture_shape(orb, x2 + w / 2 - 1, top + h, stem_w, stem_h, 1,
                      FIX_ROLE_MUTED, true);
    } else if (index == 2) {
        const int d = fixture_pct(s, 39);
        const int base_w = fixture_pct(s, 30);
        fixture_shape(orb, (s - d) / 2, fixture_pct(s, 16), d, d,
                      LV_RADIUS_CIRCLE, FIX_ROLE_FILL, true);
        fixture_shape(orb, (s - base_w) / 2, fixture_pct(s, 61), base_w,
                      fixture_pct(s, 10), 2, FIX_ROLE_MUTED, true);
    } else {
        const int d = fixture_pct(s, 39);
        const int core = fixture_pct(s, 13);
        const int ring = (s - d) / 2;
        fixture_shape(orb, ring, fixture_pct(s, 21), d, d, LV_RADIUS_CIRCLE,
                      FIX_ROLE_RING, false);
        fixture_shape(orb, (s - core) / 2, (s - core) / 2, core, core,
                      LV_RADIUS_CIRCLE, FIX_ROLE_FILL, true);
    }

    const uint8_t off_rgb[3] = { 0, 0, 0 };
    ui_theme_fixture_icon_set(orb, false, off_rgb);
    return orb;
}

void ui_theme_fixture_icon_set(lv_obj_t *orb, bool on, const uint8_t rgb[3])
{
    if (orb == NULL) {
        return;
    }

    uint8_t r = 0;
    uint8_t g = 0;
    uint8_t b = 0;
    if (on && rgb != NULL) {
        r = rgb[0];
        g = rgb[1];
        b = rgb[2];
    }
    const uint32_t lit = ((uint32_t)r << 16) | ((uint32_t)g << 8) | b;
    const bool lit_visible =
        on && (r > 4 || g > 4 || b > 4);

    lv_obj_set_style_border_color(
        orb, lv_color_hex(lit_visible ? lit : (on ? 0x94A3B8 : 0x2A3748)), 0);
    /* No glow: a shadow costs a fresh blur buffer on every repaint (the
     * shadow cache is off) and FX recolor the orb several times a second.
     * The lit border and fill carry the color instead. */
    lv_obj_set_style_bg_color(orb,
                              lit_visible ? lv_color_make((uint8_t)(r / 5u),
                                                          (uint8_t)(g / 5u),
                                                          (uint8_t)(b / 5u))
                                          : lv_color_hex(UI_COLOR_CARD_ALT),
                              0);

    const uint32_t fill_color =
        lit_visible ? lit : (on ? 0x94A3B8 : 0x64748B);
    const uint32_t dim_r = (uint32_t)(r * 3u / 5u);
    const uint32_t dim_g = (uint32_t)(g * 3u / 5u);
    const uint32_t dim_b = (uint32_t)(b * 3u / 5u);
    const uint32_t muted_color =
        lit_visible ? ((dim_r << 16) | (dim_g << 8) | dim_b)
                    : (on ? 0x64748B : 0x475569);

    const uint32_t count = lv_obj_get_child_count(orb);
    for (uint32_t i = 0; i < count; i++) {
        lv_obj_t *shape = lv_obj_get_child(orb, i);
        if (shape == NULL) {
            continue;
        }
        const int role = (int)(intptr_t)lv_obj_get_user_data(shape);
        const uint32_t color = role == FIX_ROLE_MUTED ? muted_color : fill_color;
        if (role == FIX_ROLE_RING) {
            lv_obj_set_style_border_color(shape, lv_color_hex(color), 0);
        } else {
            lv_obj_set_style_bg_color(shape, lv_color_hex(color), 0);
        }
    }
}

/* ------------------------------------------------------------------------- */
/* UI v3 shared styles and helpers                                           */
/* ------------------------------------------------------------------------- */

lv_style_t ui3_st_panel;
lv_style_t ui3_st_chip;
lv_style_t ui3_st_btn;
lv_style_t ui3_st_pressed;
lv_style_t ui3_st_sel_ring;
lv_style_t ui3_st_caps;
lv_style_t ui3_st_transparent;

static bool s_v3_ready;

/* Every v3 surface is flat: no shadow, no gradient, no corner clipping. */
static void v3_flat(lv_style_t *style)
{
    lv_style_set_shadow_width(style, 0);
    lv_style_set_bg_grad_dir(style, LV_GRAD_DIR_NONE);
    lv_style_set_clip_corner(style, false);
}

void ui_theme_v3_init(void)
{
    if (s_v3_ready) {
        return;
    }
    s_v3_ready = true;

    lv_style_init(&ui3_st_panel);
    lv_style_set_bg_color(&ui3_st_panel, lv_color_hex(UI3_SURFACE));
    lv_style_set_bg_opa(&ui3_st_panel, LV_OPA_COVER);
    lv_style_set_border_width(&ui3_st_panel, 1);
    lv_style_set_border_color(&ui3_st_panel, lv_color_hex(UI3_BORDER));
    lv_style_set_border_opa(&ui3_st_panel, LV_OPA_COVER);
    lv_style_set_radius(&ui3_st_panel, 24);
    lv_style_set_pad_all(&ui3_st_panel, 0);
    lv_style_set_text_color(&ui3_st_panel, lv_color_hex(UI3_TEXT));
    v3_flat(&ui3_st_panel);

    lv_style_init(&ui3_st_chip);
    lv_style_set_bg_color(&ui3_st_chip, lv_color_hex(UI3_SURFACE));
    lv_style_set_bg_opa(&ui3_st_chip, LV_OPA_COVER);
    lv_style_set_border_width(&ui3_st_chip, 1);
    lv_style_set_border_color(&ui3_st_chip, lv_color_hex(UI3_BORDER));
    lv_style_set_border_opa(&ui3_st_chip, LV_OPA_COVER);
    lv_style_set_radius(&ui3_st_chip, LV_RADIUS_CIRCLE);
    lv_style_set_pad_hor(&ui3_st_chip, 16);
    lv_style_set_pad_ver(&ui3_st_chip, 0);
    lv_style_set_text_color(&ui3_st_chip, lv_color_hex(UI3_TEXT));
    v3_flat(&ui3_st_chip);

    lv_style_init(&ui3_st_btn);
    lv_style_set_bg_color(&ui3_st_btn, lv_color_hex(UI3_SURFACE_2));
    lv_style_set_bg_opa(&ui3_st_btn, LV_OPA_COVER);
    lv_style_set_border_width(&ui3_st_btn, 1);
    lv_style_set_border_color(&ui3_st_btn, lv_color_hex(UI3_BORDER));
    lv_style_set_border_opa(&ui3_st_btn, LV_OPA_COVER);
    lv_style_set_radius(&ui3_st_btn, 16);
    lv_style_set_pad_all(&ui3_st_btn, 0);
    lv_style_set_text_color(&ui3_st_btn, lv_color_hex(UI3_TEXT));
    v3_flat(&ui3_st_btn);

    lv_style_init(&ui3_st_pressed);
    lv_style_set_bg_color(&ui3_st_pressed, lv_color_hex(UI3_SURFACE_3));
    lv_style_set_bg_opa(&ui3_st_pressed, LV_OPA_COVER);

    lv_style_init(&ui3_st_sel_ring);
    lv_style_set_outline_width(&ui3_st_sel_ring, 2);
    lv_style_set_outline_color(&ui3_st_sel_ring, lv_color_hex(UI3_TEXT));
    lv_style_set_outline_opa(&ui3_st_sel_ring, LV_OPA_COVER);
    lv_style_set_outline_pad(&ui3_st_sel_ring, 2);

    lv_style_init(&ui3_st_caps);
    lv_style_set_text_font(&ui3_st_caps, &lv_font_montserrat_14);
    lv_style_set_text_color(&ui3_st_caps, lv_color_hex(UI3_MUTED));
    lv_style_set_text_letter_space(&ui3_st_caps, 1);

    lv_style_init(&ui3_st_transparent);
    lv_style_set_bg_opa(&ui3_st_transparent, LV_OPA_TRANSP);
    lv_style_set_border_width(&ui3_st_transparent, 0);
    lv_style_set_pad_all(&ui3_st_transparent, 0);
    lv_style_set_radius(&ui3_st_transparent, 0);
    lv_style_set_shadow_width(&ui3_st_transparent, 0);
}

/* A bare object: no theme styles, not scrollable, positioned and sized. */
static lv_obj_t *ui3_base(lv_obj_t *parent, int x, int y, int w, int h)
{
    ui_theme_v3_init();
    lv_obj_t *obj = lv_obj_create(parent);
    lv_obj_remove_style_all(obj);
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_pos(obj, x, y);
    lv_obj_set_size(obj, w, h);
    return obj;
}

lv_obj_t *ui3_panel(lv_obj_t *parent, int x, int y, int w, int h, int radius)
{
    lv_obj_t *panel = ui3_base(parent, x, y, w, h);
    lv_obj_remove_flag(panel, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_style(panel, &ui3_st_panel, 0);
    if (radius != 24) {
        lv_obj_set_style_radius(panel, radius, 0);
    }
    return panel;
}

lv_obj_t *ui3_button(lv_obj_t *parent, int x, int y, int w, int h, int radius,
                     const char *text, const lv_font_t *font,
                     lv_obj_t **out_label)
{
    lv_obj_t *btn = ui3_base(parent, x, y, w, h);
    lv_obj_add_flag(btn, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_style(btn, &ui3_st_btn, 0);
    lv_obj_add_style(btn, &ui3_st_pressed, LV_STATE_PRESSED);
    if (radius != 16) {
        lv_obj_set_style_radius(btn, radius, 0);
    }

    lv_obj_t *label = NULL;
    if (text != NULL) {
        /* The text color is inherited from the button style. */
        label = lv_label_create(btn);
        lv_label_set_text(label, text);
        if (font != NULL) {
            lv_obj_set_style_text_font(label, font, 0);
        }
        lv_obj_center(label);
    }
    if (out_label != NULL) {
        *out_label = label;
    }
    return btn;
}

lv_obj_t *ui3_label(lv_obj_t *parent, const char *text, const lv_font_t *font,
                    uint32_t color, int x, int y)
{
    ui_theme_v3_init();
    lv_obj_t *label = lv_label_create(parent);
    lv_label_set_text(label, text != NULL ? text : "");
    if (font != NULL) {
        lv_obj_set_style_text_font(label, font, 0);
    }
    lv_obj_set_style_text_color(label, lv_color_hex(color), 0);
    lv_obj_set_pos(label, x, y);
    return label;
}

lv_obj_t *ui3_caps(lv_obj_t *parent, const char *text, int x, int y)
{
    ui_theme_v3_init();
    lv_obj_t *label = lv_label_create(parent);
    lv_label_set_text(label, text != NULL ? text : "");
    lv_obj_add_style(label, &ui3_st_caps, 0);
    lv_obj_set_pos(label, x, y);
    return label;
}

void ui3_set_selected(lv_obj_t *obj, bool selected)
{
    if (obj == NULL) {
        return;
    }
    ui_theme_v3_init();
    /* Remove first so the style is never attached twice. */
    lv_obj_remove_style(obj, &ui3_st_sel_ring, 0);
    if (selected) {
        lv_obj_add_style(obj, &ui3_st_sel_ring, 0);
    }
}

/* ------------------------------------------------------------------------- */
/* v3 shared widgets and change-only setters                                 */
/* ------------------------------------------------------------------------- */

lv_obj_t *ui3_plain(lv_obj_t *parent, int x, int y, int w, int h)
{
    lv_obj_t *obj = lv_obj_create(parent);
    lv_obj_remove_style_all(obj);
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_pos(obj, x, y);
    lv_obj_set_size(obj, w, h);
    return obj;
}

lv_obj_t *ui3_dot(lv_obj_t *parent, int x, int y, int size, uint32_t hex)
{
    lv_obj_t *obj = ui3_plain(parent, x, y, size, size);
    lv_obj_set_style_radius(obj, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(obj, lv_color_hex(hex), 0);
    return obj;
}

static void ui3_ext_draw_cb(lv_event_t *e)
{
    lv_event_set_ext_draw_size(e,
                               (int32_t)(intptr_t)lv_event_get_user_data(e));
}

void ui3_overflow(lv_obj_t *obj, int extent)
{
    if (obj == NULL) {
        return;
    }
    lv_obj_add_flag(obj, LV_OBJ_FLAG_OVERFLOW_VISIBLE);
    lv_obj_add_event_cb(obj, ui3_ext_draw_cb, LV_EVENT_REFR_EXT_DRAW_SIZE,
                        (void *)(intptr_t)extent);
    lv_obj_refresh_ext_draw_size(obj);
}

lv_obj_t *ui3_chip(lv_obj_t *parent, lv_event_cb_t cb, void *user_data)
{
    ui_theme_v3_init();
    lv_obj_t *chip = lv_obj_create(parent);
    lv_obj_remove_style_all(chip);
    lv_obj_remove_flag(chip, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(chip, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_style(chip, &ui3_st_chip, 0);
    lv_obj_add_style(chip, &ui3_st_pressed, LV_STATE_PRESSED);
    lv_obj_set_size(chip, LV_SIZE_CONTENT, UI3_CHIP_H);
    lv_obj_set_flex_flow(chip, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(chip, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(chip, 8, 0);
    if (cb != NULL) {
        lv_obj_add_event_cb(chip, cb, LV_EVENT_CLICKED, user_data);
    }
    return chip;
}

uint32_t ui3_hex(lv_color_t c)
{
    return ((uint32_t)c.red << 16) | ((uint32_t)c.green << 8) | c.blue;
}

uint32_t ui3_mix(uint32_t a, uint32_t b, int pct_a)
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

void ui3_show(lv_obj_t *obj, bool visible)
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

void ui3_set_clickable(lv_obj_t *obj, bool clickable)
{
    if (obj == NULL ||
        lv_obj_has_flag(obj, LV_OBJ_FLAG_CLICKABLE) == clickable) {
        return;
    }
    if (clickable) {
        lv_obj_add_flag(obj, LV_OBJ_FLAG_CLICKABLE);
    } else {
        lv_obj_remove_flag(obj, LV_OBJ_FLAG_CLICKABLE);
    }
}

void ui3_set_bg(lv_obj_t *obj, uint32_t hex)
{
    if (obj != NULL &&
        ui3_hex(lv_obj_get_style_bg_color(obj, LV_PART_MAIN)) != hex) {
        lv_obj_set_style_bg_color(obj, lv_color_hex(hex), 0);
    }
}

void ui3_set_bg_opa(lv_obj_t *obj, lv_opa_t opa)
{
    if (obj != NULL && lv_obj_get_style_bg_opa(obj, LV_PART_MAIN) != opa) {
        lv_obj_set_style_bg_opa(obj, opa, 0);
    }
}

void ui3_set_border_color(lv_obj_t *obj, uint32_t hex)
{
    if (obj != NULL &&
        ui3_hex(lv_obj_get_style_border_color(obj, LV_PART_MAIN)) != hex) {
        lv_obj_set_style_border_color(obj, lv_color_hex(hex), 0);
    }
}

void ui3_set_border_width(lv_obj_t *obj, int width)
{
    if (obj != NULL &&
        lv_obj_get_style_border_width(obj, LV_PART_MAIN) != width) {
        lv_obj_set_style_border_width(obj, width, 0);
    }
}

void ui3_set_text_color(lv_obj_t *obj, uint32_t hex)
{
    if (obj != NULL &&
        ui3_hex(lv_obj_get_style_text_color(obj, LV_PART_MAIN)) != hex) {
        lv_obj_set_style_text_color(obj, lv_color_hex(hex), 0);
    }
}

void ui3_set_opa(lv_obj_t *obj, lv_opa_t opa)
{
    if (obj != NULL && lv_obj_get_style_opa(obj, LV_PART_MAIN) != opa) {
        lv_obj_set_style_opa(obj, opa, 0);
    }
}

#define UI3_FILL_ACCENT_W 3
#define UI3_FILL_ACCENT_MIN_H 8

static lv_obj_t *fill_part(lv_obj_t *parent, int w, int h_max, int radius)
{
    lv_obj_t *obj = ui3_plain(parent, 0, h_max, w, 1);
    lv_obj_set_style_radius(obj, radius, 0);
    lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, 0);
    lv_obj_set_style_border_side(obj, LV_BORDER_SIDE_TOP, 0);
    lv_obj_set_style_border_opa(obj, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(obj, 0, 0);
    lv_obj_add_flag(obj, LV_OBJ_FLAG_HIDDEN);
    return obj;
}

void ui3_fill_create(ui3_fill_t *f, lv_obj_t *parent, int w, int h_max, int r)
{
    memset(f, 0, sizeof(*f));
    f->w = w;
    f->h_max = h_max;
    f->r = r;
    f->h = -1;
    /* Later parts draw on top of earlier ones. */
    f->cap_bottom = fill_part(parent, w, h_max, r);
    f->body = fill_part(parent, w, h_max, 0);
    f->cap_top = fill_part(parent, w, h_max, r);
}

void ui3_fill_set(ui3_fill_t *f, int h, uint32_t rgb, uint32_t accent)
{
    if (f == NULL || f->cap_bottom == NULL) {
        return;
    }
    const int H = f->h_max;
    const int R = f->r;
    if (h < 0) {
        h = 0;
    } else if (h > H) {
        h = H;
    }
    if (h == f->h && rgb == f->rgb && accent == f->accent) {
        return;
    }
    f->h = h;
    f->rgb = rgb;
    f->accent = accent;

    const int top = H - h;
    const bool body_on = h > 2 * R;
    const bool cap_top_on = h > H - R;
    const bool tiny = h < UI3_FILL_ACCENT_MIN_H;

    ui3_show(f->cap_bottom, h > 0);
    if (h > 0) {
        const int hc = h < 2 * R ? h : 2 * R;
        const int inset = R - hc / 2;
        lv_obj_set_pos(f->cap_bottom, inset, H - hc);
        lv_obj_set_size(f->cap_bottom, f->w - 2 * inset, hc);
        ui3_set_bg(f->cap_bottom, tiny ? accent : rgb);
        ui3_set_border_width(f->cap_bottom,
                             (body_on || tiny) ? 0 : UI3_FILL_ACCENT_W);
        if (!body_on && !tiny) {
            ui3_set_border_color(f->cap_bottom, accent);
        }
    }

    ui3_show(f->body, body_on);
    if (body_on) {
        const int y = cap_top_on ? top + R : top;
        lv_obj_set_pos(f->body, 0, y);
        lv_obj_set_size(f->body, f->w, (H - R) - y);
        ui3_set_bg(f->body, rgb);
        ui3_set_border_width(f->body, cap_top_on ? 0 : UI3_FILL_ACCENT_W);
        if (!cap_top_on) {
            ui3_set_border_color(f->body, accent);
        }
    }

    ui3_show(f->cap_top, cap_top_on);
    if (cap_top_on) {
        lv_obj_set_pos(f->cap_top, 0, top);
        lv_obj_set_size(f->cap_top, f->w, 2 * R);
        ui3_set_bg(f->cap_top, rgb);
        ui3_set_border_width(f->cap_top, UI3_FILL_ACCENT_W);
        ui3_set_border_color(f->cap_top, accent);
    }
}

lv_obj_t *ui3_level_slider(lv_obj_t *parent, int w, int h)
{
    lv_obj_t *slider = lv_slider_create(parent);
    lv_obj_remove_style_all(slider);
    lv_obj_set_pos(slider, 0, 0);
    lv_obj_set_size(slider, w, h);
    lv_slider_set_orientation(slider, LV_SLIDER_ORIENTATION_VERTICAL);
    lv_slider_set_range(slider, 0, 100);
    lv_slider_set_value(slider, 0, LV_ANIM_OFF);
    lv_obj_set_ext_click_area(slider, 0);
    lv_obj_remove_flag(slider,
                       LV_OBJ_FLAG_SCROLL_CHAIN | LV_OBJ_FLAG_SCROLL_ON_FOCUS);
    return slider;
}
