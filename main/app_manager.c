#include "app_manager.h"

#include <stdbool.h>
#include <string.h>

#include "apps/apps.h"
#include "bsp/display.h"
#include "bsp/esp-bsp.h"
#include "esp_heap_caps.h"
#include "esp_lv_adapter.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdkconfig.h"
#include "settings.h"
#include "ui_theme.h"

static const char *TAG = "app_manager";

static lv_display_t *s_disp;
static lv_obj_t *s_root;
static lv_obj_t *s_content;
static lv_timer_t *s_timer;
static const app_desc_t *s_current;
static const char *s_pending_id;
static volatile uint32_t s_heartbeat;
static volatile uint32_t s_fps;
static bool s_fps_enabled;

typedef enum {
    IDLE_ACTIVE = 0,
    IDLE_SCREENSAVER,
    IDLE_DISPLAY_OFF,
} idle_state_t;

static idle_state_t s_idle_state;
static const char *s_idle_return_id;
static bool s_idle_touch_pressed;
/* U2: the screensaver failed to mount; no retry before a real touch. */
static bool s_saver_failed;
/* F9: the current app needs to keep running (a dashboard light FX). */
static bool s_saver_blocked;
/* Display off with an app mounted instead of the screensaver: a clear
 * full-screen object on the system layer takes the wake touch, so a tap in
 * the dark cannot reach the app (toggle a light). */
static lv_obj_t *s_wake_catcher;

static const app_desc_t *const s_apps[] = {
    &launcher_app,
    &dashboard_app,
    &organism_app,
    &tuner_app,
    &settings_app,
    &diagnostics_app,
    &screensaver_app,
};

static const app_desc_t *find_app(const char *id)
{
    if (id == NULL) {
        return NULL;
    }
    for (size_t i = 0; i < sizeof(s_apps) / sizeof(s_apps[0]); i++) {
        if (s_apps[i]->id != NULL && strcmp(s_apps[i]->id, id) == 0) {
            return s_apps[i];
        }
    }
    return NULL;
}

/* UI v3: the dashboard is home. The launcher stays in the table for the
 * selftest and as a fallback, but nothing in the UI navigates to it. */
#define HOME_APP_ID "dashboard"

static void home_clicked_cb(lv_event_t *e)
{
    (void)e;
    app_manager_request(HOME_APP_ID);
}

