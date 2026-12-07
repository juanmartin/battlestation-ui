#include "ha_client.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "cJSON.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_websocket_client.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "ha_ws_reasm.h"
#include "sdkconfig.h"
#include "settings.h"
#include "wifi_probe.h"

static const char *TAG = "ha_client";

/* WebSocket messages are reassembled into one PSRAM buffer allocated at
 * start; the WS client task is the only writer. A light-group state_changed
 * event carries old and new state (~2 KB); larger messages are dropped. */
#define HA_WS_RX_CAP 16384
/* REST response buffer, allocated once in PSRAM. The hourly forecast answer
 * carries every hour met.no returns and outgrew the old 16 KB. */
#define HA_REST_RX_CAP (32 * 1024)
/* esp_http_client's own buffers (internal RAM, held by the persistent
 * handle). Bodies stream straight into s_rest_rx through the event callback
 * and headers are parsed incrementally, so 2 KB rx is enough; tx must fit
 * the request line plus the Authorization header. */
#define HA_REST_HTTP_RX_BUF_SIZE 2048
#define HA_REST_HTTP_TX_BUF_SIZE 2048

/* REST sync parts and their cadence. The WebSocket pushes state changes, so
 * polling is only a safety net. A full sync runs on every WebSocket auth_ok. */
#define HA_SYNC_LIGHTS (1u << 0)   /* 4 lights, 6 bulbs, 4 fx scripts */
#define HA_SYNC_WEATHER (1u << 1)  /* weather state */
#define HA_SYNC_FORECAST (1u << 2) /* hourly + daily forecasts */
#define HA_SYNC_ALL (HA_SYNC_LIGHTS | HA_SYNC_WEATHER | HA_SYNC_FORECAST)
#define HA_SYNC_PARTS 3
#define HA_SYNC_LIGHTS_PERIOD_US (60LL * 1000 * 1000)
#define HA_SYNC_WEATHER_PERIOD_US (5LL * 60 * 1000 * 1000)
#define HA_SYNC_FORECAST_PERIOD_US (30LL * 60 * 1000 * 1000)
/* Retry delay for parts cut short by a transport error. */
#define HA_SYNC_RETRY_US (30LL * 1000 * 1000)
/* At boot, wait this long for auth_ok's full sync before polling on our own
 * (REST still syncs if the WebSocket never authenticates). */
#define HA_SYNC_BOOT_GRACE_US (5LL * 1000 * 1000)
#define HA_HTTP_TIMEOUT_MS 4000
#define HA_WS_TIMEOUT_MS 5000
#define HA_WS_BUFFER_SIZE 4096
/* Dead-link detection: ping every 10 s, drop the link after 30 s without a
 * pong (the client default is 120 s). */
#define HA_WS_PING_INTERVAL_SEC 10
#define HA_WS_PINGPONG_TIMEOUT_SEC 30
/* Reconnect delay used once by ha_client_retry_now() to cut a pending wait. */
#define HA_WS_KICK_MS 50
/* A rejected token pauses HA traffic, then retries: 60 s, doubling to 10 min.
 * Any accepted request resets the backoff. */
#define HA_AUTH_BACKOFF_MIN_US (60LL * 1000 * 1000)
#define HA_AUTH_BACKOFF_MAX_US (10LL * 60 * 1000 * 1000)
/* An "off" reported within this window after the panel sent an off is the
 * echo of our own command, not an external off (H11). */
#define HA_OFF_ECHO_WINDOW_US (5LL * 1000 * 1000)

static char s_light_entities[HA_LIGHT_COUNT][SETTINGS_ENTITY_MAX] = {
    CONFIG_APP_LIGHT_ENTITY_0,
    CONFIG_APP_LIGHT_ENTITY_1,
    CONFIG_APP_LIGHT_ENTITY_2,
    CONFIG_APP_LIGHT_ENTITY_3,
};

/* Member bulbs of the two light groups; fixed entities, not configurable. */
static const char *const k_sublight_entities[HA_SUBLIGHT_COUNT] = {
    "light.quincho_bondi",
    "light.quincho_bondi_2",
    "light.quincho_bondi_3",
    "light.quincho_bondi_4",
    "light.living_room_velador_1",
    "light.living_room_velador_2",
};
static const char *const k_sublight_names[HA_SUBLIGHT_COUNT] = {
    "Bondi 1", "Bondi 2", "Bondi 3", "Bondi 4",
    "Velador 1", "Velador 2",
};
static char s_ha_url[SETTINGS_HA_URL_MAX] = CONFIG_APP_HA_URL;
static char s_ha_token[SETTINGS_HA_TOKEN_MAX] = CONFIG_APP_HA_TOKEN;
static char s_weather_entity[SETTINGS_ENTITY_MAX] = CONFIG_APP_WEATHER_ENTITY;

typedef enum {
    HA_CMD_LIGHT,
    HA_CMD_SCRIPT,
} ha_cmd_kind_t;

typedef enum {
    HA_LIGHT_CMD_ONOFF,
    HA_LIGHT_CMD_RGB,
    HA_LIGHT_CMD_TEMP,
    HA_LIGHT_CMD_EFFECT,
} ha_light_cmd_t;

typedef struct {
    ha_cmd_kind_t kind;
    ha_light_cmd_t light_cmd;
    int index;      /* main panel 0..3, or sublight 0..5 when is_sublight */
    bool is_sublight;
    bool on;
    int brightness; /* 0..255 */
    uint8_t rgb[3];
    int color_temp_k;
    int transition_sec; /* 0 = instant, else bulb-side fade in seconds */
    char effect[HA_EFFECT_NAME_MAX];
    ha_script_mode_t script_mode;
    bool script_run;
    /* Use the light's brightness when the command is POSTed instead of a
     * value captured at enqueue, so a queued colour/temp/effect change cannot
     * carry a brightness older than a brightness command sent before it. */
    bool brightness_auto;
} ha_cmd_t;

typedef struct {
    char *buf;
    size_t cap;
    size_t len;
    bool truncated;
} http_rx_t;

static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static ha_state_t s_state = HA_OFFLINE;
static ha_light_state_t s_lights[HA_LIGHT_COUNT];
static ha_light_state_t s_sublights[HA_SUBLIGHT_COUNT];
static ha_weather_t s_weather;

static bool s_started;
static volatile bool s_transport_ready;
/* Token rejected: commands and syncs pause until s_auth_retry_us. Written
 * under s_lock; s_auth_backoff_us is the delay for the next failure. */
static volatile bool s_auth_failed;
static int64_t s_auth_retry_us;
static int64_t s_auth_backoff_us = HA_AUTH_BACKOFF_MIN_US;
/* ha_client_retry_now() request for the worker; guarded by s_lock. */
static bool s_retry_requested;
/* auth_required arrived while the token was paused, so auth was not sent;
 * the worker sends it when the pause ends. Guarded by s_lock. */
static bool s_ws_auth_pending;
/* The WebSocket is authenticated and subscribed: HA is reachable even when
 * a REST request fails. Written only by the WS client task. */
static volatile bool s_ws_authed;

/* External-off latch (H11): the on/off state HA last reported (not the
 * optimistic value set after a POST) and when the panel last sent an off.
 * Guarded by s_lock. */
typedef struct {
    bool reported_on;
    int64_t off_sent_us; /* 0 = never */
} light_off_track_t;
static light_off_track_t s_light_off[HA_LIGHT_COUNT];
static light_off_track_t s_sublight_off[HA_SUBLIGHT_COUNT];
static char s_rest_base[192];
static char s_ws_uri[224];
static char s_auth_header[256];

static esp_websocket_client_handle_t s_ws;
static TaskHandle_t s_worker_task;
/* Full REST sync requested (WebSocket auth_ok); guarded by s_lock and
 * consumed by the worker, so a request can never be dropped. */
static bool s_sync_requested;

/* Command slots (latest value per key, keys in first-arrival order).
 * Keys: 4 lights x 4 light commands, 6 sublights x 4 light commands, then
 * one per light script (run and stop share it: the newest wins). All
 * fields are guarded by s_lock. */
#define HA_LIGHT_CMD_KINDS 4
#define HA_SLOT_SUB_BASE (HA_LIGHT_COUNT * HA_LIGHT_CMD_KINDS)
#define HA_SLOT_SCRIPT_BASE \
    (HA_SLOT_SUB_BASE + HA_SUBLIGHT_COUNT * HA_LIGHT_CMD_KINDS)
#define HA_SLOT_COUNT (HA_SLOT_SCRIPT_BASE + HA_LIGHT_COUNT)
static ha_cmd_t s_slots[HA_SLOT_COUNT];
static bool s_slot_busy[HA_SLOT_COUNT];
static uint8_t s_slot_fifo[HA_SLOT_COUNT];
static int s_slot_fifo_len;

/* WebSocket reassembly state; only the WS client task touches it. */
static char *s_ws_rx_buf;
static ws_reasm_t s_ws_reasm;

/* Entity ids a state_changed event must mention to be parsed: 4 lights,
 * 6 sublights, weather and the 4 per-light scripts. Built once at start. */
#define HA_WS_ENTITY_MAX (HA_LIGHT_COUNT + HA_SUBLIGHT_COUNT + 1 + HA_LIGHT_COUNT)
static const char *s_ws_entities[HA_WS_ENTITY_MAX];
static int s_ws_entity_count;
static char s_script_entities[HA_LIGHT_COUNT][SETTINGS_ENTITY_MAX];

/* REST response buffer (HA_REST_RX_CAP + 1 bytes in PSRAM); only the HA
 * worker task touches it. */
static char *s_rest_rx;

static void ha_bringup_task(void *arg);
static void ha_worker_task(void *arg);
static void ws_event_handler(void *arg, esp_event_base_t base, int32_t event_id,
                             void *event_data);

static bool entity_configured(const char *entity)
{
    return entity != NULL && entity[0] != '\0';
}

static void copy_config_string(char *dst, size_t size, const char *src)
{
    if (src == NULL) {
        dst[0] = '\0';
        return;
    }
    strlcpy(dst, src, size);
}

static void load_settings(void)
{
    const app_settings_t *settings = settings_get();
    if (settings == NULL) {
        return; /* compile-time defaults are already in the buffers */
    }
    copy_config_string(s_ha_url, sizeof(s_ha_url), settings->ha_url);
    copy_config_string(s_ha_token, sizeof(s_ha_token), settings->ha_token);
    copy_config_string(s_weather_entity, sizeof(s_weather_entity),
                       settings->weather_entity);
    for (int i = 0; i < HA_LIGHT_COUNT; i++) {
        copy_config_string(s_light_entities[i], SETTINGS_ENTITY_MAX,
                           settings->light_entity[i]);
    }
}

static bool configured(void)
{
    /* Both URL and token are required. The token is never logged. */
    return s_ha_url[0] != '\0' && s_ha_token[0] != '\0';
}

static bool any_entity_configured(void)
{
    for (int i = 0; i < HA_LIGHT_COUNT; i++) {
        if (entity_configured(s_light_entities[i])) {
            return true;
        }
    }
    return entity_configured(s_weather_entity);
}

static int light_index_for_entity(const char *entity_id)
{
    if (entity_id == NULL) {
        return -1;
    }
    for (int i = 0; i < HA_LIGHT_COUNT; i++) {
        if (entity_configured(s_light_entities[i]) &&
            strcmp(s_light_entities[i], entity_id) == 0) {
            return i;
        }
    }
    return -1;
}

static int sublight_index_for_entity(const char *entity_id)
{
    if (entity_id == NULL) {
        return -1;
    }
    for (int i = 0; i < HA_SUBLIGHT_COUNT; i++) {
        if (strcmp(k_sublight_entities[i], entity_id) == 0) {
            return i;
        }
    }
    return -1;
}

/* Panel that groups a member bulb: 0 = Quincho (bulbs 0..3), 1 = Living. */
static int sublight_parent(int sub_index)
{
    return sub_index < HA_SUBLIGHT_LIVING_FIRST ? 0 : 1;
}

static void set_state(ha_state_t state)
{
    portENTER_CRITICAL(&s_lock);
    s_state = state;
    portEXIT_CRITICAL(&s_lock);
}

/* One failure episode per pause: a REST 401 and a WebSocket auth_invalid
 * for the same attempt bump the backoff only once. */
static void auth_mark_failed(void)
{
    const int64_t now = esp_timer_get_time();
    bool first = false;
    int64_t delay_us = 0;

    portENTER_CRITICAL(&s_lock);
    if (!s_auth_failed) {
        first = true;
        s_auth_failed = true;
        delay_us = s_auth_backoff_us;
        s_auth_retry_us = now + delay_us;
        s_auth_backoff_us = delay_us * 2 > HA_AUTH_BACKOFF_MAX_US
                                ? HA_AUTH_BACKOFF_MAX_US
                                : delay_us * 2;
    }
    s_state = HA_OFFLINE;
    portEXIT_CRITICAL(&s_lock);

    if (first) {
        ESP_LOGE(TAG, "Home Assistant rejected the token; retrying in %d s",
                 (int)(delay_us / 1000000));
    }
}

