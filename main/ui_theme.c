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
/* Motion gate and small animation helpers (spec section 14)                 */
/* ------------------------------------------------------------------------- */

static bool s_motion = true;

void ui3_motion_set(bool on)
{
    s_motion = on;
}

bool ui3_motion_on(void)
{
    return s_motion;
}

void ui3_anim_bg_opa(void *obj, int32_t v)
{
    lv_obj_set_style_bg_opa((lv_obj_t *)obj, (lv_opa_t)v, 0);
}

static void anim_x(void *obj, int32_t v)
{
    lv_obj_set_x((lv_obj_t *)obj, v);
}

static void anim_y(void *obj, int32_t v)
{
    lv_obj_set_y((lv_obj_t *)obj, v);
}

/* One looping animation on obj (R1: obj is the var and the only object the
 * callback touches). pingpong plays back over the same time. */
static void loop_start(lv_obj_t *obj, lv_anim_exec_xcb_t cb, int32_t from,
                       int32_t to, uint32_t ms, uint32_t delay, bool pingpong,
                       lv_anim_path_cb_t path, uint32_t repeat_delay)
{
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, obj);
    lv_anim_set_exec_cb(&a, cb);
    lv_anim_set_values(&a, from, to);
    lv_anim_set_duration(&a, ms);
    lv_anim_set_delay(&a, delay);
    if (pingpong) {
        lv_anim_set_reverse_duration(&a, ms);
    }
    lv_anim_set_repeat_delay(&a, repeat_delay);
    lv_anim_set_repeat_count(&a, LV_ANIM_REPEAT_INFINITE);
    lv_anim_set_path_cb(&a, path);
    lv_anim_start(&a);
}

void ui3_pulse_start(lv_obj_t *obj, lv_opa_t lo, lv_opa_t hi, uint32_t ms,
                     uint32_t delay)
{
    if (obj == NULL || lv_anim_get(obj, ui3_anim_bg_opa) != NULL) {
        return; /* R4: an armed pulse keeps running */
    }
    loop_start(obj, ui3_anim_bg_opa, hi, lo, ms, delay, true,
               lv_anim_path_ease_in_out, 0);
}

void ui3_pulse_stop(lv_obj_t *obj, lv_opa_t rest)
{
    if (obj == NULL) {
        return;
    }
    lv_anim_delete(obj, ui3_anim_bg_opa);
    if (lv_obj_get_style_bg_opa(obj, LV_PART_MAIN) != rest) {
        lv_obj_set_style_bg_opa(obj, rest, 0);
    }
}

/* a at t = 0 .. b at t = UI3_TWEEN_END, per channel. */
static uint32_t mix_tween(uint32_t a, uint32_t b, int32_t t)
{
    uint32_t out = 0;
    for (int shift = 0; shift <= 16; shift += 8) {
        const int32_t ca = (int32_t)((a >> shift) & 0xFFu);
        const int32_t cb = (int32_t)((b >> shift) & 0xFFu);
        out |= (uint32_t)(ca + (cb - ca) * t / UI3_TWEEN_END) << shift;
    }
    return out;
}

void ui3_tween_step(ui3_tween_t *tw, int32_t v)
{
    if (tw == NULL) {
        return;
    }
    if (v < 0) {
        v = 0;
    } else if (v > UI3_TWEEN_END) {
        v = UI3_TWEEN_END;
    }
    tw->lvl = tw->from_lvl + (tw->to_lvl - tw->from_lvl) * (int)v /
                                 UI3_TWEEN_END;
    tw->rgb = mix_tween(tw->from_rgb, tw->to_rgb, v);
}

void ui3_tween_jump(ui3_tween_t *tw, lv_obj_t *var, lv_anim_exec_xcb_t exec,
                    int lvl, uint32_t rgb)
{
    if (tw == NULL) {
        return;
    }
    if (var != NULL) {
        lv_anim_delete(var, exec);
    }
    tw->lvl = tw->from_lvl = tw->to_lvl = lvl;
    tw->rgb = tw->from_rgb = tw->to_rgb = rgb;
}

