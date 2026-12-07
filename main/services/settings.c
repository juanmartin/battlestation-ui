#include "settings.h"

#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "sdkconfig.h"
#include "settings_codec.h"

static const char *TAG = "settings";
#define SETTINGS_NAMESPACE "battlestation"
#define SETTINGS_KEY "cfg"
#define SETTINGS_ANIM_KEY "ui_anim" /* u8 0/1, outside the blob */

static app_settings_t s_settings;
static nvs_handle_t s_nvs;
static bool s_ready;
static bool s_animations = true;

static void copy_string(char *dst, size_t size, const char *src)
{
    if (dst == NULL || size == 0u) {
        return;
    }
    if (src == NULL) {
        dst[0] = '\0';
        return;
    }
    snprintf(dst, size, "%s", src);
}

static void fill_kconfig_defaults(app_settings_t *settings)
{
    settings_codec_defaults(settings);
    settings->brightness = CONFIG_APP_BACKLIGHT_PERCENT;
    settings->mic_gain_db = CONFIG_APP_MIC_GAIN_DB;
    copy_string(settings->wifi_ssid, sizeof(settings->wifi_ssid),
                CONFIG_APP_WIFI_SSID);
    copy_string(settings->wifi_password, sizeof(settings->wifi_password),
                CONFIG_APP_WIFI_PASSWORD);
    copy_string(settings->ha_url, sizeof(settings->ha_url), CONFIG_APP_HA_URL);
    copy_string(settings->ha_token, sizeof(settings->ha_token),
                CONFIG_APP_HA_TOKEN);
    copy_string(settings->timezone, sizeof(settings->timezone),
                CONFIG_APP_TIMEZONE);
    copy_string(settings->light_entity[0], SETTINGS_ENTITY_MAX,
                CONFIG_APP_LIGHT_ENTITY_0);
    copy_string(settings->light_entity[1], SETTINGS_ENTITY_MAX,
                CONFIG_APP_LIGHT_ENTITY_1);
    copy_string(settings->light_entity[2], SETTINGS_ENTITY_MAX,
                CONFIG_APP_LIGHT_ENTITY_2);
    copy_string(settings->light_entity[3], SETTINGS_ENTITY_MAX,
                CONFIG_APP_LIGHT_ENTITY_3);
    copy_string(settings->weather_entity, sizeof(settings->weather_entity),
                CONFIG_APP_WEATHER_ENTITY);
    settings_codec_validate(settings);
}

static esp_err_t save_current(void)
{
    if (!s_ready || s_nvs == 0) {
        return ESP_ERR_INVALID_STATE;
    }

    uint8_t blob[sizeof(settings_codec_header_t) + sizeof(app_settings_t) + 4u];
    size_t length =
        settings_codec_serialize(&s_settings, blob, sizeof(blob));
    if (length == 0) {
        return ESP_ERR_INVALID_SIZE;
    }
    esp_err_t err = nvs_set_blob(s_nvs, SETTINGS_KEY, blob, length);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "nvs_set_blob failed: %s", esp_err_to_name(err));
        return err;
    }
    err = nvs_commit(s_nvs);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "nvs_commit failed: %s", esp_err_to_name(err));
    }
    return err;
}

esp_err_t settings_init(void)
{
    if (s_ready) {
        return ESP_OK;
    }

    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES ||
        err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(TAG, "erasing NVS (%s)", esp_err_to_name(err));
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "nvs_flash_init failed: %s; using RAM defaults",
                 esp_err_to_name(err));
        fill_kconfig_defaults(&s_settings);
        s_ready = true;
        return ESP_OK;
    }

    err = nvs_open(SETTINGS_NAMESPACE, NVS_READWRITE, &s_nvs);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "nvs_open failed: %s; using RAM defaults",
                 esp_err_to_name(err));
        fill_kconfig_defaults(&s_settings);
        s_ready = true;
        return ESP_OK;
    }

    uint8_t anim = 1;
    const esp_err_t anim_err = nvs_get_u8(s_nvs, SETTINGS_ANIM_KEY, &anim);
    if (anim_err != ESP_OK && anim_err != ESP_ERR_NVS_NOT_FOUND) {
        ESP_LOGW(TAG, "animations key unreadable (%s); motion on",
                 esp_err_to_name(anim_err));
    }
    s_animations = anim_err != ESP_OK || anim != 0;

    app_settings_t loaded;
    uint8_t blob[sizeof(settings_codec_header_t) + sizeof(app_settings_t) + 4u];
    size_t length = sizeof(blob);
    err = nvs_get_blob(s_nvs, SETTINGS_KEY, blob, &length);
    const bool have_blob = (err == ESP_OK &&
                            settings_codec_deserialize(&loaded, blob, length));
    bool first_boot = false;
    if (have_blob) {
        s_settings = loaded;
        settings_codec_validate(&s_settings);
    } else if (err == ESP_ERR_NVS_NOT_FOUND) {
        first_boot = true;
        fill_kconfig_defaults(&s_settings);
    } else {
        /* Written by a build with another codec (longer blob, newer
         * version) or corrupt. Never overwrite it on boot: the build that
         * wrote it must still find the owner's Wi-Fi and HA settings. */
        ESP_LOGE(TAG,
                 "stored settings unreadable (%s, %u bytes); using defaults "
                 "in RAM, NVS left untouched",
                 err == ESP_OK ? "unknown version, size or CRC"
                               : esp_err_to_name(err),
                 (unsigned)length);
        fill_kconfig_defaults(&s_settings);
    }

    s_ready = true;
    if (first_boot) {
        (void)save_current();
    }

    ESP_LOGI(TAG, "ready: source=%s brightness=%d mic=%d volume=%d a4=%.1f "
                  "ha=%s wifi=%s saver=%dmin off=%dmin anim=%d",
             have_blob ? "nvs" : first_boot ? "defaults" : "defaults (RAM)",
             s_settings.brightness,
             s_settings.mic_gain_db, s_settings.output_volume,
             (double)s_settings.a4_hz,
             s_settings.ha_url[0] != '\0' ? "configured" : "empty",
             s_settings.wifi_ssid[0] != '\0' ? "configured" : "empty",
             s_settings.screen_saver_minutes, s_settings.screen_off_minutes,
             s_animations ? 1 : 0);
    return ESP_OK;
}

const app_settings_t *settings_get(void)
{
    return s_ready ? &s_settings : NULL;
}

esp_err_t settings_update(const app_settings_t *settings)
{
    if (settings == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!s_ready) {
        return ESP_ERR_INVALID_STATE;
    }
    s_settings = *settings;
    settings_codec_validate(&s_settings);
    return ESP_OK;
}

esp_err_t settings_save(void)
{
    if (!s_ready) {
        return ESP_ERR_INVALID_STATE;
    }
    return save_current();
}

esp_err_t settings_reset_defaults(void)
{
    if (!s_ready) {
        return ESP_ERR_INVALID_STATE;
    }
    fill_kconfig_defaults(&s_settings);
    const esp_err_t err = save_current();
    const esp_err_t anim_err = settings_set_animations(true);
    return err != ESP_OK ? err : anim_err;
}

bool settings_animations(void)
{
    return s_animations;
}

esp_err_t settings_set_animations(bool on)
{
    s_animations = on;
    if (!s_ready || s_nvs == 0) {
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t err = nvs_set_u8(s_nvs, SETTINGS_ANIM_KEY, on ? 1u : 0u);
    if (err == ESP_OK) {
        err = nvs_commit(s_nvs);
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "saving animations failed: %s", esp_err_to_name(err));
    }
    return err;
}