static void auth_mark_ok(void)
{
    portENTER_CRITICAL(&s_lock);
    s_auth_backoff_us = HA_AUTH_BACKOFF_MIN_US;
    portEXIT_CRITICAL(&s_lock);
}

/* Worker: end the pause when its time has come. */
static bool auth_retry_due(int64_t now)
{
    bool due = false;
    portENTER_CRITICAL(&s_lock);
    if (s_auth_failed && now >= s_auth_retry_us) {
        s_auth_failed = false;
        due = true;
    }
    portEXIT_CRITICAL(&s_lock);
    return due;
}

/* Worker: ha_client_retry_now() ends the pause and resets the backoff. */
static bool take_retry_request(void)
{
    portENTER_CRITICAL(&s_lock);
    const bool requested = s_retry_requested;
    s_retry_requested = false;
    if (requested) {
        s_auth_failed = false;
        s_auth_backoff_us = HA_AUTH_BACKOFF_MIN_US;
    }
    portEXIT_CRITICAL(&s_lock);
    return requested;
}

/* Panel sent (or is about to send) an off for this light. A group reports
 * off when its members go off and the reverse, so stamp both. */
static void stamp_off_sent(bool is_sublight, int index)
{
    const int64_t now = esp_timer_get_time();

    portENTER_CRITICAL(&s_lock);
    if (is_sublight) {
        s_sublight_off[index].off_sent_us = now;
        s_light_off[sublight_parent(index)].off_sent_us = now;
    } else {
        s_light_off[index].off_sent_us = now;
        for (int i = 0; i < HA_SUBLIGHT_COUNT; i++) {
            if (sublight_parent(i) == index) {
                s_sublight_off[i].off_sent_us = now;
            }
        }
    }
    portEXIT_CRITICAL(&s_lock);
}

static void mark_light_unavailable(int index)
{
    if (index < 0 || index >= HA_LIGHT_COUNT) {
        return;
    }
    portENTER_CRITICAL(&s_lock);
    s_lights[index].available = false;
    portEXIT_CRITICAL(&s_lock);
}

static void mark_sublight_unavailable(int sub_index)
{
    if (sub_index < 0 || sub_index >= HA_SUBLIGHT_COUNT) {
        return;
    }
    portENTER_CRITICAL(&s_lock);
    s_sublights[sub_index].available = false;
    portEXIT_CRITICAL(&s_lock);
}

static void mark_weather_unavailable(void)
{
    portENTER_CRITICAL(&s_lock);
    s_weather.available = false;
    portEXIT_CRITICAL(&s_lock);
}

static bool build_config(void)
{
    const char *url = s_ha_url;
    size_t len = strlen(url);
    while (len > 0 && url[len - 1] == '/') {
        len--;
    }

    if (strncmp(url, "https://", 8) == 0 || strncmp(url, "wss://", 6) == 0) {
        ESP_LOGE(TAG, "HTTPS/TLS not enabled in M7b; staying offline");
        return false;
    }

    size_t scheme_len;
    if (strncmp(url, "http://", 7) == 0) {
        scheme_len = 7;
    } else if (strncmp(url, "ws://", 5) == 0) {
        scheme_len = 5;
    } else {
        ESP_LOGE(TAG, "HA URL must start with http:// (or ws://); staying offline");
        return false;
    }
    if (len <= scheme_len || url[scheme_len] == '/') {
        ESP_LOGE(TAG, "HA URL has no host; staying offline");
        return false;
    }

    const size_t host_len = len - scheme_len;
    if (host_len >= sizeof(s_rest_base) - sizeof("http://") ||
        host_len >= sizeof(s_ws_uri) - sizeof("ws:///api/websocket")) {
        ESP_LOGE(TAG, "HA URL is too long; staying offline");
        return false;
    }

    char host[sizeof(s_ws_uri)];
    memcpy(host, url + scheme_len, host_len);
    host[host_len] = '\0';

    strlcpy(s_rest_base, "http://", sizeof(s_rest_base));
    if (strlcat(s_rest_base, host, sizeof(s_rest_base)) >= sizeof(s_rest_base)) {
        ESP_LOGE(TAG, "HA REST URL is too long; staying offline");
        return false;
    }

    strlcpy(s_ws_uri, "ws://", sizeof(s_ws_uri));
    if (strlcat(s_ws_uri, host, sizeof(s_ws_uri)) >= sizeof(s_ws_uri) ||
        strlcat(s_ws_uri, "/api/websocket", sizeof(s_ws_uri)) >= sizeof(s_ws_uri)) {
        ESP_LOGE(TAG, "HA WebSocket URL is too long; staying offline");
        return false;
    }

    strlcpy(s_auth_header, "Bearer ", sizeof(s_auth_header));
    if (strlcat(s_auth_header, s_ha_token, sizeof(s_auth_header)) >=
        sizeof(s_auth_header)) {
        ESP_LOGE(TAG, "HA token is too long; staying offline");
        return false;
    }
    return true;
}

static bool parse_brightness(const cJSON *attributes, int *out)
{
    if (!cJSON_IsObject(attributes) || out == NULL) {
        return false;
    }

    const cJSON *raw = cJSON_GetObjectItemCaseSensitive(attributes, "brightness");
    if (cJSON_IsNumber(raw)) {
        int value = (int)(raw->valuedouble + 0.5);
        if (value < 0) {
            value = 0;
        } else if (value > 255) {
            value = 255;
        }
        *out = value;
        return true;
    }

    const cJSON *pct = cJSON_GetObjectItemCaseSensitive(attributes, "brightness_pct");
    if (cJSON_IsNumber(pct)) {
        int value = (int)(pct->valuedouble + 0.5);
        if (value < 0) {
            value = 0;
        } else if (value > 100) {
            value = 100;
        }
        *out = (value * 255 + 50) / 100;
        return true;
    }
    return false;
}

/* One HA color mode name -> its HA_COLOR_MODE_* bit (0 if unknown;
 * "onoff" counts as brightness). */
static uint32_t color_mode_bit(const char *mode)
{
    static const struct {
        const char *name;
        uint32_t bit;
    } k_modes[] = {
        {"brightness", HA_COLOR_MODE_BRIGHTNESS},
        {"onoff", HA_COLOR_MODE_BRIGHTNESS},
        {"color_temp", HA_COLOR_MODE_COLOR_TEMP},
        {"hs", HA_COLOR_MODE_HS},
        {"rgb", HA_COLOR_MODE_RGB},
        {"xy", HA_COLOR_MODE_XY},
        {"white", HA_COLOR_MODE_WHITE},
        {"rgbw", HA_COLOR_MODE_RGBW},
        {"rgbww", HA_COLOR_MODE_RGBWW},
    };
    for (size_t i = 0; i < sizeof(k_modes) / sizeof(k_modes[0]); i++) {
        if (strcmp(mode, k_modes[i].name) == 0) {
            return k_modes[i].bit;
        }
    }
    return 0;
}

/* The current "color_mode"; false when absent, null (light off) or unknown,
 * so the caller keeps the last known mode. */
static bool parse_color_mode(const cJSON *attributes, uint32_t *out)
{
    const cJSON *mode = cJSON_GetObjectItemCaseSensitive(attributes, "color_mode");
    if (!cJSON_IsString(mode) || mode->valuestring == NULL) {
        return false;
    }
    const uint32_t bit = color_mode_bit(mode->valuestring);
    if (bit == 0) {
        return false;
    }
    *out = bit;
    return true;
}

static bool parse_color_modes(const cJSON *attributes, uint32_t *out)
{
    if (!cJSON_IsObject(attributes) || out == NULL) {
        return false;
    }

    const cJSON *modes =
        cJSON_GetObjectItemCaseSensitive(attributes, "supported_color_modes");
    if (!cJSON_IsArray(modes)) {
        return false;
    }

    uint32_t mask = 0;
    const cJSON *item = NULL;
    cJSON_ArrayForEach(item, modes) {
        if (!cJSON_IsString(item)) {
            continue;
        }
        mask |= color_mode_bit(item->valuestring);
    }

    *out = mask != 0 ? mask : HA_COLOR_MODE_BRIGHTNESS;
    return true;
}

static int parse_effect_list(const cJSON *attributes,
                             char out[HA_EFFECT_COUNT][HA_EFFECT_NAME_MAX])
{
    if (!cJSON_IsObject(attributes)) {
        return -1;
    }
    const cJSON *list = cJSON_GetObjectItemCaseSensitive(attributes, "effect_list");
    if (!cJSON_IsArray(list)) {
        return -1;
    }

    int count = 0;
    const cJSON *item = NULL;
    cJSON_ArrayForEach(item, list) {
        if (!cJSON_IsString(item) || count >= HA_EFFECT_COUNT) {
            continue;
        }
        strlcpy(out[count], item->valuestring, HA_EFFECT_NAME_MAX);
        count++;
    }
    return count;
}

static void hs_to_rgb(float hue, float saturation, uint8_t out[3])
{
    hue = fmodf(hue, 360.0f);
    if (hue < 0.0f) {
        hue += 360.0f;
    }
    saturation /= 100.0f;
    if (saturation < 0.0f) {
        saturation = 0.0f;
    } else if (saturation > 1.0f) {
        saturation = 1.0f;
    }

    const float value = 1.0f;
    const float chroma = value * saturation;
    const float x = chroma * (1.0f - fabsf(fmodf(hue / 60.0f, 2.0f) - 1.0f));
    const float m = value - chroma;
    float red = 0.0f;
    float green = 0.0f;
    float blue = 0.0f;

    if (hue < 60.0f) {
        red = chroma;
        green = x;
    } else if (hue < 120.0f) {
        red = x;
        green = chroma;
    } else if (hue < 180.0f) {
        green = chroma;
        blue = x;
    } else if (hue < 240.0f) {
        green = x;
        blue = chroma;
    } else if (hue < 300.0f) {
        red = x;
        blue = chroma;
    } else {
        red = chroma;
        blue = x;
    }

    out[0] = (uint8_t)((red + m) * 255.0f + 0.5f);
    out[1] = (uint8_t)((green + m) * 255.0f + 0.5f);
    out[2] = (uint8_t)((blue + m) * 255.0f + 0.5f);
}

static bool parse_rgb(const cJSON *attributes, uint8_t out[3])
{
    if (!cJSON_IsObject(attributes) || out == NULL) {
        return false;
    }

    const cJSON *rgb = cJSON_GetObjectItemCaseSensitive(attributes, "rgb_color");
    if (cJSON_IsArray(rgb) && cJSON_GetArraySize(rgb) >= 3) {
        for (int i = 0; i < 3; i++) {
            const cJSON *item = cJSON_GetArrayItem(rgb, i);
            if (!cJSON_IsNumber(item)) {
                return false;
            }
            int value = (int)(item->valuedouble + 0.5);
            if (value < 0) {
                value = 0;
            } else if (value > 255) {
                value = 255;
            }
            out[i] = (uint8_t)value;
        }
        return true;
    }

    const cJSON *hs = cJSON_GetObjectItemCaseSensitive(attributes, "hs_color");
    if (cJSON_IsArray(hs) && cJSON_GetArraySize(hs) >= 2) {
        const cJSON *hue = cJSON_GetArrayItem(hs, 0);
        const cJSON *sat = cJSON_GetArrayItem(hs, 1);
        if (cJSON_IsNumber(hue) && cJSON_IsNumber(sat)) {
            hs_to_rgb((float)hue->valuedouble, (float)sat->valuedouble, out);
            return true;
        }
    }
    return false;
}

/* These Tuya bulbs respond inversely to color_temp_kelvin: a higher Kelvin
 * value actually produces a warmer light. The UI slider is warm on the left
 * (2700K) and cool on the right (6500K), so we invert Kelvin at the HA
 * boundary so the physical output matches the slider direction. The mapping is
 * an involution (invert(invert(k)) == k), so the same helper converts in both
 * directions (UI <-> HA). */
static int invert_kelvin(int k)
{
    return (HA_TEMP_MIN_K + HA_TEMP_MAX_K) - k;
}

static bool parse_color_temp_kelvin(const cJSON *attributes, int *out)
{
    if (!cJSON_IsObject(attributes) || out == NULL) {
        return false;
    }

    const cJSON *kelvin =
        cJSON_GetObjectItemCaseSensitive(attributes, "color_temp_kelvin");
    if (cJSON_IsNumber(kelvin)) {
        int value = (int)(kelvin->valuedouble + 0.5);
        if (value < 1000) {
            value = 1000;
        } else if (value > 10000) {
            value = 10000;
        }
        *out = invert_kelvin(value);
        return true;
    }

    const cJSON *mired = cJSON_GetObjectItemCaseSensitive(attributes, "color_temp");
    if (cJSON_IsNumber(mired) && mired->valuedouble > 0.0) {
        int value = (int)(1000000.0 / mired->valuedouble + 0.5);
        if (value < 1000) {
            value = 1000;
        } else if (value > 10000) {
            value = 10000;
        }
        *out = invert_kelvin(value);
        return true;
    }
    return false;
}