void ui3_tween_to(ui3_tween_t *tw, lv_obj_t *var, lv_anim_exec_xcb_t exec,
                  int lvl, uint32_t rgb, uint32_t ms)
{
    if (tw == NULL || var == NULL) {
        return;
    }
    lv_anim_delete(var, exec);
    tw->from_lvl = tw->lvl;
    tw->from_rgb = tw->rgb;
    tw->to_lvl = lvl;
    tw->to_rgb = rgb;

    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, var);
    lv_anim_set_exec_cb(&a, exec);
    lv_anim_set_values(&a, 0, UI3_TWEEN_END);
    lv_anim_set_duration(&a, ms);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_start(&a);
}

static void anim_outline_opa(void *obj, int32_t v)
{
    lv_obj_set_style_outline_opa((lv_obj_t *)obj, (lv_opa_t)v, 0);
}

void ui3_set_selected_fade(lv_obj_t *obj, bool selected, bool animate)
{
    if (obj == NULL) {
        return;
    }
    lv_anim_delete(obj, anim_outline_opa);
    (void)lv_obj_remove_local_style_prop(obj, LV_STYLE_OUTLINE_OPA, 0);
    ui3_set_selected(obj, selected);
    if (!selected || !animate) {
        return;
    }
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, obj);
    lv_anim_set_exec_cb(&a, anim_outline_opa);
    lv_anim_set_values(&a, LV_OPA_TRANSP, LV_OPA_COVER);
    lv_anim_set_duration(&a, 200);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_start(&a);
}

static void anim_translate_x(void *obj, int32_t v)
{
    lv_obj_set_style_translate_x((lv_obj_t *)obj, v, 0);
}

void ui3_nudge_x(lv_obj_t *obj, int from, uint32_t ms)
{
    if (obj == NULL) {
        return;
    }
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, obj);
    lv_anim_set_exec_cb(&a, anim_translate_x);
    lv_anim_set_values(&a, from, 0);
    lv_anim_set_duration(&a, ms);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_start(&a);
}

/* ------------------------------------------------------------------------- */
/* Procedural weather icon                                                   */
/* ------------------------------------------------------------------------- */

/* Children, in drawing order. The static icon (the forecast minis) has two
 * particles, the top-bar chip four, the weather hero six (7 / 9 / 11
 * children; spec 14.2 allows 7 / 9 / 14). Six is the most any condition
 * uses (lightning-rainy: bolt and core + 4 drops). A weather view full of
 * icons used to allocate 308 objects just for the glyphs, so the minis
 * stay at 7. */
enum {
    WX_DISC_A = 0, /* sun glow, or the moon disc */
    WX_DISC_B,     /* sun disc, or the moon's cutout */
    WX_CLOUD_BACK, /* back slate pill */
    WX_CLOUD_MAIN, /* main white pill */
    WX_CLOUD_PUFF, /* dome */
    WX_PART0,      /* rays, stars, drops, flakes, bolt, wind or fog bars */
};

#define WX_PARTS_STATIC 2
#define WX_PARTS_CHIP 4
#define WX_PARTS_HERO 6

/* Weather colours (icon artwork, kept here with the rest of the theme). */
#define WX_SUN 0xFBBF24
#define WX_GLOW 0xF59E0B
#define WX_MOON 0x38BDF8
#define WX_STAR 0xF1F5F9
#define WX_CLOUD_DARK 0x64748B
#define WX_CLOUD_LIGHT 0xE2E8F0
#define WX_RAIN 0x38BDF8
#define WX_SNOW 0xF1F5F9
#define WX_HAIL 0xBAE6FD
#define WX_BOLT 0xFBBF24
#define WX_BOLT_CORE 0xFFF7D6
#define WX_WIND 0x22D3EE
#define WX_FOG 0x94A3B8

