#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#define HA_LIGHT_COUNT 4
/* Individual member bulbs behind the grouped panels: 4 Quincho bondis and the
 * 2 Living veladores. Panel 2 (Cuarto) and panel 3 (DJ) are single bulbs. */
#define HA_SUBLIGHT_COUNT 6
#define HA_SUBLIGHT_QUINCHO_COUNT 4
#define HA_SUBLIGHT_LIVING_FIRST 4
#define HA_SUBLIGHT_LIVING_COUNT 2
#define HA_EFFECT_COUNT 4
#define HA_EFFECT_NAME_MAX 24
#define HA_LIGHT_NAME_MAX 32
#define HA_FORECAST_HOURLY_COUNT 6
#define HA_FORECAST_DAILY_COUNT 7

/* Color-temperature bounds for the Tuya bulbs (Kelvin). */
#define HA_TEMP_MIN_K 2700
#define HA_TEMP_MAX_K 6500

/* Bitmask built from the light's supported_color_modes attribute. */
#define HA_COLOR_MODE_BRIGHTNESS (1u << 0)
#define HA_COLOR_MODE_COLOR_TEMP (1u << 1)
#define HA_COLOR_MODE_HS (1u << 2)
#define HA_COLOR_MODE_RGB (1u << 3)
#define HA_COLOR_MODE_XY (1u << 4)
#define HA_COLOR_MODE_WHITE (1u << 5)
#define HA_COLOR_MODE_RGBW (1u << 6)
#define HA_COLOR_MODE_RGBWW (1u << 7)

typedef enum {
    HA_OFFLINE,
    HA_CONNECTING,
    HA_CONNECTED,
} ha_state_t;

typedef enum {
    HA_SCRIPT_SCENE = 0,
    HA_SCRIPT_ANIMATE = 1,
} ha_script_mode_t;

/* The values of HA's last state report for a light, untouched by the
 * optimistic update ha_client makes after a successful POST. A pending UI
 * change is confirmed only against these. */
typedef struct {
    bool on;
    int brightness;   /* 0..255, or -1 when HA did not report one (off) */
    int color_temp_k; /* 0 when not reported (e.g. in an RGB mode) */
    uint8_t rgb[3];   /* all 0 when not reported */
    char effect[HA_EFFECT_NAME_MAX]; /* "" for none or null */
    bool script_running; /* the panel's fx script, from its own entity */
} ha_light_report_t;

typedef struct {
    bool on;
    int brightness;   /* 0..255, matching HA's brightness attribute */
    bool available;

    char name[HA_LIGHT_NAME_MAX];
    uint32_t color_modes;
    /* The mode the light is in now: one HA_COLOR_MODE_* bit from HA's
     * color_mode attribute, or 0 while unknown. HA reports null while the
     * light is off; the last known mode is kept then. */
    uint32_t color_mode;
    uint16_t min_color_temp_k;
    uint16_t max_color_temp_k;
    int color_temp_k;
    uint8_t rgb[3];
    char effects[HA_EFFECT_COUNT][HA_EFFECT_NAME_MAX];
    int effect_count;
    char effect[HA_EFFECT_NAME_MAX];

    bool script_available;
    bool script_running;
    ha_script_mode_t script_mode;

    /* Incremented each time HA reports this light going from on to off when
     * the panel has not sent it an off in the last 5 s, i.e. it was turned
     * off elsewhere (wall switch, HA, another app). The UI stops local FX
     * when it changes. */
    uint16_t external_off_seq;

    /* Incremented by every state report from HA for the light (REST sync or
     * WebSocket) and, separately, for its fx script; never by the optimistic
     * update after a POST. `reported` holds the values of those reports. */
    uint32_t report_seq;
    uint32_t script_report_seq;
    ha_light_report_t reported;
} ha_light_state_t;

/* One forecast slot: an hour ("15:00") for hourly data or a weekday
 * ("TODAY"/"SAT") for daily data. */
typedef struct {
    bool valid;
    char label[12];
    char condition[24];
    float temp_high_c;
    float temp_low_c;
    bool has_low;
    int precip_pct; /* 0..100, or -1 if absent */
} ha_forecast_item_t;