static bool parse_name(const cJSON *attributes, char *out, size_t out_size)
{
    if (!cJSON_IsObject(attributes) || out == NULL || out_size == 0) {
        return false;
    }
    const cJSON *name =
        cJSON_GetObjectItemCaseSensitive(attributes, "friendly_name");
    if (!cJSON_IsString(name)) {
        return false;
    }
    strlcpy(out, name->valuestring, out_size);
    return true;
}

/* The running effect from a full attributes object. A missing or null
 * "effect" (HA reports null once an effect ends) and the "none" / "off"
 * values some integrations use all mean no effect: out becomes "" and the
 * caller clears the stored effect. */
static bool parse_effect(const cJSON *attributes, char *out, size_t out_size)
{
    if (!cJSON_IsObject(attributes) || out == NULL || out_size == 0) {
        return false;
    }
    out[0] = '\0';
    const cJSON *effect = cJSON_GetObjectItemCaseSensitive(attributes, "effect");
    if (!cJSON_IsString(effect) || effect->valuestring == NULL) {
        return true;
    }
    static const char *const k_no_effect[] = {"none", "off"};
    for (size_t k = 0; k < sizeof(k_no_effect) / sizeof(k_no_effect[0]); k++) {
        /* ASCII case-insensitive match against a lowercase word. */
        const char *a = effect->valuestring;
        const char *b = k_no_effect[k];
        while (*a != '\0' && *b != '\0' && (char)(*a | 0x20) == *b) {
            a++;
            b++;
        }
        if (*a == '\0' && *b == '\0') {
            return true;
        }
    }
    strlcpy(out, effect->valuestring, out_size);
    return true;
}

static const char *light_base(const char *entity)
{
    if (entity == NULL) {
        return "";
    }
    return strncmp(entity, "light.", 6) == 0 ? entity + 6 : entity;
}

bool ha_client_script_entity(int index, char *out, size_t out_size)
{
    if (out == NULL || out_size == 0 || index < 0 || index >= HA_LIGHT_COUNT) {
        return false;
    }
    const char *entity = s_light_entities[index];
    if (!entity_configured(entity)) {
        out[0] = '\0';
        return false;
    }
    const int written = snprintf(out, out_size, "script.%s_fx", light_base(entity));
    if (written <= 0 || (size_t)written >= out_size) {
        out[0] = '\0';
        return false;
    }
    return true;
}

/* Light key -> true when it targets this light (and, for a panel, its member
 * bulbs). */
static bool slot_key_targets(int key, bool is_sublight, int index)
{
    if (key >= HA_SLOT_SCRIPT_BASE) {
        return false;
    }
    if (key >= HA_SLOT_SUB_BASE) {
        const int sub = (key - HA_SLOT_SUB_BASE) / HA_LIGHT_CMD_KINDS;
        return is_sublight ? sub == index : sublight_parent(sub) == index;
    }
    return !is_sublight && key / HA_LIGHT_CMD_KINDS == index;
}

/* Caller holds s_lock. After an external off, drop queued commands that
 * would turn the light back on (RGB/TEMP/EFFECT, ONOFF with on) so a pending
 * FX send cannot undo it before the UI stops the FX. A panel's member bulbs
 * go too; a bulb's external off only clears that bulb. Offs and script
 * commands stay. */
static void cmd_slots_drop_turn_on_locked(bool is_sublight, int index)
{
    int kept = 0;
    for (int i = 0; i < s_slot_fifo_len; i++) {
        const int key = s_slot_fifo[i];
        const ha_cmd_t *cmd = &s_slots[key];
        const bool turn_on =
            cmd->light_cmd != HA_LIGHT_CMD_ONOFF || cmd->on;
        if (slot_key_targets(key, is_sublight, index) && turn_on) {
            s_slot_busy[key] = false;
            continue;
        }
        s_slot_fifo[kept++] = (uint8_t)key;
    }
    s_slot_fifo_len = kept;
}

static void apply_light_json_to(ha_light_state_t *dst, light_off_track_t *track,
                                int index, bool is_sublight,
                                const cJSON *state_obj)
{
    if (dst == NULL || track == NULL) {
        return;
    }

    bool available = false;
    bool on = false;
    int brightness = 0;
    bool have_brightness = false;
    char name[HA_LIGHT_NAME_MAX] = {0};
    bool have_name = false;
    uint32_t color_modes = 0;
    bool have_color_modes = false;
    uint32_t color_mode = 0;
    bool have_color_mode = false;
    int min_k = 0;
    int max_k = 0;
    bool have_min_k = false;
    bool have_max_k = false;
    int color_temp_k = 0;
    bool have_color_temp = false;
    uint8_t rgb[3] = {0};
    bool have_rgb = false;
    char effects[HA_EFFECT_COUNT][HA_EFFECT_NAME_MAX] = {{0}};
    int effect_count = -1;
    char effect[HA_EFFECT_NAME_MAX] = {0};
    bool have_effect = false;

    if (cJSON_IsObject(state_obj)) {
        const cJSON *state = cJSON_GetObjectItemCaseSensitive(state_obj, "state");
        const cJSON *attributes =
            cJSON_GetObjectItemCaseSensitive(state_obj, "attributes");

        if (cJSON_IsString(state)) {
            if (strcmp(state->valuestring, "on") == 0) {
                on = true;
                available = true;
            } else if (strcmp(state->valuestring, "off") == 0) {
                available = true;
            }
        }

        if (available && cJSON_IsObject(attributes)) {
            have_brightness = parse_brightness(attributes, &brightness);
            have_name = parse_name(attributes, name, sizeof(name));
            have_color_modes = parse_color_modes(attributes, &color_modes);
            have_color_mode = parse_color_mode(attributes, &color_mode);

            const cJSON *min_value =
                cJSON_GetObjectItemCaseSensitive(attributes, "min_color_temp_kelvin");
            if (cJSON_IsNumber(min_value)) {
                min_k = (int)(min_value->valuedouble + 0.5);
                have_min_k = true;
            }
            const cJSON *max_value =
                cJSON_GetObjectItemCaseSensitive(attributes, "max_color_temp_kelvin");
            if (cJSON_IsNumber(max_value)) {
                max_k = (int)(max_value->valuedouble + 0.5);
                have_max_k = true;
            }
            have_color_temp = parse_color_temp_kelvin(attributes, &color_temp_k);
            have_rgb = parse_rgb(attributes, rgb);
            effect_count = parse_effect_list(attributes, effects);
            have_effect = parse_effect(attributes, effect, sizeof(effect));
        }
    }

    const int64_t now = esp_timer_get_time();
    bool external_off = false;
    bool effect_changed = false;
    char old_effect[HA_EFFECT_NAME_MAX] = {0};

    portENTER_CRITICAL(&s_lock);
    /* A report from HA (never the optimistic update after a POST). */
    dst->report_seq++;
    if (available) {
        ha_light_report_t *r = &dst->reported;
        r->on = on;
        r->brightness = have_brightness ? brightness : -1;
        r->color_temp_k = have_color_temp ? color_temp_k : 0;
        if (have_rgb) {
            memcpy(r->rgb, rgb, sizeof(r->rgb));
        } else {
            memset(r->rgb, 0, sizeof(r->rgb));
        }
        strlcpy(r->effect, have_effect ? effect : "", sizeof(r->effect));
    }
    if (available) {
        /* Count an on -> off edge in what HA reports, unless it is the echo
         * of an off the panel sent recently. */
        if (track->reported_on && !on &&
            (track->off_sent_us == 0 ||
             now - track->off_sent_us > HA_OFF_ECHO_WINDOW_US)) {
            dst->external_off_seq++;
            external_off = true;
            cmd_slots_drop_turn_on_locked(is_sublight, index);
        }
        track->reported_on = on;
    }
    if (available && !have_brightness) {
        brightness = dst->brightness;
        if (brightness <= 0) {
            brightness = 255;
        }
    }
    const bool changed = !dst->available || dst->on != on ||
                         (available && dst->brightness != brightness);
    if (!available) {
        dst->available = false;
    } else {
        if (on && brightness < 1) {
            brightness = 1;
        }
        dst->on = on;
        dst->brightness = brightness;
        dst->available = true;

        if (have_name) {
            strlcpy(dst->name, name, sizeof(dst->name));
        }
        if (have_color_modes) {
            dst->color_modes = color_modes;
        } else if (dst->color_modes == 0) {
            dst->color_modes = HA_COLOR_MODE_BRIGHTNESS;
        }
        if (have_color_mode) {
            dst->color_mode = color_mode;
        }
        if (have_min_k) {
            dst->min_color_temp_k = (uint16_t)min_k;
        }
        if (have_max_k) {
            dst->max_color_temp_k = (uint16_t)max_k;
        }
        if (dst->min_color_temp_k == 0) {
            dst->min_color_temp_k = 2700;
        }
        if (dst->max_color_temp_k == 0) {
            dst->max_color_temp_k = 6500;
        }
        if (have_color_temp) {
            dst->color_temp_k = color_temp_k;
        } else if (dst->color_temp_k == 0) {
            dst->color_temp_k =
                (dst->min_color_temp_k + dst->max_color_temp_k) / 2;
        }
        if (have_rgb) {
            memcpy(dst->rgb, rgb, sizeof(dst->rgb));
        }
        if (effect_count >= 0) {
            memset(dst->effects, 0, sizeof(dst->effects));
            for (int i = 0; i < effect_count && i < HA_EFFECT_COUNT; i++) {
                strlcpy(dst->effects[i], effects[i], sizeof(dst->effects[i]));
            }
            dst->effect_count = effect_count;
        }
        if (have_effect) {
            if (strcmp(dst->effect, effect) != 0) {
                strlcpy(old_effect, dst->effect, sizeof(old_effect));
                effect_changed = true;
            }
            strlcpy(dst->effect, effect, sizeof(dst->effect));
        }
    }
    portEXIT_CRITICAL(&s_lock);

    /* What the bulbs really report (a null effect arrives as ""). */
    if (effect_changed) {
        ESP_LOGI(TAG, "%s %d effect '%s' -> '%s'",
                 is_sublight ? "sublight" : "light", index, old_effect, effect);
    }

    if (available && changed) {
        ESP_LOGI(TAG, "%s %d: %s %d/255", is_sublight ? "sublight" : "light",
                 index, on ? "on" : "off", brightness);
    }
    if (external_off) {
        ESP_LOGI(TAG, "%s %d turned off outside the panel",
                 is_sublight ? "sublight" : "light", index);
    }
}

static void apply_light_json(int index, const cJSON *state_obj)
{
    if (index < 0 || index >= HA_LIGHT_COUNT) {
        return;
    }
    apply_light_json_to(&s_lights[index], &s_light_off[index], index, false,
                        state_obj);
}

static void apply_sublight_json(int sub_index, const cJSON *state_obj)
{
    if (sub_index < 0 || sub_index >= HA_SUBLIGHT_COUNT) {
        return;
    }
    apply_light_json_to(&s_sublights[sub_index], &s_sublight_off[sub_index],
                        sub_index, true, state_obj);
}

/* ------------------------------------------------------------------------- */
/* Weather parsing                                                           */
/* ------------------------------------------------------------------------- */

static const char *const k_weekday_short[7] = {
    "SUN", "MON", "TUE", "WED", "THU", "FRI", "SAT",
};

/* Advance a daily forecast label by one day. Used to extrapolate the missing
 * 7th day when the integration only returns six entries. */
static void forecast_label_advance_day(char *label, size_t size)
{
    if (label == NULL || size == 0) {
        return;
    }
    for (int d = 0; d < 7; d++) {
        if (strcmp(label, k_weekday_short[d]) == 0) {
            strlcpy(label, k_weekday_short[(d + 1) % 7], size);
            return;
        }
    }
    if (strcmp(label, "TODAY") == 0) {
        const time_t now = time(NULL);
        struct tm local;
        if (localtime_r(&now, &local) != NULL && local.tm_wday >= 0 &&
            local.tm_wday < 7) {
            strlcpy(label, k_weekday_short[(local.tm_wday + 1) % 7], size);
        } else {
            strlcpy(label, k_weekday_short[1], size);
        }
    }
}