typedef enum {
    WXC_NONE = 0,
    WXC_SUNNY,
    WXC_NIGHT,
    WXC_PARTLY,
    WXC_CLOUDY,
    WXC_RAINY,
    WXC_POURING,
    WXC_SNOWY,
    WXC_SNOWY_RAINY,
    WXC_HAIL,
    WXC_LIGHTNING,
    WXC_LIGHTNING_RAINY,
    WXC_WINDY,
    WXC_FOG,
    WXC_OTHER,
} wx_cond_t;

static wx_cond_t wx_parse(const char *c)
{
    static const struct {
        const char *name;
        wx_cond_t code;
    } k_conds[] = {
        {"sunny", WXC_SUNNY},
        {"clear", WXC_SUNNY},
        {"clear-night", WXC_NIGHT},
        {"partlycloudy", WXC_PARTLY},
        {"cloudy", WXC_CLOUDY},
        {"rainy", WXC_RAINY},
        {"pouring", WXC_POURING},
        {"snowy", WXC_SNOWY},
        {"snowy-rainy", WXC_SNOWY_RAINY},
        {"hail", WXC_HAIL},
        {"lightning", WXC_LIGHTNING},
        {"lightning-rainy", WXC_LIGHTNING_RAINY},
        {"windy", WXC_WINDY},
        {"windy-variant", WXC_WINDY},
        {"fog", WXC_FOG},
    };
    if (c == NULL || c[0] == '\0') {
        return WXC_NONE;
    }
    for (size_t i = 0; i < sizeof(k_conds) / sizeof(k_conds[0]); i++) {
        if (strcmp(c, k_conds[i].name) == 0) {
            return k_conds[i].code;
        }
    }
    return WXC_OTHER;
}