static void add_home_button(void)
{
    /* The dashboard has its own Apps button; the screensaver is fullscreen. */
    if (s_current == &dashboard_app || s_current == &screensaver_app) {
        return;
    }

    lv_obj_t *btn = lv_obj_create(s_content);
    lv_obj_set_pos(btn, BSP_LCD_H_RES - 28 - 88, 16);
    lv_obj_set_size(btn, 88, 38);
    lv_obj_remove_flag(btn, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(btn, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_bg_color(btn, lv_color_hex(UI_COLOR_ELEVATED), 0);
    lv_obj_set_style_bg_color(btn, lv_color_hex(UI_COLOR_PRESSED),
                              LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(btn, 1, 0);
    lv_obj_set_style_border_color(btn, lv_color_hex(UI_COLOR_BORDER_HI), 0);
    lv_obj_set_style_radius(btn, 10, 0);
    lv_obj_set_style_pad_all(btn, 0, 0);

    lv_obj_t *label = lv_label_create(btn);
    lv_label_set_text(label, LV_SYMBOL_HOME " HOME");
    lv_obj_set_style_text_font(label, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(label, lv_color_hex(UI_COLOR_TEXT), 0);
    lv_obj_center(label);

    lv_obj_add_event_cb(btn, home_clicked_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_move_foreground(btn);
}

static esp_err_t switch_locked(const app_desc_t *app)
{
    if (app == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_current == app) {
        return ESP_OK;
    }

    if (s_current != NULL && s_current->unmount != NULL) {
        s_current->unmount();
    }
    lv_obj_clean(s_content);
    s_current = app;

    ESP_LOGI(TAG, "mount '%s'", app->id);
    esp_err_t err = app->mount(s_content);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "mount '%s' failed: %s", app->id, esp_err_to_name(err));
        if (app->unmount != NULL) {
            app->unmount();
        }
        s_current = NULL;
        lv_obj_clean(s_content);
        lv_obj_t *label = lv_label_create(s_content);
        lv_label_set_text(label, "App failed to start");
        lv_obj_set_style_text_color(label, lv_color_hex(UI3_ERR), 0);
        lv_obj_center(label);
        /* U1: never stuck here; HOME requests the dashboard. */
        add_home_button();
        return err;
    }

    add_home_button();
    return ESP_OK;
}

static int active_brightness(void)
{
    const app_settings_t *settings = settings_get();
    return settings != NULL ? settings->brightness : CONFIG_APP_BACKLIGHT_PERCENT;
}

static void restore_backlight(void)
{
    (void)bsp_display_brightness_set(active_brightness());
}

static void wake_catcher_drop(void)
{
    if (s_wake_catcher != NULL) {
        lv_obj_delete_async(s_wake_catcher);
        s_wake_catcher = NULL;
    }
}

/* Back on in place: the app is still mounted and only the backlight went
 * off. */
static void wake_in_place(const char *how)
{
    s_idle_state = IDLE_ACTIVE;
    restore_backlight();
    ESP_LOGI(TAG, "wake in place (%s)", how);
}

static void wake_catcher_cb(lv_event_t *e)
{
    const lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_PRESSED) {
        if (s_idle_state == IDLE_DISPLAY_OFF) {
            wake_in_place("touch");
        }
        /* The rest of this touch ends as PRESS_LOST here: no click, no
         * drag, on anything. */
        lv_indev_wait_release(lv_indev_active());
    } else if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
        /* Once: wake_catcher_drop() may have scheduled it already. */
        if (lv_event_get_target_obj(e) == s_wake_catcher) {
            wake_catcher_drop();
        }
    }
}

static void wake_catcher_arm(void)
{
    if (s_wake_catcher != NULL || s_disp == NULL) {
        return;
    }
    lv_obj_t *obj = lv_obj_create(lv_display_get_layer_sys(s_disp));
    if (obj == NULL) {
        return; /* the update_idle_state fallback still wakes it */
    }
    lv_obj_remove_style_all(obj);
    lv_obj_set_pos(obj, 0, 0);
    lv_obj_set_size(obj, BSP_LCD_H_RES, BSP_LCD_V_RES);
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(obj, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_PRESS_LOCK);
    lv_obj_add_event_cb(obj, wake_catcher_cb, LV_EVENT_ALL, NULL);
    s_wake_catcher = obj;
}

/* Display off without the screensaver (U2 mount failure, or F9 blocked
 * it): the app stays mounted and the wake catcher takes the next touch. */
static void display_off_in_place(const app_settings_t *settings)
{
    s_idle_state = IDLE_DISPLAY_OFF;
    (void)bsp_display_brightness_set(0);
    wake_catcher_arm();
    ESP_LOGI(TAG, "display off after %u min idle (no screensaver%s)",
             (unsigned)settings->screen_off_minutes,
             s_saver_blocked ? ", app busy" : "");
}

static bool begin_screensaver(void)
{
    if (s_current == &screensaver_app) {
        s_idle_state = IDLE_SCREENSAVER;
        return true;
    }
    if (s_saver_failed) {
        return false;
    }
    s_idle_return_id = s_current != NULL ? s_current->id : HOME_APP_ID;
    s_idle_state = IDLE_SCREENSAVER;
    s_idle_touch_pressed = false;
    esp_err_t err = switch_locked(&screensaver_app);
    if (err != ESP_OK) {
        /* U2: keep the return id, go back to that app and latch: retrying
         * every 50 ms would remount it over and over. */
        ESP_LOGW(TAG, "screensaver failed; back to '%s' until a touch",
                 s_idle_return_id);
        s_saver_failed = true;
        s_idle_state = IDLE_ACTIVE;
        s_pending_id = s_idle_return_id;
        restore_backlight();
        return false;
    }
    ESP_LOGI(TAG, "screensaver started from '%s'", s_idle_return_id);
    return true;
}

static void update_idle_state(void)
{
    const app_settings_t *settings = settings_get();
    if (settings == NULL || s_disp == NULL) {
        return;
    }
    uint32_t idle_ms = lv_display_get_inactive_time(s_disp);
    uint32_t saver_ms = (uint32_t)settings->screen_saver_minutes * 60000u;
    uint32_t off_ms = (uint32_t)settings->screen_off_minutes * 60000u;

    /* U2: a real touch re-arms the screensaver after a failed mount. */
    if (s_saver_failed && idle_ms < 1000u) {
        s_saver_failed = false;
    }

    /* Every state has an exit (idle audit):
     *   ACTIVE      -> SCREENSAVER (saver mounted) or DISPLAY_OFF in place;
     *   SCREENSAVER -> ACTIVE on the saver's wake touch, DISPLAY_OFF on time;
     *   DISPLAY_OFF -> ACTIVE on the saver's wake touch, or in place on the
     *                  catcher's touch (fallback: any recent activity).
     * The state also follows the mounted app, so a switch made while idle
     * (an app request, the selftest) cannot strand it. */
    const bool saver_up = s_current == &screensaver_app;
    if (s_idle_state == IDLE_SCREENSAVER && !saver_up) {
        s_idle_state = IDLE_ACTIVE;
        s_idle_return_id = NULL;
        s_idle_touch_pressed = false;
    } else if (s_idle_state == IDLE_ACTIVE && saver_up &&
               s_pending_id == NULL) {
        /* Mounted by a request: its touch must still lead out of it. */
        s_idle_state = IDLE_SCREENSAVER;
        s_idle_touch_pressed = false;
    }

    if (s_idle_state == IDLE_DISPLAY_OFF) {
        if (saver_up) {
            wake_catcher_drop(); /* the saver takes its own wake touch */
        } else if (idle_ms < 1000u) {
            /* A touch the catcher did not get (or none could be made):
             * wake, and end that touch without a click on the app. */
            wake_catcher_drop();
            for (lv_indev_t *indev = lv_indev_get_next(NULL); indev != NULL;
                 indev = lv_indev_get_next(indev)) {
                if (lv_indev_get_type(indev) == LV_INDEV_TYPE_POINTER &&
                    lv_indev_get_state(indev) == LV_INDEV_STATE_PRESSED) {
                    lv_indev_wait_release(indev);
                }
            }
            wake_in_place("activity");
            return;
        } else {
            wake_catcher_arm(); /* entered dark from the saver, then an app */
        }
    } else if (s_wake_catcher != NULL && idle_ms >= 1000u) {
        /* Awake and no finger down for a second: its PRESS_LOST never came
         * (an indev reset), so it must not eat the next touch. */
        wake_catcher_drop();
    }

    /* Without a screensaver the display still goes off on time. */
    if (s_idle_state == IDLE_ACTIVE && (s_saver_failed || s_saver_blocked)) {
        if (off_ms > 0 && idle_ms >= off_ms) {
            display_off_in_place(settings);
        }
        return;
    }

    if (s_idle_state == IDLE_ACTIVE && saver_ms > 0 && idle_ms >= saver_ms) {
        (void)begin_screensaver();
    }
    if (s_idle_state == IDLE_ACTIVE && off_ms > 0 && idle_ms >= off_ms) {
        (void)begin_screensaver();
    }

    if (s_idle_state != IDLE_ACTIVE && s_current == &screensaver_app &&
        s_idle_state != IDLE_DISPLAY_OFF && off_ms > 0 &&
        idle_ms >= off_ms) {
        s_idle_state = IDLE_DISPLAY_OFF;
        (void)bsp_display_brightness_set(0);
        ESP_LOGI(TAG, "display off after %u min idle",
                 (unsigned)settings->screen_off_minutes);
    }
}

static void manager_timer_cb(lv_timer_t *timer)
{
    (void)timer;
    s_heartbeat++;

    if (s_disp != NULL) {
        uint32_t fps = 0;
        if (s_fps_enabled && esp_lv_adapter_get_fps(s_disp, &fps) == ESP_OK) {
            s_fps = fps;
        }
    }

    if (s_pending_id != NULL) {
        const char *id = s_pending_id;
        s_pending_id = NULL;
        const app_desc_t *app = find_app(id);
        if (app != NULL && app != s_current) {
            switch_locked(app);
        }
    }

    update_idle_state();
}

void app_manager_idle_touch(bool pressed)
{
    if (s_idle_state == IDLE_ACTIVE) {
        return;
    }
    if (pressed) {
        if (!s_idle_touch_pressed) {
            s_idle_touch_pressed = true;
            if (s_idle_state == IDLE_DISPLAY_OFF) {
                restore_backlight();
            }
        }
        return;
    }
    if (!s_idle_touch_pressed) {
        return;
    }

    s_idle_touch_pressed = false;
    restore_backlight();
    const char *target = s_idle_return_id != NULL ? s_idle_return_id : HOME_APP_ID;
    if (find_app(target) == NULL) {
        target = HOME_APP_ID;
    }
    s_idle_state = IDLE_ACTIVE;
    s_idle_return_id = NULL;
    s_pending_id = target;
    ESP_LOGI(TAG, "wake -> %s", target);
}

bool app_manager_idle_display_off(void)
{
    return s_idle_state == IDLE_DISPLAY_OFF;
}

void app_manager_idle_block_saver(bool block)
{
    if (block != s_saver_blocked) {
        s_saver_blocked = block;
        ESP_LOGI(TAG, "screensaver %s", block ? "held off" : "allowed");
    }
}

#if CONFIG_APP_SWITCH_SELFTEST
static void selftest_task(void *arg)
{
    (void)arg;
    vTaskDelay(pdMS_TO_TICKS(2000));

    const size_t baseline = app_manager_child_count();
    const unsigned int0 = (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    const unsigned psram0 = (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    /* Ends on the dashboard (the default boot app, no HOME button) so the
     * final child count compares like for like with the baseline. */
    const char *cycle[] = {"organism", "tuner", "settings", "launcher",
                           "dashboard"};
    int switches = 0;

    ESP_LOGI(TAG, "selftest start: children=%u int=%u psram=%u",
             (unsigned)baseline, int0, psram0);

    for (int i = 0; i < 25; i++) {
        for (size_t j = 0; j < sizeof(cycle) / sizeof(cycle[0]); j++) {
            esp_err_t err = app_manager_switch(cycle[j]);
            if (err != ESP_OK) {
                ESP_LOGE(TAG, "selftest switch '%s' failed: %s",
                         cycle[j], esp_err_to_name(err));
            }
            switches++;
            vTaskDelay(pdMS_TO_TICKS(40));
        }
        ESP_LOGI(TAG, "selftest cycle=%d switches=%d children=%u int=%u psram=%u",
                 i + 1, switches, (unsigned)app_manager_child_count(),
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    }

    const unsigned int1 = (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    const unsigned psram1 = (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    const size_t final_children = app_manager_child_count();

    ESP_LOGI(TAG,
             "selftest done: switches=%d children=%u baseline=%u child_delta=%d "
             "int_delta=%d psram_delta=%d",
             switches, (unsigned)final_children, (unsigned)baseline,
             (int)final_children - (int)baseline,
             (int)int0 - (int)int1, (int)psram0 - (int)psram1);

    vTaskDelete(NULL);
}
#endif

esp_err_t app_manager_start(lv_display_t *disp)
{
    if (disp == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    s_disp = disp;
    s_fps_enabled = (esp_lv_adapter_fps_stats_enable(disp, true) == ESP_OK);
    if (!s_fps_enabled) {
        ESP_LOGW(TAG, "FPS statistics not available");
    }

    if (!bsp_display_lock(-1)) {
        return ESP_ERR_TIMEOUT;
    }

    s_root = lv_obj_create(lv_scr_act());
    lv_obj_set_pos(s_root, 0, 0);
    lv_obj_set_size(s_root, BSP_LCD_H_RES, BSP_LCD_V_RES);
    lv_obj_remove_flag(s_root, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(s_root, lv_color_hex(UI_COLOR_BG), 0);
    lv_obj_set_style_bg_opa(s_root, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_root, 0, 0);
    lv_obj_set_style_radius(s_root, 0, 0);
    lv_obj_set_style_pad_all(s_root, 0, 0);

    s_content = lv_obj_create(s_root);
    lv_obj_set_pos(s_content, 0, 0);
    lv_obj_set_size(s_content, BSP_LCD_H_RES, BSP_LCD_V_RES);
    lv_obj_remove_flag(s_content, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_opa(s_content, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_content, 0, 0);
    lv_obj_set_style_radius(s_content, 0, 0);
    lv_obj_set_style_pad_all(s_content, 0, 0);

    const app_desc_t *boot = find_app(CONFIG_APP_BOOT_APP);
    if (boot == NULL) {
        ESP_LOGW(TAG, "unknown boot app '%s'; using " HOME_APP_ID,
                 CONFIG_APP_BOOT_APP);
        boot = find_app(HOME_APP_ID);
    }
    esp_err_t err = switch_locked(boot);
    if (err == ESP_OK) {
        s_timer = lv_timer_create(manager_timer_cb, 50, NULL);
        if (s_timer == NULL) {
            err = ESP_ERR_NO_MEM;
        }
    }

    bsp_display_unlock();

#if CONFIG_APP_SWITCH_SELFTEST
    if (err == ESP_OK) {
        xTaskCreate(selftest_task, "m5_selftest", 4096, NULL, 6, NULL);
    }
#endif

    return err;
}

esp_err_t app_manager_switch(const char *id)
{
    const app_desc_t *app = find_app(id);
    if (app == NULL) {
        return ESP_ERR_NOT_FOUND;
    }
    if (s_content == NULL) {
        return ESP_ERR_INVALID_STATE;
    }

    if (!bsp_display_lock(-1)) {
        return ESP_ERR_TIMEOUT;
    }
    esp_err_t err = switch_locked(app);
    bsp_display_unlock();
    return err;
}

esp_err_t app_manager_request(const char *id)
{
    /* UI requests for the retired launcher go home instead (the Organism
     * HOME hotspot still asks for "launcher"). The selftest switches with
     * app_manager_switch(), which is not redirected. */
    if (id != NULL && strcmp(id, "launcher") == 0) {
        id = HOME_APP_ID;
    }
    if (find_app(id) == NULL) {
        return ESP_ERR_NOT_FOUND;
    }
    s_pending_id = id;
    return ESP_OK;
}

const char *app_manager_current(void)
{
    return s_current != NULL ? s_current->id : "";
}

size_t app_manager_count(void)
{
    return sizeof(s_apps) / sizeof(s_apps[0]);
}

size_t app_manager_child_count(void)
{
    if (s_content == NULL) {
        return 0;
    }
    if (!bsp_display_lock(-1)) {
        return 0;
    }
    size_t count = lv_obj_get_child_count(s_content);
    bsp_display_unlock();
    return count;
}

uint32_t app_manager_heartbeat(void)
{
    return s_heartbeat;
}

uint32_t app_manager_fps(void)
{
    return s_fps;
}