/* Days since 1970-01-01 (Howard Hinnant's civil calendar algorithm). */
static int64_t days_from_civil(int year, int month, int day)
{
    int y = year;
    y -= month <= 2;
    const int era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = (unsigned)(y - era * 400);
    const unsigned doy =
        (unsigned)((153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + day - 1);
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return (int64_t)era * 146097 + (int64_t)doe - 719468;
}

/* HA returns forecast datetimes as ISO-8601 UTC strings. Convert them with the
 * configured timezone so the hourly slots read in local time. */
static bool iso_to_local_tm(const char *iso, struct tm *out)
{
    int year = 0;
    int month = 0;
    int day = 0;
    int hour = 0;
    int minute = 0;
    int second = 0;

    if (iso == NULL || out == NULL) {
        return false;
    }
    if (sscanf(iso, "%d-%d-%dT%d:%d:%d", &year, &month, &day, &hour, &minute,
               &second) != 6) {
        return false;
    }
    if (month < 1 || month > 12 || day < 1 || day > 31) {
        return false;
    }

    const int64_t days = days_from_civil(year, month, day);
    const time_t epoch =
        (time_t)(days * 86400 +
                 (int64_t)hour * 3600 + (int64_t)minute * 60 + second);
    return localtime_r(&epoch, out) != NULL;
}

static void hourly_forecast_label(const char *datetime, char *out,
                                  size_t out_size)
{
    struct tm local;
    if (iso_to_local_tm(datetime, &local)) {
        snprintf(out, out_size, "%02d:%02d", local.tm_hour, local.tm_min);
        return;
    }

    const char *t = datetime != NULL ? strchr(datetime, 'T') : NULL;
    if (t != NULL && strlen(t + 1) >= 5) {
        snprintf(out, out_size, "%.5s", t + 1);
        return;
    }
    strlcpy(out, "--:--", out_size);
}

static void daily_forecast_label(const char *datetime, int index, char *out,
                                 size_t out_size)
{
    if (index == 0) {
        strlcpy(out, "TODAY", out_size);
        return;
    }

    int year = 0;
    int month = 0;
    int day = 0;
    if (datetime != NULL &&
        sscanf(datetime, "%d-%d-%d", &year, &month, &day) == 3 &&
        month >= 1 && month <= 12 && day >= 1 && day <= 31) {
        /* Sakamoto's day-of-week. */
        static const int t[] = { 0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4 };
        int y = year;
        if (month < 3) {
            y -= 1;
        }
        int dow = (y + y / 4 - y / 100 + y / 400 + t[month - 1] + day) % 7;
        if (dow < 0) {
            dow += 7;
        }
        strlcpy(out, k_weekday_short[dow], out_size);
        return;
    }
    snprintf(out, out_size, "DAY %d", index + 1);
}

static void parse_forecast_item(const cJSON *item, bool is_daily, int index,
                                ha_forecast_item_t *out)
{
    if (out == NULL) {
        return;
    }
    memset(out, 0, sizeof(*out));
    out->precip_pct = -1;

    if (!cJSON_IsObject(item)) {
        return;
    }

    const cJSON *condition =
        cJSON_GetObjectItemCaseSensitive(item, "condition");
    const cJSON *temperature =
        cJSON_GetObjectItemCaseSensitive(item, "temperature");
    const cJSON *templow = cJSON_GetObjectItemCaseSensitive(item, "templow");
    const cJSON *precip = cJSON_GetObjectItemCaseSensitive(
        item, "precipitation_probability");
    const cJSON *datetime =
        cJSON_GetObjectItemCaseSensitive(item, "datetime");

    if (cJSON_IsNumber(temperature)) {
        out->temp_high_c = (float)temperature->valuedouble;
    }
    if (cJSON_IsNumber(templow)) {
        out->temp_low_c = (float)templow->valuedouble;
        out->has_low = true;
    }
    if (cJSON_IsNumber(precip)) {
        int pct = (int)(precip->valuedouble + 0.5);
        if (pct < 0) {
            pct = 0;
        } else if (pct > 100) {
            pct = 100;
        }
        out->precip_pct = pct;
    }
    strlcpy(out->condition,
            cJSON_IsString(condition) ? condition->valuestring : "cloudy",
            sizeof(out->condition));

    const char *dt = cJSON_IsString(datetime) ? datetime->valuestring : NULL;
    if (is_daily) {
        daily_forecast_label(dt, index, out->label, sizeof(out->label));
    } else {
        hourly_forecast_label(dt, out->label, sizeof(out->label));
    }
    out->valid = true;
}

static int parse_forecast_array(const cJSON *array, ha_forecast_item_t *out,
                                int max_count, bool is_daily)
{
    if (!cJSON_IsArray(array) || out == NULL || max_count <= 0) {
        return 0;
    }

    const int total = cJSON_GetArraySize(array);
    /* Hourly data arrives one entry per hour; the six cards show every third
     * hour (+0h, +3h ... +15h, an 18 hour span). Short arrays (or integrations
     * that already aggregate) keep a stride of one. */
    const int stride = (!is_daily && total >= 7) ? 3 : 1;

    int count = 0;
    for (int slot = 0; slot < max_count; slot++) {
        const int src_idx = slot * stride;
        if (src_idx >= total) {
            break;
        }
        parse_forecast_item(cJSON_GetArrayItem(array, src_idx), is_daily, slot,
                            &out[slot]);
        count++;
    }
    return count;
}

static void apply_weather_json(const cJSON *state_obj)
{
    bool available = false;
    float temperature_c = 0.0f;
    int humidity_pct = -1;
    float wind_speed = -1.0f;
    float pressure_hpa = -1.0f;
    char condition[sizeof(s_weather.condition)] = {0};
    ha_forecast_item_t fallback[HA_FORECAST_DAILY_COUNT];
    int fallback_count = 0;

    if (cJSON_IsObject(state_obj)) {
        const cJSON *state = cJSON_GetObjectItemCaseSensitive(state_obj, "state");
        const cJSON *attributes =
            cJSON_GetObjectItemCaseSensitive(state_obj, "attributes");
        const cJSON *temperature =
            cJSON_IsObject(attributes)
                ? cJSON_GetObjectItemCaseSensitive(attributes, "temperature")
                : NULL;

        if (cJSON_IsString(state) && cJSON_IsNumber(temperature)) {
            available = true;
            temperature_c = (float)temperature->valuedouble;
            strlcpy(condition, state->valuestring, sizeof(condition));
        }

        if (available && cJSON_IsObject(attributes)) {
            const cJSON *humidity =
                cJSON_GetObjectItemCaseSensitive(attributes, "humidity");
            if (cJSON_IsNumber(humidity)) {
                humidity_pct = (int)(humidity->valuedouble + 0.5);
            }
            const cJSON *wind =
                cJSON_GetObjectItemCaseSensitive(attributes, "wind_speed");
            if (cJSON_IsNumber(wind)) {
                wind_speed = (float)wind->valuedouble;
            }
            const cJSON *pressure =
                cJSON_GetObjectItemCaseSensitive(attributes, "pressure");
            if (cJSON_IsNumber(pressure)) {
                pressure_hpa = (float)pressure->valuedouble;
            }

            /* Older/other integrations expose a daily forecast array as an
             * attribute instead of the get_forecasts service. */
            const cJSON *forecast =
                cJSON_GetObjectItemCaseSensitive(attributes, "forecast");
            if (cJSON_IsArray(forecast)) {
                fallback_count = parse_forecast_array(
                    forecast, fallback, HA_FORECAST_DAILY_COUNT, true);
            }
        }
    }

    portENTER_CRITICAL(&s_lock);
    const bool changed = !s_weather.available ||
                         s_weather.temperature_c != temperature_c ||
                         s_weather.humidity_pct != humidity_pct ||
                         s_weather.wind_speed != wind_speed ||
                         s_weather.pressure_hpa != pressure_hpa ||
                         strcmp(s_weather.condition, condition) != 0;
    s_weather.available = available;
    if (available) {
        s_weather.temperature_c = temperature_c;
        s_weather.humidity_pct = humidity_pct;
        s_weather.wind_speed = wind_speed;
        s_weather.pressure_hpa = pressure_hpa;
        memcpy(s_weather.condition, condition, sizeof(s_weather.condition));
        /* Hourly/daily arrays are owned by the REST forecast sync; a
         * WebSocket state push must never wipe them. */
        if (s_weather.daily_count == 0 && fallback_count > 0) {
            memcpy(s_weather.daily, fallback,
                   sizeof(fallback[0]) * (size_t)fallback_count);
            s_weather.daily_count = fallback_count;
        }
    }
    portEXIT_CRITICAL(&s_lock);

    if (available && changed) {
        ESP_LOGI(TAG, "weather: %s %.1f C %d%% %.1f", condition, temperature_c,
                 humidity_pct, wind_speed);
    }
}

static esp_err_t http_event_cb(esp_http_client_event_t *event)
{
    http_rx_t *rx = (http_rx_t *)event->user_data;
    if (event->event_id != HTTP_EVENT_ON_DATA || rx == NULL || rx->buf == NULL ||
        rx->cap <= 1 || event->data == NULL || event->data_len <= 0) {
        return ESP_OK;
    }

    const size_t available = rx->cap - 1 - rx->len;
    size_t copy = (size_t)event->data_len;
    if (copy > available) {
        copy = available;
        rx->truncated = true;
    }
    if (copy > 0) {
        memcpy(rx->buf + rx->len, event->data, copy);
        rx->len += copy;
    }
    return ESP_OK;
}

/* Outcome of one REST call. Only REST_TRANSPORT and REST_AUTH cut a sync
 * short; a missing entity or a 4xx/5xx for one item does not. */
typedef enum {
    REST_OK = 0,
    REST_NOT_FOUND,  /* 404: entity or service does not exist */
    REST_HTTP_ERROR, /* other non-2xx status, truncated body, bad JSON */
    REST_AUTH,       /* 401/403: token rejected */
    REST_TRANSPORT,  /* no connection, timeout, connection lost, no memory */
} rest_result_t;

static bool rest_fatal(rest_result_t result)
{
    return result == REST_TRANSPORT || result == REST_AUTH;
}

/* One keep-alive HTTP connection for all REST traffic; only the worker task
 * touches it. Recreated after any transport error. */
static esp_http_client_handle_t s_http;
static bool s_http_used; /* the handle already completed a request */
static http_rx_t s_http_rx;

static void http_client_drop(void)
{
    if (s_http != NULL) {
        esp_http_client_cleanup(s_http);
        s_http = NULL;
    }
    s_http_used = false;
}

static esp_http_client_handle_t http_client_get(const char *url)
{
    if (s_http != NULL) {
        return s_http;
    }

    esp_http_client_config_t config = {
        .url = url,
        .timeout_ms = HA_HTTP_TIMEOUT_MS,
        .buffer_size = HA_REST_HTTP_RX_BUF_SIZE,
        .buffer_size_tx = HA_REST_HTTP_TX_BUF_SIZE,
        .disable_auto_redirect = true,
        .event_handler = http_event_cb,
        .user_data = &s_http_rx,
        /* TCP keep-alive probes find a dead peer on an idle connection; the
         * HTTP connection itself is reused because the client speaks
         * HTTP/1.1 and HA keeps it open. */
        .keep_alive_enable = true,
        .keep_alive_idle = 30,
        .keep_alive_interval = 10,
        .keep_alive_count = 3,
    };

    s_http = esp_http_client_init(&config);
    if (s_http == NULL) {
        return NULL;
    }
    if (esp_http_client_set_header(s_http, "Authorization", s_auth_header) != ESP_OK ||
        esp_http_client_set_header(s_http, "Accept", "application/json") != ESP_OK) {
        http_client_drop();
        return NULL;
    }
    s_http_used = false;
    return s_http;
}

/* One request on the shared handle. Returns the esp_http_client error; on
 * success *status holds the HTTP status code. */
static esp_err_t rest_attempt(const char *url, bool post, const char *body,
                              char *rx, size_t rx_cap, int *status)
{
    esp_http_client_handle_t client = http_client_get(url);
    if (client == NULL) {
        return ESP_ERR_NO_MEM;
    }

    s_http_rx.buf = rx;
    s_http_rx.cap = rx_cap;
    s_http_rx.len = 0;
    s_http_rx.truncated = false;
    if (rx != NULL && rx_cap > 0) {
        rx[0] = '\0';
    }

    esp_err_t err = esp_http_client_set_url(client, url);
    if (err == ESP_OK) {
        if (post) {
            esp_http_client_set_method(client, HTTP_METHOD_POST);
            /* Content-Type first: set_post_field() adds a form type if none is
             * set. The client keeps the body pointer, so every request sets
             * it again. */
            err = esp_http_client_set_header(client, "Content-Type",
                                             "application/json");
            if (err == ESP_OK) {
                err = esp_http_client_set_post_field(
                    client, body, body != NULL ? (int)strlen(body) : 0);
            }
        } else {
            esp_http_client_set_method(client, HTTP_METHOD_GET);
            /* Drops the previous POST body pointer and its Content-Type.
             * Deleting the header returns ESP_ERR_NOT_FOUND when there is
             * none (fresh handle, GET after GET) after the body is already
             * cleared, so that is success here; failing on it would abort
             * every GET before it is sent. */
            err = esp_http_client_set_post_field(client, NULL, 0);
            if (err == ESP_ERR_NOT_FOUND) {
                err = ESP_OK;
            }
        }
    }
    if (err == ESP_OK) {
        err = esp_http_client_perform(client);
    }

    if (rx != NULL && rx_cap > 0) {
        rx[s_http_rx.len < rx_cap ? s_http_rx.len : rx_cap - 1] = '\0';
    }
    if (err != ESP_OK) {
        http_client_drop();
        return err;
    }
    *status = esp_http_client_get_status_code(client);
    s_http_used = true;
    return ESP_OK;
}

/* Errors esp_http_client_perform() (IDF 5.5) returns when a kept-alive
 * connection was closed by the server: the header write fails (RST), or the
 * response read sees FIN/RST (ENOTCONN -> CONNECTION_CLOSED, else
 * FETCH_HEADER). A read timeout is ESP_ERR_HTTP_EAGAIN and is not retried:
 * the request may have been executed. */
static bool rest_stale_connection_error(esp_err_t err)
{
    return err == ESP_ERR_HTTP_WRITE_DATA ||
           err == ESP_ERR_HTTP_FETCH_HEADER ||
           err == ESP_ERR_HTTP_CONNECTION_CLOSED;
}

static rest_result_t rest_request(const char *method, const char *path,
                                  const char *body, char *rx, size_t rx_cap)
{
    char url[256];
    strlcpy(url, s_rest_base, sizeof(url));
    if (strlcat(url, path, sizeof(url)) >= sizeof(url)) {
        ESP_LOGE(TAG, "REST URL too long");
        return REST_HTTP_ERROR;
    }

    const bool post = strcmp(method, "POST") == 0;
    const bool reused = s_http != NULL && s_http_used;
    int status = 0;
    esp_err_t err = rest_attempt(url, post, body, rx, rx_cap, &status);
    if (reused && rest_stale_connection_error(err)) {
        /* A kept-alive connection the server closed while idle fails on its
         * next use. Retry once on a fresh connection. */
        ESP_LOGD(TAG, "REST %s %s on reused connection failed: %s; retrying",
                 method, path, esp_err_to_name(err));
        err = rest_attempt(url, post, body, rx, rx_cap, &status);
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "REST %s %s failed: %s", method, path, esp_err_to_name(err));
        return REST_TRANSPORT;
    }

    if (status == 401 || status == 403) {
        ESP_LOGW(TAG, "REST authentication rejected (status %d)", status);
        return REST_AUTH;
    }
    auth_mark_ok(); /* the token was accepted, whatever the status */
    if (status == 404) {
        return REST_NOT_FOUND;
    }
    if (status < 200 || status >= 300) {
        ESP_LOGW(TAG, "REST %s %s status %d", method, path, status);
        return REST_HTTP_ERROR;
    }
    if (rx != NULL && s_http_rx.truncated) {
        ESP_LOGW(TAG, "REST response truncated for %s", path);
        return REST_HTTP_ERROR;
    }
    return REST_OK;
}