static lv_obj_t *wx_shape(lv_obj_t *parent)
{
    /* One shared style for the invariants; geometry, colour and opacity are
     * set by wx_put() for each condition. */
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
    lv_obj_remove_style_all(shape);
    lv_obj_remove_flag(shape, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(shape, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_style(shape, &shape_style, 0);
    lv_obj_add_flag(shape, LV_OBJ_FLAG_HIDDEN);
    return shape;
}

/* Percent of the icon size, at least `min` px. */
static int wx_pct(int s, int pct, int min)
{
    const int v = s * pct / 100;
    return v < min ? min : v;
}

/* A distance given at the 90 px hero size, scaled to this icon. */
static int wx_px(int s, int px90)
{
    const int v = px90 * s / 90;
    return v < 1 ? 1 : v;
}

static void wx_put(lv_obj_t *o, int x, int y, int w, int h, int radius,
                   uint32_t color, lv_opa_t opa)
{
    lv_obj_remove_flag(o, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_pos(o, x, y);
    lv_obj_set_size(o, w < 1 ? 1 : w, h < 1 ? 1 : h);
    lv_obj_set_style_radius(o, radius, 0);
    lv_obj_set_style_bg_color(o, lv_color_hex(color), 0);
    lv_obj_set_style_bg_opa(o, opa, 0);
}

/* A square shape centred on (cx, cy) percent. */
static void wx_disc(lv_obj_t *o, int s, int cx, int cy, int d_pct, int min,
                    uint32_t color, lv_opa_t opa)
{
    const int d = wx_pct(s, d_pct, min);
    wx_put(o, s * cx / 100 - d / 2, s * cy / 100 - d / 2, d, d,
           LV_RADIUS_CIRCLE, color, opa);
}

static lv_obj_t *wx_part(lv_obj_t *icon, int k)
{
    return lv_obj_get_child(icon, WX_PART0 + k);
}

static void wx_clouds(lv_obj_t *icon, int s)
{
    const int r = s * 11 / 100;
    wx_put(lv_obj_get_child(icon, WX_CLOUD_BACK), s * 8 / 100, s * 44 / 100,
           s * 46 / 100, s * 22 / 100, r, WX_CLOUD_DARK, LV_OPA_COVER);
    wx_put(lv_obj_get_child(icon, WX_CLOUD_MAIN), s * 30 / 100, s * 46 / 100,
           s * 56 / 100, s * 24 / 100, r, WX_CLOUD_LIGHT, LV_OPA_COVER);
    wx_put(lv_obj_get_child(icon, WX_CLOUD_PUFF), s * 36 / 100, s * 32 / 100,
           s * 28 / 100, s * 28 / 100, LV_RADIUS_CIRCLE, WX_CLOUD_LIGHT,
           LV_OPA_COVER);
}

/* Sun glow + disc centred at (cx, cy) %, with up to 4 rays (N, W, E, S). */
static void wx_sun(lv_obj_t *icon, int s, int cx, int cy, int d_pct,
                   int glow_pct, int rays)
{
    wx_disc(lv_obj_get_child(icon, WX_DISC_A), s, cx, cy, glow_pct, 6,
            WX_GLOW, LV_OPA_60);
    wx_disc(lv_obj_get_child(icon, WX_DISC_B), s, cx, cy, d_pct, 4, WX_SUN,
            LV_OPA_COVER);
    const int w = wx_pct(s, 5, 2);
    const int len = wx_pct(s, glow_pct >= 60 ? 12 : 8, 3);
    const int gap = wx_pct(s, glow_pct >= 60 ? 3 : 2, 1);
    const int reach = s * glow_pct / 200 + gap; /* centre to ray start */
    const int x = s * cx / 100;
    const int y = s * cy / 100;
    for (int k = 0; k < rays; k++) {
        lv_obj_t *ray = wx_part(icon, k);
        switch (k) {
        case 0: /* N */
            wx_put(ray, x - w / 2, y - reach - len, w, len, w / 2, WX_SUN,
                   LV_OPA_COVER);
            break;
        case 1: /* W */
            wx_put(ray, x - reach - len, y - w / 2, len, w, w / 2, WX_SUN,
                   LV_OPA_COVER);
            break;
        case 2: /* E */
            wx_put(ray, x + reach, y - w / 2, len, w, w / 2, WX_SUN,
                   LV_OPA_COVER);
            break;
        default: /* S */
            wx_put(ray, x - w / 2, y + reach, w, len, w / 2, WX_SUN,
                   LV_OPA_COVER);
            break;
        }
    }
}

static void wx_drop(lv_obj_t *o, int s, int cx, int y_pct)
{
    const int w = wx_pct(s, 4, 2);
    const int h = wx_pct(s, 11, 4);
    wx_put(o, s * cx / 100 - w / 2, s * y_pct / 100, w, h, w / 2, WX_RAIN,
           LV_OPA_COVER);
}

static void wx_flake(lv_obj_t *o, int s, int cx, int y_pct, uint32_t color,
                     int d_pct)
{
    const int d = wx_pct(s, d_pct, 3);
    wx_put(o, s * cx / 100 - d / 2, s * y_pct / 100, d, d, LV_RADIUS_CIRCLE,
           color, LV_OPA_COVER);
}

static void wx_bar(lv_obj_t *o, int s, int x_pct, int y_pct, int w_pct,
                   uint32_t color, lv_opa_t opa)
{
    wx_put(o, s * x_pct / 100, s * y_pct / 100, s * w_pct / 100,
           wx_pct(s, 6, 2), 3, color, opa);
}

/* How many particles each condition uses at this richness. */
typedef struct {
    int rays;
    int stars;
    int drops;
    int flakes;
    bool bolt;
    int bars;
} wx_counts_t;

static wx_counts_t wx_counts(wx_cond_t c, int parts)
{
    const bool hero = parts >= WX_PARTS_HERO;
    const bool chip = parts >= WX_PARTS_CHIP;
    wx_counts_t n = {0};
    switch (c) {
    case WXC_SUNNY:
        n.rays = chip ? 4 : 0;
        break;
    case WXC_PARTLY:
        n.rays = chip ? 2 : 0;
        break;
    case WXC_NIGHT:
        n.stars = hero ? 3 : 2;
        break;
    case WXC_RAINY:
        n.drops = hero ? 4 : chip ? 3 : 2;
        break;
    case WXC_POURING:
        n.drops = hero ? 5 : chip ? 3 : 2;
        break;
    case WXC_SNOWY:
    case WXC_HAIL:
        n.flakes = hero ? 3 : 2;
        break;
    case WXC_SNOWY_RAINY:
        n.drops = chip ? 2 : 1;
        n.flakes = chip ? 2 : 1;
        break;
    case WXC_LIGHTNING:
        n.bolt = true;
        break;
    case WXC_LIGHTNING_RAINY:
        n.bolt = true;
        n.drops = hero ? 4 : chip ? 2 : 0;
        break;
    case WXC_WINDY:
    case WXC_FOG:
        n.bars = hero ? 3 : 2;
        break;
    default:
        break;
    }
    return n;
}

/* Drop / flake x centres (%), by condition and count. */
static int wx_drop_x(wx_cond_t c, int count, int k)
{
    static const int rain4[] = {34, 46, 58, 70};
    static const int rain3[] = {36, 52, 68};
    static const int pour5[] = {30, 40, 50, 60, 70};
    static const int two[] = {36, 58};
    static const int bolt4[] = {26, 34, 72, 80};
    static const int bolt2[] = {30, 74};
    static const int mixed[] = {34, 58};
    if (c == WXC_LIGHTNING_RAINY) {
        return count >= 4 ? bolt4[k] : bolt2[k % 2];
    }
    if (c == WXC_SNOWY_RAINY) {
        return mixed[k % 2];
    }
    if (count >= 5) {
        return pour5[k];
    }
    if (count == 4) {
        return rain4[k];
    }
    if (count == 3) {
        return rain3[k];
    }
    return two[k % 2];
}

static int wx_flake_x(wx_cond_t c, int count, int k)
{
    static const int three[] = {36, 52, 68};
    static const int two[] = {40, 62};
    static const int mixed[] = {46, 70};
    if (c == WXC_SNOWY_RAINY) {
        return mixed[k % 2];
    }
    return count >= 3 ? three[k] : two[k % 2];
}

#define WX_FALL_Y 66 /* drops and flakes start at the cloud base (%)  */
#define WX_FALL 30   /* and fall 30 % of the icon height              */

/* The static pose for a condition: every child is placed, coloured and
 * shown or hidden, with no animation left on it. */
static void wx_pose(lv_obj_t *icon, wx_cond_t c, int s, const wx_counts_t *n)
{
    const uint32_t count = lv_obj_get_child_count(icon);
    for (uint32_t i = 0; i < count; i++) {
        lv_obj_t *child = lv_obj_get_child(icon, (int32_t)i);
        lv_anim_delete(child, NULL);
        lv_obj_add_flag(child, LV_OBJ_FLAG_HIDDEN);
    }
    if (c == WXC_NONE) {
        return;
    }

    if (c == WXC_SUNNY) {
        wx_sun(icon, s, 50, 50, 40, 60, n->rays);
        return;
    }
    if (c == WXC_NIGHT) {
        lv_obj_t *moon = lv_obj_get_child(icon, WX_DISC_A);
        lv_obj_t *cut = lv_obj_get_child(icon, WX_DISC_B);
        const int d = s * 38 / 100;
        wx_put(moon, s * 22 / 100, s * 14 / 100, d, d, LV_RADIUS_CIRCLE,
               WX_MOON, LV_OPA_COVER);
        /* Opaque cutout painted in the parent's own background color. */
        const lv_color_t bg =
            lv_obj_get_style_bg_color(lv_obj_get_parent(icon), LV_PART_MAIN);
        const uint32_t bg_hex = ((uint32_t)bg.red << 16) |
                                ((uint32_t)bg.green << 8) | (uint32_t)bg.blue;
        wx_put(cut, s * 32 / 100, s * 10 / 100, d, d, LV_RADIUS_CIRCLE,
               bg_hex, LV_OPA_COVER);
        static const int star_x[] = {74, 84, 64};
        static const int star_y[] = {20, 46, 66};
        for (int k = 0; k < n->stars; k++) {
            wx_disc(wx_part(icon, k), s, star_x[k], star_y[k], 6, 2, WX_STAR,
                    LV_OPA_COVER);
        }
        return;
    }
    if (c == WXC_PARTLY) {
        wx_sun(icon, s, 40, 36, 34, 48, n->rays);
    }
    wx_clouds(icon, s);

    int k = 0;
    if (n->bolt) {
        wx_put(wx_part(icon, 0), s * 44 / 100, s * 60 / 100, s * 20 / 100,
               s * 24 / 100, s * 5 / 100, WX_BOLT, LV_OPA_COVER);
        wx_put(wx_part(icon, 1), s * 50 / 100, s * 66 / 100,
               wx_pct(s, 5, 2), s * 12 / 100, 2, WX_BOLT_CORE, LV_OPA_COVER);
        k = 2;
    }
    for (int i = 0; i < n->drops; i++, k++) {
        /* Staggered heights so a static icon still reads as rain. */
        wx_drop(wx_part(icon, k), s, wx_drop_x(c, n->drops, i),
                WX_FALL_Y + 4 + (i % 2) * 8);
    }
    for (int i = 0; i < n->flakes; i++, k++) {
        wx_flake(wx_part(icon, k), s, wx_flake_x(c, n->flakes, i),
                 WX_FALL_Y + 6 + (i % 2) * 10, c == WXC_HAIL ? WX_HAIL : WX_SNOW,
                 c == WXC_HAIL ? 7 : 8);
    }
    static const int bar_x[] = {10, 30, 18};
    static const int bar_y[] = {74, 84, 93};
    static const int wind_w[] = {52, 50, 40};
    static const int fog_w[] = {60, 50, 56};
    for (int i = 0; i < n->bars; i++, k++) {
        if (c == WXC_FOG) {
            wx_bar(wx_part(icon, k), s, bar_x[i] - 2, bar_y[i], fog_w[i],
                   WX_FOG, LV_OPA_70);
        } else {
            wx_bar(wx_part(icon, k), s, bar_x[i], bar_y[i], wind_w[i],
                   WX_WIND, LV_OPA_COVER);
        }
    }
}

/* Falls the fall distance and fades out over the last third. */
static int32_t wx_path_fade_tail(const lv_anim_t *a)
{
    const int32_t d = a->duration > 0 ? a->duration : 1;
    int32_t t = a->act_time < 0 ? 0 : a->act_time > d ? d : a->act_time;
    const int32_t from = d * 2 / 3;
    if (t <= from) {
        return a->start_value;
    }
    return lv_map(t, from, d, a->start_value, a->end_value);
}

/* 0 -> 100 -> 0 -> 100 -> 0 % over the duration (a double lightning flash). */
static int32_t wx_path_flash(const lv_anim_t *a)
{
    const int32_t d = a->duration > 0 ? a->duration : 1;
    int32_t t = a->act_time < 0 ? 0 : a->act_time > d ? d : a->act_time;
    const int32_t q = (int32_t)((int64_t)t * 4096 / d) % 2048; /* 0..2047 */
    const int32_t tri = q < 1024 ? q : 2048 - q;                /* 0..1024 */
    return lv_map(tri, 0, 1024, a->start_value, a->end_value);
}

static void wx_fall(lv_obj_t *o, int s, uint32_t ms, uint32_t delay)
{
    const int32_t y0 = s * WX_FALL_Y / 100;
    lv_obj_set_y(o, y0);
    loop_start(o, anim_y, y0, y0 + s * WX_FALL / 100, ms, delay, false,
               lv_anim_path_linear, 0);
    loop_start(o, ui3_anim_bg_opa, LV_OPA_COVER, LV_OPA_TRANSP, ms, delay,
               false, wx_path_fade_tail, 0);
}

static void wx_drift(lv_obj_t *o, int dx, uint32_t ms, uint32_t delay)
{
    const int32_t x0 = lv_obj_get_style_x(o, LV_PART_MAIN);
    loop_start(o, anim_x, x0 - dx, x0 + dx, ms, delay, true,
               lv_anim_path_ease_in_out, 0);
}

/* The loops of 14.2 (timings at 90 px; distances scale with the size). */
static void wx_arm(lv_obj_t *icon, wx_cond_t c, int s, const wx_counts_t *n)
{
    if (c == WXC_SUNNY || c == WXC_PARTLY) {
        const bool slow = c == WXC_PARTLY;
        loop_start(lv_obj_get_child(icon, WX_DISC_A), ui3_anim_bg_opa,
                   LV_OPA_40, LV_OPA_90, slow ? 4500 : 3000, 0, true,
                   lv_anim_path_ease_in_out, 0);
        for (int k = 0; k < n->rays; k++) {
            loop_start(wx_part(icon, k), ui3_anim_bg_opa, LV_OPA_COVER,
                       LV_OPA_30, slow ? 1500 : 1000, (uint32_t)k * 250u,
                       true, lv_anim_path_ease_in_out, 0);
        }
        if (slow) {
            for (int i = WX_CLOUD_BACK; i <= WX_CLOUD_PUFF; i++) {
                wx_drift(lv_obj_get_child(icon, i), wx_px(s, 4), 5000, 0);
            }
        }
        return;
    }
    if (c == WXC_NIGHT) {
        static const uint32_t ms[] = {1600, 2000, 2400};
        static const uint32_t delay[] = {0, 700, 300};
        for (int k = 0; k < n->stars; k++) {
            loop_start(wx_part(icon, k), ui3_anim_bg_opa, LV_OPA_COVER,
                       LV_OPA_20, ms[k], delay[k], true,
                       lv_anim_path_ease_in_out, 0);
        }
        return;
    }
    if (c == WXC_CLOUDY) {
        /* Two clouds drift opposite ways. */
        wx_drift(lv_obj_get_child(icon, WX_CLOUD_BACK), -wx_px(s, 3), 6000, 0);
        wx_drift(lv_obj_get_child(icon, WX_CLOUD_MAIN), wx_px(s, 5), 7500, 0);
        wx_drift(lv_obj_get_child(icon, WX_CLOUD_PUFF), wx_px(s, 5), 7500, 0);
        return;
    }

    int k = 0;
    if (n->bolt) {
        for (int i = 0; i < 2; i++) {
            lv_obj_t *o = wx_part(icon, i);
            lv_obj_set_style_bg_opa(o, LV_OPA_TRANSP, 0);
            loop_start(o, ui3_anim_bg_opa, LV_OPA_TRANSP, LV_OPA_COVER, 400,
                       600, false, wx_path_flash, 3100);
        }
        k = 2;
    }
    const uint32_t drop_ms = c == WXC_POURING ? 600u : 900u;
    const uint32_t drop_step = c == WXC_POURING ? 120u : 225u;
    for (int i = 0; i < n->drops; i++, k++) {
        wx_fall(wx_part(icon, k), s, drop_ms, (uint32_t)i * drop_step);
    }
    const uint32_t flake_ms = c == WXC_HAIL ? 1200u : 2400u;
    for (int i = 0; i < n->flakes; i++, k++) {
        lv_obj_t *o = wx_part(icon, k);
        wx_fall(o, s, flake_ms, (uint32_t)i * flake_ms / 3u);
        wx_drift(o, wx_px(s, 2), 1200, (uint32_t)i * 400u);
    }
    for (int i = 0; i < n->bars; i++, k++) {
        lv_obj_t *o = wx_part(icon, k);
        if (c == WXC_FOG) {
            wx_drift(o, wx_px(s, 4), 4000, (uint32_t)i * 1300u);
            loop_start(o, ui3_anim_bg_opa, LV_OPA_80, LV_OPA_50, 4000,
                       (uint32_t)i * 1300u, true, lv_anim_path_ease_in_out,
                       0);
        } else {
            wx_drift(o, wx_px(s, 6), 1800, (uint32_t)i * 600u);
            loop_start(o, ui3_anim_bg_opa, LV_OPA_COVER, LV_OPA_30, 1800,
                       (uint32_t)i * 600u, true, lv_anim_path_ease_in_out, 0);
        }
    }
}

lv_obj_t *ui_theme_weather_icon_create(lv_obj_t *parent, int x, int y, int size,
                                       ui_wx_rich_t rich)
{
    if (size < 24) {
        size = 24;
    }

    lv_obj_t *icon = lv_obj_create(parent);
    lv_obj_remove_style_all(icon);
    lv_obj_set_pos(icon, x, y);
    lv_obj_set_size(icon, size, size);
    lv_obj_remove_flag(icon, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(icon, LV_OBJ_FLAG_CLICKABLE);

    const int parts = rich == UI_WX_HERO   ? WX_PARTS_HERO
                      : rich == UI_WX_CHIP ? WX_PARTS_CHIP
                                           : WX_PARTS_STATIC;
    for (int i = 0; i < WX_PART0 + parts; i++) {
        (void)wx_shape(icon);
    }
    ui_theme_weather_icon_set(icon, "sunny", false);
    return icon;
}

void ui_theme_weather_icon_set(lv_obj_t *icon, const char *condition,
                               bool animate)
{
    if (icon == NULL) {
        return;
    }
    const int parts = (int)lv_obj_get_child_count(icon) - WX_PART0;
    if (parts < WX_PARTS_STATIC) {
        return;
    }
    const wx_cond_t c = wx_parse(condition);
    const bool moving = animate && parts > WX_PARTS_STATIC;

    /* R4: the icon remembers what it shows (an integer, not a pointer) and
     * re-poses and re-arms only when that changes. */
    const intptr_t want = (intptr_t)(c + 1) | (moving ? 0x100 : 0);
    if ((intptr_t)lv_obj_get_user_data(icon) == want) {
        return;
    }
    lv_obj_set_user_data(icon, (void *)want);

    /* The style width is valid right after creation; the coords only after
     * the first layout pass. */
    int s = (int)lv_obj_get_style_width(icon, LV_PART_MAIN);
    if (LV_COORD_IS_SPEC(s)) {
        s = lv_obj_get_width(icon);
    }
    if (s < 24) {
        s = 24;
    }
    const wx_counts_t n = wx_counts(c, parts);
    wx_pose(icon, c, s, &n);
    if (moving) {
        wx_arm(icon, c, s, &n);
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

void ui_theme_fixture_icon_pulse(lv_obj_t *orb, bool on)
{
    if (orb == NULL) {
        return;
    }
    /* Each filled shape is its own var (a leaf): deleting the orb deletes
     * the pulses with it. Rings stay outlined. */
    const uint32_t count = lv_obj_get_child_count(orb);
    for (uint32_t i = 0; i < count; i++) {
        lv_obj_t *shape = lv_obj_get_child(orb, (int32_t)i);
        if (shape == NULL ||
            (int)(intptr_t)lv_obj_get_user_data(shape) != FIX_ROLE_FILL) {
            continue;
        }
        if (on) {
            ui3_pulse_start(shape, LV_OPA_60, LV_OPA_COVER, 700, 0);
        } else {
            ui3_pulse_stop(shape, LV_OPA_COVER);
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