typedef struct {
    bool available;
    float temperature_c;
    int humidity_pct;   /* -1 if absent */
    float wind_speed;   /* -1.0f if absent */
    float pressure_hpa; /* -1.0f if absent */
    char condition[32];
    ha_forecast_item_t hourly[HA_FORECAST_HOURLY_COUNT];
    int hourly_count;
    ha_forecast_item_t daily[HA_FORECAST_DAILY_COUNT];
    int daily_count;
} ha_weather_t;

/* M7b: WebSocket state push plus REST polling/commands over plain LAN HTTP.
 * TLS is intentionally not enabled; https:// URLs stay offline. */
esp_err_t ha_client_start(void);
ha_state_t ha_client_state(void);
/* Ask for a reconnect now (offline card): ends a rejected-token pause and
 * resets its backoff, makes the WebSocket reconnect if it is down, and
 * requests a full REST sync. Never blocks; safe from the LVGL task. */
void ha_client_retry_now(void);
bool ha_client_configured(void);
bool ha_client_get_light(int index, ha_light_state_t *out);
bool ha_client_get_weather(ha_weather_t *out);

/* Queue a light command. Never blocks the caller; the worker task performs the
 * HTTP POST. brightness is 0..255. Returns ESP_ERR_INVALID_STATE when HA/entity
 * is not configured (or the token was rejected). The queue keeps one slot per
 * light and command kind: a newer command replaces an unsent older one of the
 * same kind, so it never overflows (ESP_ERR_TIMEOUT is no longer returned).
 * The variants without an explicit brightness use the light's brightness at
 * the time the command is sent. */
esp_err_t ha_client_set_light(int index, bool on, int brightness);
esp_err_t ha_client_set_light_rgb(int index, uint8_t red, uint8_t green,
                                  uint8_t blue);
/* Same command as ha_client_set_light_rgb(), but with an explicit brightness so
 * firmware-driven animations can move color and level in one POST. */
esp_err_t ha_client_set_light_rgb_brightness(int index, uint8_t red,
                                             uint8_t green, uint8_t blue,
                                             int brightness);
esp_err_t ha_client_set_light_temp(int index, int kelvin);
/* Colour temperature and brightness in one light.turn_on (same queue slot as
 * ha_client_set_light_temp()), so a light that is off does not come on at its
 * old brightness first. brightness is 1..255; 0 leaves brightness out. */
esp_err_t ha_client_set_light_temp_brightness(int index, int kelvin,
                                              int brightness);
esp_err_t ha_client_set_light_effect(int index, const char *effect);
/* Same as ha_client_set_light_rgb_brightness(), but asks the bulb to fade to
 * the new color over transition_sec seconds (0 = instant, 1..10 = smooth
 * hardware-side crossfade). Used by COLOR CYCLE. */
esp_err_t ha_client_set_light_rgb_transition(int index, uint8_t red,
                                             uint8_t green, uint8_t blue,
                                             int brightness,
                                             int transition_sec);

/* Individual bulbs inside the grouped panels (indices 0..3 = Quincho Bondi
 * 1..4, indices 4..5 = Living Velador 1..2). */
bool ha_client_get_sublight(int sub_index, ha_light_state_t *out);
const char *ha_client_sublight_entity(int sub_index);
const char *ha_client_sublight_default_name(int sub_index);
esp_err_t ha_client_set_sublight(int sub_index, bool on, int brightness);
esp_err_t ha_client_set_sublight_rgb(int sub_index, uint8_t red, uint8_t green,
                                     uint8_t blue);
esp_err_t ha_client_set_sublight_temp(int sub_index, int kelvin);

/* Each panel owns one HA script, named script.<light-base>_fx. It accepts the
 * fx_mode variable ("scene" or "animate"). Stopping uses script.turn_off. */
esp_err_t ha_client_run_script(int index, ha_script_mode_t mode);
esp_err_t ha_client_stop_script(int index);
bool ha_client_script_entity(int index, char *out, size_t out_size);

const char *ha_client_light_entity(int index);
const char *ha_client_weather_entity(void);