static rest_result_t rest_get_entity(const char *entity, cJSON **out)
{
    *out = NULL;
    if (!entity_configured(entity)) {
        return REST_HTTP_ERROR;
    }

    char path[192];
    strlcpy(path, "/api/states/", sizeof(path));
    if (strlcat(path, entity, sizeof(path)) >= sizeof(path)) {
        ESP_LOGE(TAG, "HA entity ID is too long");
        return REST_HTTP_ERROR;
    }

    const rest_result_t result =
        rest_request("GET", path, NULL, s_rest_rx, HA_REST_RX_CAP + 1);
    if (result != REST_OK) {
        return result;
    }

    cJSON *root = cJSON_Parse(s_rest_rx);
    if (root == NULL) {
        ESP_LOGW(TAG, "Invalid JSON for %s", entity);
        return REST_HTTP_ERROR;
    }
    *out = root;
    return REST_OK;
}

static void mark_script_unavailable(int index)
{
    if (index < 0 || index >= HA_LIGHT_COUNT) {
        return;
    }
    portENTER_CRITICAL(&s_lock);
    s_lights[index].script_available = false;
    s_lights[index].script_running = false;
    portEXIT_CRITICAL(&s_lock);
}

static void apply_script_json(int index, const cJSON *state_obj)
{
    if (index < 0 || index >= HA_LIGHT_COUNT) {
        return;
    }

    bool available = false;
    bool running = false;
    if (cJSON_IsObject(state_obj)) {
        const cJSON *state = cJSON_GetObjectItemCaseSensitive(state_obj, "state");
        if (cJSON_IsString(state)) {
            if (strcmp(state->valuestring, "on") == 0) {
                available = true;
                running = true;
            } else if (strcmp(state->valuestring, "off") == 0) {
                available = true;
            }
        }
    }

    portENTER_CRITICAL(&s_lock);
    ha_light_state_t *dst = &s_lights[index];
    dst->script_report_seq++;
    dst->reported.script_running = available && running;
    const bool changed =
        dst->script_available != available || dst->script_running != running;
    dst->script_available = available;
    dst->script_running = running;
    if (available && running) {
        /* The script state does not say which mode is running. A scene script
         * normally finishes and returns to off, so an on state is an animation
         * unless this firmware started a scene and has not seen it end yet. */
        if (dst->script_mode != HA_SCRIPT_SCENE) {
            dst->script_mode = HA_SCRIPT_ANIMATE;
        }
    }
    portEXIT_CRITICAL(&s_lock);

    if (changed) {
        ESP_LOGI(TAG, "light %d script: %s", index,
                 !available ? "missing" : (running ? "running" : "idle"));
    }
}

static rest_result_t sync_light(int index)
{
    cJSON *root = NULL;
    const rest_result_t result = rest_get_entity(s_light_entities[index], &root);
    if (result == REST_OK) {
        apply_light_json(index, root);
        cJSON_Delete(root);
    } else if (result == REST_NOT_FOUND) {
        mark_light_unavailable(index);
    }
    return result;
}

static rest_result_t sync_sublight(int sub_index)
{
    /* A missing member bulb only marks that bulb unavailable. */
    cJSON *root = NULL;
    const rest_result_t result =
        rest_get_entity(k_sublight_entities[sub_index], &root);
    if (result == REST_OK) {
        apply_sublight_json(sub_index, root);
        cJSON_Delete(root);
    } else if (result == REST_NOT_FOUND) {
        mark_sublight_unavailable(sub_index);
    }
    return result;
}

static rest_result_t sync_script(int index)
{
    char entity[SETTINGS_ENTITY_MAX];
    if (!ha_client_script_entity(index, entity, sizeof(entity))) {
        mark_script_unavailable(index);
        return REST_OK;
    }

    cJSON *root = NULL;
    const rest_result_t result = rest_get_entity(entity, &root);
    if (result == REST_OK) {
        apply_script_json(index, root);
        cJSON_Delete(root);
    } else if (result == REST_NOT_FOUND) {
        mark_script_unavailable(index);
    }
    return result;
}

static rest_result_t sync_weather_state(void)
{
    cJSON *root = NULL;
    const rest_result_t result = rest_get_entity(s_weather_entity, &root);
    if (result == REST_OK) {
        apply_weather_json(root);
        cJSON_Delete(root);
    } else if (result == REST_NOT_FOUND) {
        mark_weather_unavailable();
    }
    return result;
}

static rest_result_t sync_weather_forecast_type(const char *entity,
                                                const char *type, bool is_daily)
{
    static bool s_size_logged[2];

    cJSON *request = cJSON_CreateObject();
    if (request == NULL) {
        return REST_OK;
    }
    cJSON_AddStringToObject(request, "entity_id", entity);
    cJSON_AddStringToObject(request, "type", type);

    char *body = cJSON_PrintUnformatted(request);
    cJSON_Delete(request);
    if (body == NULL) {
        return REST_OK;
    }

    const rest_result_t result = rest_request(
        "POST", "/api/services/weather/get_forecasts?return_response", body,
        s_rest_rx, HA_REST_RX_CAP + 1);
    cJSON_free(body);
    if (result != REST_OK) {
        if (!rest_fatal(result)) {
            /* Integrations that only provide the other forecast type answer
             * 400 here. Keep whatever arrays are already known. */
            ESP_LOGI(TAG, "weather %s forecast unavailable", type);
        }
        return result;
    }

    if (!s_size_logged[is_daily ? 1 : 0]) {
        s_size_logged[is_daily ? 1 : 0] = true;
        ESP_LOGI(TAG, "weather %s forecast payload: %u bytes", type,
                 (unsigned)strlen(s_rest_rx));
    }

    cJSON *root = cJSON_Parse(s_rest_rx);
    if (root == NULL) {
        ESP_LOGW(TAG, "Invalid %s forecast JSON", type);
        return REST_HTTP_ERROR;
    }

    const cJSON *service_response =
        cJSON_GetObjectItemCaseSensitive(root, "service_response");
    const cJSON *container =
        cJSON_IsObject(service_response) ? service_response : root;
    const cJSON *entity_obj =
        cJSON_GetObjectItemCaseSensitive(container, entity);
    const cJSON *forecast = NULL;
    if (cJSON_IsObject(entity_obj)) {
        forecast = cJSON_GetObjectItemCaseSensitive(entity_obj, "forecast");
    } else if (cJSON_IsArray(entity_obj)) {
        forecast = entity_obj;
    }
    if (!cJSON_IsArray(forecast)) {
        cJSON_Delete(root);
        return REST_OK;
    }

    ha_forecast_item_t items[HA_FORECAST_DAILY_COUNT];
    const int max_count =
        is_daily ? HA_FORECAST_DAILY_COUNT : HA_FORECAST_HOURLY_COUNT;
    int count = parse_forecast_array(forecast, items, max_count, is_daily);
    cJSON_Delete(root);

    if (count <= 0) {
        return REST_OK;
    }

    /* met.no often returns six daily entries. Extrapolate the missing 7th day
     * from the last one (with an advanced weekday label) so the outlook never
     * shows an empty "--" slot. */
    if (is_daily && count < HA_FORECAST_DAILY_COUNT) {
        for (int k = count; k < HA_FORECAST_DAILY_COUNT; k++) {
            items[k] = items[k - 1];
            forecast_label_advance_day(items[k].label, sizeof(items[k].label));
        }
        count = HA_FORECAST_DAILY_COUNT;
    }

    portENTER_CRITICAL(&s_lock);
    if (is_daily) {
        memcpy(s_weather.daily, items, sizeof(items[0]) * (size_t)count);
        s_weather.daily_count = count;
    } else {
        memcpy(s_weather.hourly, items, sizeof(items[0]) * (size_t)count);
        s_weather.hourly_count = count;
    }
    portEXIT_CRITICAL(&s_lock);

    ESP_LOGI(TAG, "weather %s forecast: %d slot(s)", type, count);
    return REST_OK;
}

/* Run the requested parts of a REST sync. Stops at the first transport error
 * or rejected token; a 404 or other HTTP error only affects that item.
 * Returns false when the sync was cut short. */
static bool sync_run(unsigned parts)
{
    if (s_auth_failed) {
        return false;
    }

    rest_result_t result = REST_OK;
    bool requested = false; /* at least one request was made */

    if ((parts & HA_SYNC_LIGHTS) != 0) {
        for (int i = 0; i < HA_LIGHT_COUNT && !rest_fatal(result); i++) {
            if (entity_configured(s_light_entities[i])) {
                result = sync_light(i);
            }
        }
        for (int i = 0; i < HA_SUBLIGHT_COUNT && !rest_fatal(result); i++) {
            result = sync_sublight(i);
        }
        requested = true;
        for (int i = 0; i < HA_LIGHT_COUNT && !rest_fatal(result); i++) {
            if (entity_configured(s_light_entities[i])) {
                result = sync_script(i);
            }
        }
    }

    const bool weather = entity_configured(s_weather_entity);
    if ((parts & HA_SYNC_WEATHER) != 0 && weather && !rest_fatal(result)) {
        result = sync_weather_state();
        requested = true;
    }
    if ((parts & HA_SYNC_FORECAST) != 0 && weather && !rest_fatal(result)) {
        requested = true;
        result = sync_weather_forecast_type(s_weather_entity, "hourly", false);
        if (!rest_fatal(result)) {
            result = sync_weather_forecast_type(s_weather_entity, "daily", true);
        }
    }

    if (result == REST_AUTH) {
        auth_mark_failed();
    } else if (result == REST_TRANSPORT) {
        /* An authenticated WebSocket proves HA is reachable; a failed REST
         * request alone must not show the offline/connecting state. */
        if (!s_ws_authed) {
            set_state(HA_CONNECTING);
        }
    } else if (requested) {
        /* A pass with nothing to fetch (no weather entity) proves nothing. */
        set_state(HA_CONNECTED);
    }
    return !rest_fatal(result);
}

