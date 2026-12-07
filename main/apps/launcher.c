#include "apps.h"

#include <stdio.h>

#include "ha_client.h"
#include "ui_theme.h"
#include "wifi_probe.h"

typedef enum {
    TILE_ICON_HOME = 0,
    TILE_ICON_RINGS,
    TILE_ICON_AUDIO,
    TILE_ICON_SETTINGS,
} tile_icon_t;

static void tile_clicked_cb(lv_event_t *e)
{
    const app_desc_t *app = (const app_desc_t *)lv_event_get_user_data(e);
    if (app != NULL) {
        app_manager_request(app->id);
    }
}

static void diagnostics_clicked_cb(lv_event_t *e)
{
    (void)e;
    app_manager_request("diagnostics");
}

static void add_rings(lv_obj_t *badge, uint32_t accent)
{
    for (int i = 0; i < 3; i++) {
        lv_obj_t *ring = lv_obj_create(badge);
        const int size = 18 + i * 12;
        lv_obj_set_size(ring, size, size);
        lv_obj_center(ring);
        lv_obj_remove_flag(ring, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_remove_flag(ring, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_style_bg_opa(ring, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(ring, 2, 0);
        lv_obj_set_style_border_color(ring, lv_color_hex(accent), 0);
        lv_obj_set_style_radius(ring, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_pad_all(ring, 0, 0);
    }
}

static void add_grid_dots(lv_obj_t *badge, uint32_t accent)
{
    for (int i = 0; i < 4; i++) {
        lv_obj_t *dot = lv_obj_create(badge);
        lv_obj_set_pos(dot, 26 + (i % 2) * 10, 52 + (i / 2) * 8);
        lv_obj_set_size(dot, 4, 4);
        lv_obj_remove_flag(dot, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_remove_flag(dot, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_style_bg_color(dot, lv_color_hex(accent), 0);
        lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(dot, 0, 0);
        lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_pad_all(dot, 0, 0);
    }
}

static void make_tile(lv_obj_t *parent, const app_desc_t *app, int x,
                      uint32_t accent, const char *glyph, tile_icon_t icon,
                      const char *info)
{
    lv_obj_t *tile = ui_theme_card(parent, x, 116, 228, 354);
    lv_obj_add_flag(tile, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_bg_color(tile, lv_color_hex(UI_COLOR_ELEVATED),
                              LV_STATE_PRESSED);
    lv_obj_add_event_cb(tile, tile_clicked_cb, LV_EVENT_CLICKED, (void *)app);
    ui_theme_accent_bar(tile, accent);

    lv_obj_t *badge = ui_theme_icon_badge(tile, 20, 22, 68, accent, glyph,
                                          &lv_font_montserrat_28, NULL);
    if (icon == TILE_ICON_RINGS) {
        add_rings(badge, accent);
    } else if (icon == TILE_ICON_HOME) {
        add_grid_dots(badge, accent);
    }

    lv_obj_t *title = ui_theme_label(tile, app->title, &lv_font_montserrat_28,
                                     UI_COLOR_TEXT, 20, 110);
    lv_obj_set_width(title, 188);
    lv_label_set_long_mode(title, LV_LABEL_LONG_DOT);

    lv_obj_t *desc = ui_theme_label(tile, app->description,
                                    &lv_font_montserrat_14, UI_COLOR_MUTED, 20,
                                    152);
    lv_obj_set_width(desc, 188);
    lv_label_set_long_mode(desc, LV_LABEL_LONG_WRAP);

    lv_obj_t *pill = ui_theme_pill(tile, info, UI_COLOR_BG, UI_COLOR_BORDER,
                                   UI_COLOR_MUTED, 20, 232, 28, NULL);
    lv_obj_set_width(pill, 188);
    lv_obj_set_pos(pill, 20, 232);

    ui_theme_label(tile, "OPEN  " LV_SYMBOL_RIGHT, &lv_font_montserrat_14,
                   accent, 20, 308);
}

static lv_obj_t *status_pill(lv_obj_t *parent, int x, const char *text,
                             uint32_t color)
{
    return ui_theme_pill(parent, text, UI_COLOR_BG, color, color, x, 32, 26,
                         NULL);
}

static esp_err_t launcher_mount(lv_obj_t *parent)
{
    ui_theme_label(parent, "BATTLESTATION", &lv_font_montserrat_28,
                   UI_COLOR_TEXT, 32, 24);
    ui_theme_label(parent,
                   "ESP32-P4  /  ESP32-C6  /  1024 x 600  /  M10",
                   &lv_font_montserrat_14, UI_COLOR_MUTED, 34, 62);

    /* Status strip: HA state and Wi-Fi state at mount time. The launcher stays
     * timer-free by design; these are refreshed whenever it is re-opened. */
    if (ha_client_state() == HA_CONNECTED) {
        status_pill(parent, 690, "HA CONNECTED", UI_COLOR_GREEN);
    } else if (ha_client_state() == HA_CONNECTING) {
        status_pill(parent, 690, "HA CONNECTING", UI_COLOR_AMBER);
    } else {
        status_pill(parent, 690, "HA OFFLINE", UI_COLOR_RED);
    }

    wifi_probe_snapshot_t wifi;
    wifi_probe_get(&wifi);
    switch (wifi.state) {
    case WIFI_PROBE_CONNECTED: {
        char text[32];
        snprintf(text, sizeof(text), "WIFI %d dBm", wifi.rssi);
        status_pill(parent, 840, text, UI_COLOR_GREEN);
        break;
    }
    case WIFI_PROBE_CONNECTING:
    case WIFI_PROBE_INITIALIZING:
        status_pill(parent, 840, "WIFI SYNC", UI_COLOR_AMBER);
        break;
    case WIFI_PROBE_FAILED:
        status_pill(parent, 840, "WIFI FAILED", UI_COLOR_RED);
        break;
    default:
        status_pill(parent, 840, "WIFI OFF", UI_COLOR_MUTED);
        break;
    }

    make_tile(parent, &dashboard_app, 32, UI_COLOR_CYAN, LV_SYMBOL_HOME,
              TILE_ICON_HOME, "4 HA Zones + Weather");
    make_tile(parent, &organism_app, 276, UI_COLOR_PURPLE, "",
              TILE_ICON_RINGS, "11 Scenes  /  30 FPS");
    make_tile(parent, &tuner_app, 520, UI_COLOR_AMBER, LV_SYMBOL_AUDIO,
              TILE_ICON_AUDIO, "YIN Pitch + Synth");
    make_tile(parent, &settings_app, 764, UI_COLOR_GREEN, LV_SYMBOL_SETTINGS,
              TILE_ICON_SETTINGS, "NVS v3 + Wi-Fi Scan");

    lv_obj_t *footer = ui_theme_card(parent, 32, 490, 960, 76);
    ui_theme_accent_bar(footer, UI_COLOR_CYAN);
    ui_theme_label(footer,
                   "Tap a tile to open an app.  HOME returns here from anywhere.",
                   &lv_font_montserrat_14, UI_COLOR_MUTED, 20, 16);
    ui_theme_label(footer,
                   "M10 shell  |  6 apps  |  ESP32-P4 + C6  |  1024 x 600",
                   &lv_font_montserrat_14, UI_COLOR_DIM, 20, 42);

    lv_obj_t *diag = ui_theme_card(footer, 744, 18, 196, 40);
    lv_obj_add_flag(diag, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_bg_color(diag, lv_color_hex(UI_COLOR_ELEVATED), 0);
    lv_obj_set_style_bg_color(diag, lv_color_hex(UI_COLOR_PRESSED),
                              LV_STATE_PRESSED);
    lv_obj_set_style_border_color(diag, lv_color_hex(UI_COLOR_CYAN), 0);
    lv_obj_set_style_radius(diag, 10, 0);
    lv_obj_t *diag_label = ui_theme_label(diag, "DIAGNOSTICS",
                                          &lv_font_montserrat_14,
                                          UI_COLOR_CYAN, 0, 0);
    lv_obj_center(diag_label);
    lv_obj_add_event_cb(diag, diagnostics_clicked_cb, LV_EVENT_CLICKED, NULL);

    return ESP_OK;
}

const app_desc_t launcher_app = {
    .id = "launcher",
    .title = "Launcher",
    .description = "Home grid for the Battlestation apps.",
    .mount = launcher_mount,
    .unmount = NULL,
};