static int current_brightness(int index)
{
    portENTER_CRITICAL(&s_lock);
    int brightness = s_lights[index].brightness;
    portEXIT_CRITICAL(&s_lock);
    return brightness > 0 ? brightness : 255;
}

static int current_sublight_brightness(int sub_index)
{
    portENTER_CRITICAL(&s_lock);
    int brightness = s_sublights[sub_index].brightness;
    portEXIT_CRITICAL(&s_lock);
    return brightness > 0 ? brightness : 255;
}

static void rest_post_command(const ha_cmd_t *cmd)
{
    if (cmd == NULL) {
        return;
    }

    if (cmd->kind == HA_CMD_SCRIPT) {
        if (cmd->index < 0 || cmd->index >= HA_LIGHT_COUNT) {
            return;
        }

        char entity[SETTINGS_ENTITY_MAX];
        if (!ha_client_script_entity(cmd->index, entity, sizeof(entity))) {
            return;
        }

        cJSON *root = cJSON_CreateObject();
        if (root == NULL) {
            return;
        }
        cJSON_AddStringToObject(root, "entity_id", entity);

        const char *path;
        if (cmd->script_run) {
            cJSON *variables = cJSON_CreateObject();
            if (variables != NULL) {
                cJSON_AddStringToObject(
                    variables, "fx_mode",
                    cmd->script_mode == HA_SCRIPT_SCENE ? "scene" : "animate");
                cJSON_AddItemToObject(root, "variables", variables);
            }
            path = "/api/services/script/turn_on";
        } else {
            path = "/api/services/script/turn_off";
        }

        char *body = cJSON_PrintUnformatted(root);
        cJSON_Delete(root);
        if (body == NULL) {
            return;
        }

        const rest_result_t result = rest_request("POST", path, body, NULL, 0);
        cJSON_free(body);

        if (result == REST_OK) {
            portENTER_CRITICAL(&s_lock);
            ha_light_state_t *dst = &s_lights[cmd->index];
            dst->script_available = true;
            dst->script_running = cmd->script_run;
            if (cmd->script_run) {
                dst->script_mode = cmd->script_mode;
            }
            portEXIT_CRITICAL(&s_lock);
            set_state(HA_CONNECTED);
        } else if (result == REST_NOT_FOUND) {
            mark_script_unavailable(cmd->index);
        } else if (result == REST_AUTH) {
            auth_mark_failed();
        }
        return;
    }

    const char *entity;
    ha_light_state_t *light_state;
    if (cmd->is_sublight) {
        if (cmd->index < 0 || cmd->index >= HA_SUBLIGHT_COUNT) {
            return;
        }
        entity = k_sublight_entities[cmd->index];
        light_state = &s_sublights[cmd->index];
    } else {
        if (cmd->index < 0 || cmd->index >= HA_LIGHT_COUNT) {
            return;
        }
        entity = s_light_entities[cmd->index];
        light_state = &s_lights[cmd->index];
    }
    if (!entity_configured(entity)) {
        return;
    }

    cJSON *root = cJSON_CreateObject();
    if (root == NULL) {
        return;
    }
    cJSON_AddStringToObject(root, "entity_id", entity);

    const bool turning_off =
        cmd->light_cmd == HA_LIGHT_CMD_ONOFF && !cmd->on;
    const char *path = turning_off ? "/api/services/light/turn_off"
                                   : "/api/services/light/turn_on";
    const int brightness =
        !cmd->brightness_auto ? cmd->brightness
        : cmd->is_sublight    ? current_sublight_brightness(cmd->index)
                              : current_brightness(cmd->index);

    if (!turning_off) {
        if (brightness > 0) {
            cJSON_AddNumberToObject(root, "brightness", brightness);
        }
        if (cmd->light_cmd == HA_LIGHT_CMD_RGB) {
            cJSON *rgb = cJSON_CreateArray();
            if (rgb != NULL) {
                for (int i = 0; i < 3; i++) {
                    cJSON_AddItemToArray(rgb, cJSON_CreateNumber(cmd->rgb[i]));
                }
                cJSON_AddItemToObject(root, "rgb_color", rgb);
            }
            if (cmd->transition_sec > 0) {
                /* The bulb interpolates the fade in its own PWM stage. */
                cJSON_AddNumberToObject(root, "transition", cmd->transition_sec);
            }
        } else if (cmd->light_cmd == HA_LIGHT_CMD_TEMP) {
            cJSON_AddNumberToObject(root, "color_temp_kelvin",
                                    invert_kelvin(cmd->color_temp_k));
        } else if (cmd->light_cmd == HA_LIGHT_CMD_EFFECT && cmd->effect[0] != '\0') {
            cJSON_AddStringToObject(root, "effect", cmd->effect);
        }
    }

    char *body = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (body == NULL) {
        return;
    }

    if (turning_off) {
        stamp_off_sent(cmd->is_sublight, cmd->index);
    }
    const rest_result_t result = rest_request("POST", path, body, NULL, 0);
    cJSON_free(body);
    if (turning_off) {
        /* HA may report the off only once the (slow) POST returns. */
        stamp_off_sent(cmd->is_sublight, cmd->index);
    }

    if (result == REST_OK) {
        portENTER_CRITICAL(&s_lock);
        if (cmd->light_cmd == HA_LIGHT_CMD_ONOFF) {
            light_state->on = cmd->on;
            if (cmd->on && brightness > 0) {
                light_state->brightness = brightness;
            }
        } else {
            light_state->on = true;
            if (brightness > 0) {
                light_state->brightness = brightness;
            }
            /* A steady color or white replaces a running bulb effect. */
            if (cmd->light_cmd == HA_LIGHT_CMD_RGB) {
                memcpy(light_state->rgb, cmd->rgb, sizeof(light_state->rgb));
                light_state->effect[0] = '\0';
                light_state->color_mode = HA_COLOR_MODE_RGB;
            } else if (cmd->light_cmd == HA_LIGHT_CMD_TEMP) {
                light_state->color_temp_k = cmd->color_temp_k;
                light_state->effect[0] = '\0';
                light_state->color_mode = HA_COLOR_MODE_COLOR_TEMP;
            } else if (cmd->light_cmd == HA_LIGHT_CMD_EFFECT) {
                strlcpy(light_state->effect, cmd->effect,
                        sizeof(light_state->effect));
            }
        }
        light_state->available = true;
        portEXIT_CRITICAL(&s_lock);
        set_state(HA_CONNECTED);
    } else if (result == REST_NOT_FOUND) {
        if (cmd->is_sublight) {
            mark_sublight_unavailable(cmd->index);
        } else {
            mark_light_unavailable(cmd->index);
        }
    } else if (result == REST_AUTH) {
        auth_mark_failed();
    }
    /* Other failures are corrected by the next REST sync. */
}

/* ------------------------------------------------------------------------- */
/* Command slots                                                             */
/* ------------------------------------------------------------------------- */

static int cmd_slot_key(const ha_cmd_t *cmd)
{
    if (cmd->kind == HA_CMD_SCRIPT) {
        return HA_SLOT_SCRIPT_BASE + cmd->index;
    }
    const int base = cmd->is_sublight ? HA_SLOT_SUB_BASE : 0;
    return base + cmd->index * HA_LIGHT_CMD_KINDS + (int)cmd->light_cmd;
}

/* A panel, its fx script and its member bulbs drive the same physical lights,
 * so commands within one family must keep their relative order. */
static int slot_family(int key)
{
    if (key >= HA_SLOT_SCRIPT_BASE) {
        return key - HA_SLOT_SCRIPT_BASE;
    }
    if (key >= HA_SLOT_SUB_BASE) {
        return sublight_parent((key - HA_SLOT_SUB_BASE) / HA_LIGHT_CMD_KINDS);
    }
    return key / HA_LIGHT_CMD_KINDS;
}

/* Store cmd as the latest value for its key. A new key is appended to the
 * FIFO. A busy key is overwritten in place and keeps its FIFO position, so a
 * stream of updates (slider drag, FX) cannot starve other lights; it moves to
 * the tail only when a command for the same family is queued behind it, so
 * the newest command for those lights still lands last (off, colour, off
 * must end off). */
static void cmd_slots_put(const ha_cmd_t *cmd)
{
    const int key = cmd_slot_key(cmd);

    portENTER_CRITICAL(&s_lock);
    s_slots[key] = *cmd;
    if (!s_slot_busy[key]) {
        s_slot_busy[key] = true;
        s_slot_fifo[s_slot_fifo_len++] = (uint8_t)key;
    } else {
        int pos = 0;
        while (pos < s_slot_fifo_len && s_slot_fifo[pos] != key) {
            pos++;
        }
        const int family = slot_family(key);
        bool family_behind = false;
        for (int i = pos + 1; i < s_slot_fifo_len; i++) {
            if (slot_family(s_slot_fifo[i]) == family) {
                family_behind = true;
                break;
            }
        }
        if (family_behind) {
            memmove(&s_slot_fifo[pos], &s_slot_fifo[pos + 1],
                    (size_t)(s_slot_fifo_len - pos - 1));
            s_slot_fifo[s_slot_fifo_len - 1] = (uint8_t)key;
        }
    }
    portEXIT_CRITICAL(&s_lock);
}

static bool cmd_slots_pop(ha_cmd_t *out)
{
    bool have = false;

    portENTER_CRITICAL(&s_lock);
    if (s_slot_fifo_len > 0) {
        const int key = s_slot_fifo[0];
        memmove(&s_slot_fifo[0], &s_slot_fifo[1], (size_t)(s_slot_fifo_len - 1));
        s_slot_fifo_len--;
        s_slot_busy[key] = false;
        *out = s_slots[key];
        have = true;
    }
    portEXIT_CRITICAL(&s_lock);
    return have;
}

static void wake_worker(void)
{
    if (s_worker_task != NULL) {
        xTaskNotifyGive(s_worker_task);
    }
}

static bool take_sync_request(void)
{
    portENTER_CRITICAL(&s_lock);
    const bool requested = s_sync_requested;
    s_sync_requested = false;
    portEXIT_CRITICAL(&s_lock);
    return requested;
}

static void ws_kick(void);

static void ha_worker_task(void *arg)
{
    (void)arg;

    static const unsigned k_part_bit[HA_SYNC_PARTS] = {
        HA_SYNC_LIGHTS, HA_SYNC_WEATHER, HA_SYNC_FORECAST,
    };
    static const int64_t k_part_period_us[HA_SYNC_PARTS] = {
        HA_SYNC_LIGHTS_PERIOD_US, HA_SYNC_WEATHER_PERIOD_US,
        HA_SYNC_FORECAST_PERIOD_US,
    };
    int64_t next_due_us[HA_SYNC_PARTS];
    const int64_t start_us = esp_timer_get_time();
    for (int p = 0; p < HA_SYNC_PARTS; p++) {
        next_due_us[p] = start_us + HA_SYNC_BOOT_GRACE_US;
    }

    for (;;) {
        int64_t now = esp_timer_get_time();
        unsigned parts = take_sync_request() ? HA_SYNC_ALL : 0;

        const bool retry = take_retry_request();
        const bool auth_due = auth_retry_due(now);
        if (retry || auth_due) {
            if (auth_due) {
                ESP_LOGI(TAG, "retrying Home Assistant authentication");
            }
            if (ha_client_state() == HA_OFFLINE) {
                set_state(HA_CONNECTING);
            }
            ws_kick();
            parts = HA_SYNC_ALL;
        }
        for (int p = 0; p < HA_SYNC_PARTS; p++) {
            if (now >= next_due_us[p]) {
                parts |= k_part_bit[p];
            }
        }
        if (parts != 0) {
            const bool complete = sync_run(parts);
            now = esp_timer_get_time();
            for (int p = 0; p < HA_SYNC_PARTS; p++) {
                if ((parts & k_part_bit[p]) == 0) {
                    continue;
                }
                int64_t delay = k_part_period_us[p];
                if (!complete && delay > HA_SYNC_RETRY_US) {
                    delay = HA_SYNC_RETRY_US;
                }
                next_due_us[p] = now + delay;
            }
        }

        /* One command per pass so a long stream of FX sends never holds off
         * a due sync. */
        ha_cmd_t cmd;
        if (cmd_slots_pop(&cmd)) {
            if (!s_auth_failed) { /* the token is paused: drop, do not POST */
                rest_post_command(&cmd);
            }
            continue;
        }

        now = esp_timer_get_time();
        int64_t wait_us = next_due_us[0] - now;
        for (int p = 1; p < HA_SYNC_PARTS; p++) {
            if (next_due_us[p] - now < wait_us) {
                wait_us = next_due_us[p] - now;
            }
        }
        int64_t wait_ms = wait_us / 1000;
        if (wait_ms > 1000) {
            wait_ms = 1000;
        } else if (wait_ms < 1) {
            wait_ms = 1;
        }
        TickType_t wait_ticks = pdMS_TO_TICKS((uint32_t)wait_ms);
        if (wait_ticks == 0) {
            wait_ticks = 1; /* never spin when less than a tick remains */
        }
        (void)ulTaskNotifyTake(pdTRUE, wait_ticks);
    }
}

static void ws_send_json(cJSON *root)
{
    if (root == NULL || s_ws == NULL || !esp_websocket_client_is_connected(s_ws)) {
        cJSON_Delete(root);
        return;
    }

    char *payload = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (payload == NULL) {
        return;
    }

    int sent = esp_websocket_client_send_text(s_ws, payload, (int)strlen(payload),
                                              pdMS_TO_TICKS(1000));
    cJSON_free(payload);
    if (sent < 0) {
        ESP_LOGW(TAG, "WebSocket send failed");
    }
}

static void ws_send_auth(void)
{
    cJSON *root = cJSON_CreateObject();
    if (root == NULL) {
        return;
    }
    cJSON_AddStringToObject(root, "type", "auth");
    cJSON_AddStringToObject(root, "access_token", s_ha_token);
    ws_send_json(root);
}

static void ws_send_subscribe(void)
{
    cJSON *root = cJSON_CreateObject();
    if (root == NULL) {
        return;
    }
    cJSON_AddNumberToObject(root, "id", 1);
    cJSON_AddStringToObject(root, "type", "subscribe_events");
    cJSON_AddStringToObject(root, "event_type", "state_changed");
    ws_send_json(root);
}

static void request_rest_sync(void)
{
    portENTER_CRITICAL(&s_lock);
    s_sync_requested = true;
    portEXIT_CRITICAL(&s_lock);
    wake_worker();
}

static void ws_handle_event(const cJSON *root)
{
    const cJSON *event = cJSON_GetObjectItemCaseSensitive(root, "event");
    if (!cJSON_IsObject(event)) {
        return;
    }

    const cJSON *event_type = cJSON_GetObjectItemCaseSensitive(event, "event_type");
    if (cJSON_IsString(event_type) && strcmp(event_type->valuestring, "state_changed") != 0) {
        return;
    }

    const cJSON *data = cJSON_GetObjectItemCaseSensitive(event, "data");
    if (!cJSON_IsObject(data)) {
        return;
    }

    const cJSON *entity_id = cJSON_GetObjectItemCaseSensitive(data, "entity_id");
    if (!cJSON_IsString(entity_id)) {
        return;
    }

    const cJSON *new_state = cJSON_GetObjectItemCaseSensitive(data, "new_state");
    const int sub_index = sublight_index_for_entity(entity_id->valuestring);
    if (sub_index >= 0) {
        apply_sublight_json(sub_index, new_state);
        return;
    }
    const int light_index = light_index_for_entity(entity_id->valuestring);
    if (light_index >= 0) {
        apply_light_json(light_index, new_state);
        return;
    }
    if (entity_configured(s_weather_entity) &&
        strcmp(s_weather_entity, entity_id->valuestring) == 0) {
        apply_weather_json(new_state);
        return;
    }

    for (int i = 0; i < HA_LIGHT_COUNT; i++) {
        char script[SETTINGS_ENTITY_MAX];
        if (ha_client_script_entity(i, script, sizeof(script)) &&
            strcmp(script, entity_id->valuestring) == 0) {
            apply_script_json(i, new_state);
            return;
        }
    }
}

/* True when text contains entity as a complete JSON string ("light.a" must
 * not match inside "light.a_2"). */
static bool text_has_entity(const char *text, const char *entity)
{
    const size_t n = strlen(entity);
    if (n == 0) {
        return false;
    }
    for (const char *p = strstr(text, entity); p != NULL;
         p = strstr(p + 1, entity)) {
        if (p > text && p[-1] == '"' && p[n] == '"') {
            return true;
        }
    }
    return false;
}

static void build_ws_entity_filter(void)
{
    s_ws_entity_count = 0;
    for (int i = 0; i < HA_LIGHT_COUNT; i++) {
        if (entity_configured(s_light_entities[i])) {
            s_ws_entities[s_ws_entity_count++] = s_light_entities[i];
        }
    }
    for (int i = 0; i < HA_SUBLIGHT_COUNT; i++) {
        s_ws_entities[s_ws_entity_count++] = k_sublight_entities[i];
    }
    if (entity_configured(s_weather_entity)) {
        s_ws_entities[s_ws_entity_count++] = s_weather_entity;
    }
    for (int i = 0; i < HA_LIGHT_COUNT; i++) {
        if (ha_client_script_entity(i, s_script_entities[i],
                                    sizeof(s_script_entities[i]))) {
            s_ws_entities[s_ws_entity_count++] = s_script_entities[i];
        }
    }
}

/* The subscription delivers state_changed for every HA entity. Skip the
 * cJSON parse unless the raw text names one of ours. */
static bool ws_event_is_ours(const char *text)
{
    for (int i = 0; i < s_ws_entity_count; i++) {
        if (text_has_entity(text, s_ws_entities[i])) {
            return true;
        }
    }
    return false;
}

static void ws_handle_text(const char *text)
{
    /* Only state_changed events are filtered; auth_*, result and pong
     * messages never contain this token and are parsed as before. */
    if (strstr(text, "\"state_changed\"") != NULL && !ws_event_is_ours(text)) {
        return;
    }

    cJSON *root = cJSON_Parse(text);
    if (root == NULL) {
        ESP_LOGW(TAG, "WebSocket JSON parse failed");
        return;
    }

    const cJSON *type = cJSON_GetObjectItemCaseSensitive(root, "type");
    if (cJSON_IsString(type)) {
        const char *value = type->valuestring;
        if (strcmp(value, "auth_required") == 0) {
            bool paused;
            portENTER_CRITICAL(&s_lock);
            paused = s_auth_failed;
            s_ws_auth_pending = paused;
            portEXIT_CRITICAL(&s_lock);
            if (!paused) {
                ws_send_auth();
            }
        } else if (strcmp(value, "auth_ok") == 0) {
            /* HA just accepted the token, so end any pause (a REST 401 may
             * have raced this attempt) and always subscribe; otherwise the
             * socket would stay authenticated but deaf. */
            portENTER_CRITICAL(&s_lock);
            s_auth_failed = false;
            s_auth_backoff_us = HA_AUTH_BACKOFF_MIN_US;
            s_ws_auth_pending = false;
            portEXIT_CRITICAL(&s_lock);
            s_ws_authed = true;
            set_state(HA_CONNECTED);
            ws_send_subscribe();
            request_rest_sync();
            ESP_LOGI(TAG, "WebSocket authenticated");
        } else if (strcmp(value, "auth_invalid") == 0) {
            auth_mark_failed();
        } else if (strcmp(value, "event") == 0) {
            ws_handle_event(root);
        }
    }
    cJSON_Delete(root);
}

static void ws_handle_frame(const esp_websocket_event_data_t *data)
{
    if (data == NULL) {
        return;
    }

    const ws_reasm_result_t result =
        ws_reasm_feed(&s_ws_reasm, data->op_code, data->fin, data->payload_len,
                      data->payload_offset, data->data_ptr, data->data_len);
    if (result == WS_REASM_COMPLETE) {
        if (s_ws_reasm.len > 0) {
            ws_handle_text(s_ws_reasm.buf);
        }
    } else if (result == WS_REASM_DROPPED) {
        ESP_LOGW(TAG, "WebSocket message of %u bytes exceeds %d; dropped",
                 (unsigned)s_ws_reasm.total, HA_WS_RX_CAP);
    }
}

/* Worker only (it may block up to 1 s on a send). Reconnect now if the
 * WebSocket is down, or send the auth that was held back while paused. */
static void ws_kick(void)
{
    if (s_ws == NULL) {
        return;
    }
    if (!esp_websocket_client_is_connected(s_ws)) {
        /* Cuts the client's pending reconnect wait (the call wakes it). The
         * event handler restores the normal delay on the next connection
         * event, so a dead host is not retried every 50 ms. */
        (void)esp_websocket_client_set_reconnect_timeout(s_ws, HA_WS_KICK_MS);
        return;
    }
    portENTER_CRITICAL(&s_lock);
    const bool pending = s_ws_auth_pending;
    s_ws_auth_pending = false;
    portEXIT_CRITICAL(&s_lock);
    if (pending) {
        ws_send_auth();
    }
}

static void ws_connection_event(void)
{
    ws_reasm_reset(&s_ws_reasm);
    s_ws_authed = false;

    const int64_t now = esp_timer_get_time();
    portENTER_CRITICAL(&s_lock);
    s_ws_auth_pending = false;
    const bool paused = s_auth_failed;
    const int64_t pause_left_us = s_auth_retry_us - now;
    portEXIT_CRITICAL(&s_lock);

    /* Normally reconnect after 5 s; this also undoes a ws_kick(). While the
     * token is paused, auth is held back and HA drops the socket after 10 s,
     * so wait out the pause instead of cycling every ~15 s. ws_kick() cuts
     * the wait when the pause ends or on ha_client_retry_now(). */
    int delay_ms = HA_WS_TIMEOUT_MS;
    if (paused && pause_left_us / 1000 > HA_WS_TIMEOUT_MS) {
        delay_ms = (int)(pause_left_us / 1000);
    }
    (void)esp_websocket_client_set_reconnect_timeout(s_ws, delay_ms);
}

static void ws_event_handler(void *arg, esp_event_base_t base, int32_t event_id,
                             void *event_data)
{
    (void)arg;
    (void)base;

    switch (event_id) {
    case WEBSOCKET_EVENT_CONNECTED:
        ws_connection_event();
        if (!s_auth_failed) {
            set_state(HA_CONNECTING);
        }
        ESP_LOGI(TAG, "WebSocket connected");
        break;
    case WEBSOCKET_EVENT_DISCONNECTED:
    case WEBSOCKET_EVENT_CLOSED:
        ws_connection_event();
        if (!s_auth_failed) {
            set_state(HA_CONNECTING);
            ESP_LOGW(TAG, "WebSocket disconnected");
        }
        break;
    case WEBSOCKET_EVENT_ERROR:
        ws_connection_event();
        if (!s_auth_failed) {
            set_state(HA_CONNECTING);
            ESP_LOGW(TAG, "WebSocket error");
        }
        break;
    case WEBSOCKET_EVENT_DATA:
        ws_handle_frame((const esp_websocket_event_data_t *)event_data);
        break;
    default:
        break;
    }
}

static bool start_transport(void)
{
    /* PSRAM only, like the WebSocket buffer below. */
    s_rest_rx = heap_caps_malloc(HA_REST_RX_CAP + 1,
                                 MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (s_rest_rx == NULL) {
        ESP_LOGE(TAG, "REST buffer allocation failed; staying offline");
        return false;
    }
    s_rest_rx[0] = '\0';

    set_state(HA_CONNECTING);

    BaseType_t ok = xTaskCreatePinnedToCore(ha_worker_task, "ha_worker", 8192,
                                            NULL, 3, &s_worker_task, 0);
    if (ok != pdPASS) {
        ESP_LOGE(TAG, "HA worker task creation failed");
        s_worker_task = NULL;
        return false;
    }
    /* Commands are accepted only once the worker exists to be woken. */
    s_transport_ready = true;

    esp_websocket_client_config_t ws_config = {
        .uri = s_ws_uri,
        .buffer_size = HA_WS_BUFFER_SIZE,
        .reconnect_timeout_ms = HA_WS_TIMEOUT_MS,
        .network_timeout_ms = HA_WS_TIMEOUT_MS,
        .disable_auto_reconnect = false,
        .enable_close_reconnect = true,
        .task_core_id_set = true,
        .task_core_id = 0,
        .task_prio = 3,
        .task_stack = 6144,
        .task_name = "ha_ws",
        .ping_interval_sec = HA_WS_PING_INTERVAL_SEC,
        .pingpong_timeout_sec = HA_WS_PINGPONG_TIMEOUT_SEC,
    };

    /* PSRAM only: falling back to 16 KB of internal RAM would recreate the
     * pressure this buffer moved out of .bss to relieve. */
    s_ws_rx_buf = heap_caps_malloc(HA_WS_RX_CAP + 1,
                                   MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (s_ws_rx_buf == NULL) {
        ESP_LOGE(TAG, "WebSocket buffer allocation failed; REST polling only");
        return true;
    }
    ws_reasm_init(&s_ws_reasm, s_ws_rx_buf, HA_WS_RX_CAP);
    build_ws_entity_filter();

    s_ws = esp_websocket_client_init(&ws_config);
    if (s_ws == NULL) {
        ESP_LOGE(TAG, "WebSocket init failed; REST polling remains active");
    } else {
        esp_err_t err = esp_websocket_register_events(s_ws, WEBSOCKET_EVENT_ANY,
                                                      ws_event_handler, NULL);
        if (err == ESP_OK) {
            err = esp_websocket_client_start(s_ws);
        }
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "WebSocket start failed: %s; REST remains active",
                     esp_err_to_name(err));
            esp_websocket_client_destroy(s_ws);
            s_ws = NULL;
        }
    }

    ESP_LOGI(TAG, "Home Assistant transport started (WebSocket + REST)");
    return true;
}

static void ha_bringup_task(void *arg)
{
    (void)arg;

    /* esp_http_client/esp_websocket_client create sockets and the WS client
     * posts to lwIP. wifi_probe owns lwIP startup, so wait until it reports a
     * usable connection before starting either transport. */
    for (;;) {
        wifi_probe_snapshot_t snapshot;
        wifi_probe_get(&snapshot);

        if (snapshot.state == WIFI_PROBE_CONNECTED) {
            break;
        }
        if (snapshot.state == WIFI_PROBE_UNPROVISIONED) {
            ESP_LOGW(TAG, "Wi-Fi unprovisioned; HA stays offline");
            set_state(HA_OFFLINE);
            vTaskDelete(NULL);
            return;
        }
        vTaskDelay(pdMS_TO_TICKS(500));
    }

    if (!start_transport()) {
        set_state(HA_OFFLINE);
    }
    vTaskDelete(NULL);
}

esp_err_t ha_client_start(void)
{
    if (s_started) {
        return ESP_OK;
    }
    s_started = true;
    load_settings();

    /* The HTTP client prints the full request header buffer at DEBUG level,
     * including Authorization. Keep that tag at INFO so the token cannot leak
     * into a debug log. */
    esp_log_level_set("HTTP_CLIENT", ESP_LOG_INFO);

    if (!configured()) {
        set_state(HA_OFFLINE);
        ESP_LOGI(TAG, "Home Assistant not configured; dashboard cards run offline");
        return ESP_OK;
    }

    if (!build_config()) {
        set_state(HA_OFFLINE);
        return ESP_OK;
    }

    if (!any_entity_configured()) {
        set_state(HA_OFFLINE);
        ESP_LOGW(TAG, "No HA light or weather entities configured; staying offline");
        return ESP_OK;
    }

    set_state(HA_CONNECTING);
    BaseType_t ok = xTaskCreatePinnedToCore(ha_bringup_task, "ha_bringup", 6144,
                                            NULL, 3, NULL, 0);
    if (ok != pdPASS) {
        set_state(HA_OFFLINE);
        ESP_LOGE(TAG, "HA bring-up task creation failed");
        return ESP_ERR_NO_MEM;
    }

    ESP_LOGI(TAG, "Home Assistant configured; waiting for Wi-Fi");
    return ESP_OK;
}

ha_state_t ha_client_state(void)
{
    portENTER_CRITICAL(&s_lock);
    const ha_state_t state = s_state;
    portEXIT_CRITICAL(&s_lock);
    return state;
}

bool ha_client_configured(void)
{
    return configured();
}

bool ha_client_get_light(int index, ha_light_state_t *out)
{
    if (out == NULL || index < 0 || index >= HA_LIGHT_COUNT) {
        return false;
    }

    portENTER_CRITICAL(&s_lock);
    *out = s_lights[index];
    const bool available = out->available;
    portEXIT_CRITICAL(&s_lock);
    return available;
}

bool ha_client_get_weather(ha_weather_t *out)
{
    if (out == NULL) {
        return false;
    }

    portENTER_CRITICAL(&s_lock);
    *out = s_weather;
    const bool available = out->available;
    portEXIT_CRITICAL(&s_lock);
    return available;
}

static esp_err_t queue_light_cmd(const ha_cmd_t *cmd)
{
    if (cmd == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (cmd->is_sublight) {
        if (cmd->index < 0 || cmd->index >= HA_SUBLIGHT_COUNT) {
            return ESP_ERR_INVALID_ARG;
        }
    } else if (cmd->index < 0 || cmd->index >= HA_LIGHT_COUNT) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!configured() || !s_transport_ready || s_auth_failed ||
        s_worker_task == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    if (cmd->kind == HA_CMD_LIGHT && !cmd->is_sublight &&
        !entity_configured(s_light_entities[cmd->index])) {
        return ESP_ERR_INVALID_STATE;
    }
    if (cmd->kind == HA_CMD_SCRIPT) {
        char entity[SETTINGS_ENTITY_MAX];
        if (!ha_client_script_entity(cmd->index, entity, sizeof(entity))) {
            return ESP_ERR_INVALID_STATE;
        }
    }
    if (cmd->kind == HA_CMD_LIGHT && cmd->light_cmd == HA_LIGHT_CMD_ONOFF &&
        !cmd->on) {
        stamp_off_sent(cmd->is_sublight, cmd->index);
    }
    cmd_slots_put(cmd);
    wake_worker();
    return ESP_OK;
}

esp_err_t ha_client_set_light(int index, bool on, int brightness)
{
    if (brightness < 0 || brightness > 255) {
        return ESP_ERR_INVALID_ARG;
    }
    ha_cmd_t cmd = {
        .kind = HA_CMD_LIGHT,
        .light_cmd = HA_LIGHT_CMD_ONOFF,
        .index = index,
        .on = on,
        .brightness = brightness,
    };
    return queue_light_cmd(&cmd);
}

esp_err_t ha_client_set_light_rgb(int index, uint8_t red, uint8_t green,
                                  uint8_t blue)
{
    ha_cmd_t cmd = {
        .kind = HA_CMD_LIGHT,
        .light_cmd = HA_LIGHT_CMD_RGB,
        .index = index,
        .on = true,
        .brightness_auto = true,
    };
    cmd.rgb[0] = red;
    cmd.rgb[1] = green;
    cmd.rgb[2] = blue;
    return queue_light_cmd(&cmd);
}

esp_err_t ha_client_set_light_rgb_brightness(int index, uint8_t red,
                                             uint8_t green, uint8_t blue,
                                             int brightness)
{
    if (brightness < 0 || brightness > 255) {
        return ESP_ERR_INVALID_ARG;
    }
    ha_cmd_t cmd = {
        .kind = HA_CMD_LIGHT,
        .light_cmd = HA_LIGHT_CMD_RGB,
        .index = index,
        .on = true,
        .brightness = brightness,
    };
    cmd.rgb[0] = red;
    cmd.rgb[1] = green;
    cmd.rgb[2] = blue;
    return queue_light_cmd(&cmd);
}

esp_err_t ha_client_set_light_temp(int index, int kelvin)
{
    if (kelvin < 1000 || kelvin > 10000) {
        return ESP_ERR_INVALID_ARG;
    }
    ha_cmd_t cmd = {
        .kind = HA_CMD_LIGHT,
        .light_cmd = HA_LIGHT_CMD_TEMP,
        .index = index,
        .on = true,
        .brightness_auto = true,
        .color_temp_k = kelvin,
    };
    return queue_light_cmd(&cmd);
}

esp_err_t ha_client_set_light_temp_brightness(int index, int kelvin,
                                              int brightness)
{
    if (kelvin < 1000 || kelvin > 10000 || brightness < 0 || brightness > 255) {
        return ESP_ERR_INVALID_ARG;
    }
    ha_cmd_t cmd = {
        .kind = HA_CMD_LIGHT,
        .light_cmd = HA_LIGHT_CMD_TEMP,
        .index = index,
        .on = true,
        .brightness = brightness,
        .color_temp_k = kelvin,
    };
    return queue_light_cmd(&cmd);
}

esp_err_t ha_client_set_light_effect(int index, const char *effect)
{
    if (effect == NULL || effect[0] == '\0' ||
        strlen(effect) >= HA_EFFECT_NAME_MAX) {
        return ESP_ERR_INVALID_ARG;
    }
    ha_cmd_t cmd = {
        .kind = HA_CMD_LIGHT,
        .light_cmd = HA_LIGHT_CMD_EFFECT,
        .index = index,
        .on = true,
        .brightness_auto = true,
    };
    strlcpy(cmd.effect, effect, sizeof(cmd.effect));
    return queue_light_cmd(&cmd);
}

esp_err_t ha_client_set_light_rgb_transition(int index, uint8_t red,
                                             uint8_t green, uint8_t blue,
                                             int brightness,
                                             int transition_sec)
{
    if (brightness < 0 || brightness > 255 || transition_sec < 0 ||
        transition_sec > 10) {
        return ESP_ERR_INVALID_ARG;
    }
    ha_cmd_t cmd = {
        .kind = HA_CMD_LIGHT,
        .light_cmd = HA_LIGHT_CMD_RGB,
        .index = index,
        .is_sublight = false,
        .on = true,
        .brightness = brightness,
        .transition_sec = transition_sec,
    };
    cmd.rgb[0] = red;
    cmd.rgb[1] = green;
    cmd.rgb[2] = blue;
    return queue_light_cmd(&cmd);
}

bool ha_client_get_sublight(int sub_index, ha_light_state_t *out)
{
    if (out == NULL || sub_index < 0 || sub_index >= HA_SUBLIGHT_COUNT) {
        return false;
    }

    portENTER_CRITICAL(&s_lock);
    *out = s_sublights[sub_index];
    const bool available = out->available;
    portEXIT_CRITICAL(&s_lock);
    return available;
}

const char *ha_client_sublight_entity(int sub_index)
{
    if (sub_index < 0 || sub_index >= HA_SUBLIGHT_COUNT) {
        return "";
    }
    return k_sublight_entities[sub_index];
}

const char *ha_client_sublight_default_name(int sub_index)
{
    if (sub_index < 0 || sub_index >= HA_SUBLIGHT_COUNT) {
        return "";
    }
    return k_sublight_names[sub_index];
}

esp_err_t ha_client_set_sublight(int sub_index, bool on, int brightness)
{
    if (brightness < 0 || brightness > 255) {
        return ESP_ERR_INVALID_ARG;
    }
    ha_cmd_t cmd = {
        .kind = HA_CMD_LIGHT,
        .light_cmd = HA_LIGHT_CMD_ONOFF,
        .index = sub_index,
        .is_sublight = true,
        .on = on,
        .brightness = brightness,
    };
    return queue_light_cmd(&cmd);
}

esp_err_t ha_client_set_sublight_rgb(int sub_index, uint8_t red, uint8_t green,
                                     uint8_t blue)
{
    ha_cmd_t cmd = {
        .kind = HA_CMD_LIGHT,
        .light_cmd = HA_LIGHT_CMD_RGB,
        .index = sub_index,
        .is_sublight = true,
        .on = true,
        .brightness_auto = true,
    };
    cmd.rgb[0] = red;
    cmd.rgb[1] = green;
    cmd.rgb[2] = blue;
    return queue_light_cmd(&cmd);
}

esp_err_t ha_client_set_sublight_temp(int sub_index, int kelvin)
{
    if (kelvin < 1000 || kelvin > 10000) {
        return ESP_ERR_INVALID_ARG;
    }
    ha_cmd_t cmd = {
        .kind = HA_CMD_LIGHT,
        .light_cmd = HA_LIGHT_CMD_TEMP,
        .index = sub_index,
        .is_sublight = true,
        .on = true,
        .brightness_auto = true,
        .color_temp_k = kelvin,
    };
    return queue_light_cmd(&cmd);
}

esp_err_t ha_client_run_script(int index, ha_script_mode_t mode)
{
    if (mode != HA_SCRIPT_SCENE && mode != HA_SCRIPT_ANIMATE) {
        return ESP_ERR_INVALID_ARG;
    }
    ha_cmd_t cmd = {
        .kind = HA_CMD_SCRIPT,
        .index = index,
        .script_mode = mode,
        .script_run = true,
    };
    return queue_light_cmd(&cmd);
}

esp_err_t ha_client_stop_script(int index)
{
    ha_cmd_t cmd = {
        .kind = HA_CMD_SCRIPT,
        .index = index,
        .script_run = false,
    };
    return queue_light_cmd(&cmd);
}

const char *ha_client_light_entity(int index)
{
    if (index < 0 || index >= HA_LIGHT_COUNT) {
        return "";
    }
    return s_light_entities[index];
}

const char *ha_client_weather_entity(void)
{
    return s_weather_entity;
}

void ha_client_retry_now(void)
{
    /* Runs on the LVGL task: only set a flag and wake the worker, which does
     * the network work. */
    portENTER_CRITICAL(&s_lock);
    s_retry_requested = true;
    portEXIT_CRITICAL(&s_lock);
    wake_worker();
}
