#include "settings_codec.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "test_support.h"

static uint32_t test_crc32(const uint8_t *data, size_t length)
{
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < length; i++) {
        crc ^= data[i];
        for (int bit = 0; bit < 8; bit++) {
            crc = (crc >> 1u) ^ (0xEDB88320u & (uint32_t)(-(int32_t)(crc & 1u)));
        }
    }
    return ~crc;
}

static void test_defaults(void)
{
    app_settings_t s;
    settings_codec_defaults(&s);

    CHECK(s.brightness == 60);
    CHECK(s.mic_gain_db == 24);
    CHECK(s.output_volume == 60);
    CHECK_NEAR(s.a4_hz, 440.0, 0.001);
    CHECK(strcmp(s.timezone, "<-03>3") == 0);
    CHECK(s.wifi_ssid[0] == '\0');
    CHECK(s.ha_url[0] == '\0');
    CHECK(s.weather_entity[0] == '\0');
    CHECK(s.organism_visual == 0);
    CHECK(s.organism_gain == 100);
    CHECK(s.organism_speed == 100);
    CHECK(s.organism_trail == 60);
    CHECK(s.screen_saver_minutes == 10);
    CHECK(s.screen_off_minutes == 20);
}

static void test_validation(void)
{
    app_settings_t s;
    settings_codec_defaults(&s);

    s.brightness = -100;
    s.mic_gain_db = -5;
    s.output_volume = 500;
    s.a4_hz = NAN;
    s.organism_visual = -1;
    s.organism_gain = 24;
    s.organism_speed = 9;
    s.organism_trail = -1;
    s.screen_saver_minutes = -1;
    s.screen_off_minutes = -2;
    settings_codec_validate(&s);
    CHECK(s.brightness == 10);
    CHECK(s.mic_gain_db == 0);
    CHECK(s.output_volume == 100);
    CHECK_NEAR(s.a4_hz, 440.0, 0.001);
    CHECK(s.organism_visual == 0);
    CHECK(s.organism_gain == 25);
    CHECK(s.organism_speed == 10);
    CHECK(s.organism_trail == 0);
    CHECK(s.screen_saver_minutes == 0);
    CHECK(s.screen_off_minutes == 0);

    s.brightness = 500;
    s.mic_gain_db = 100;
    s.output_volume = -1;
    s.a4_hz = 500.0f;
    s.organism_visual = 11;
    s.organism_gain = 401;
    s.organism_speed = 201;
    s.organism_trail = 96;
    s.screen_saver_minutes = 121;
    s.screen_off_minutes = 200;
    settings_codec_validate(&s);
    CHECK(s.brightness == 100);
    CHECK(s.mic_gain_db == 37);
    CHECK(s.output_volume == 0);
    CHECK_NEAR(s.a4_hz, 450.0, 0.001);
    CHECK(s.organism_visual == 10);
    CHECK(s.organism_gain == 400);
    CHECK(s.organism_speed == 200);
    CHECK(s.organism_trail == 95);
    CHECK(s.screen_saver_minutes == 120);
    CHECK(s.screen_off_minutes == 120);

    s.a4_hz = 400.0f;
    settings_codec_validate(&s);
    CHECK_NEAR(s.a4_hz, 430.0, 0.001);

    memset(s.wifi_ssid, 'A', sizeof(s.wifi_ssid));
    memset(s.timezone, 'B', sizeof(s.timezone));
    s.timezone[0] = '\0';
    settings_codec_validate(&s);
    CHECK(s.wifi_ssid[sizeof(s.wifi_ssid) - 1] == '\0');
    CHECK(strcmp(s.timezone, "<-03>3") == 0);

    memset(s.ha_url, 'C', sizeof(s.ha_url));
    settings_codec_validate(&s);
    CHECK(s.ha_url[sizeof(s.ha_url) - 1] == '\0');
}

static void test_roundtrip(void)
{
    app_settings_t in;
    app_settings_t out;
    uint8_t blob[sizeof(settings_codec_header_t) + sizeof(app_settings_t) + 4u];

    settings_codec_defaults(&in);
    in.brightness = 73;
    in.mic_gain_db = 12;
    in.output_volume = 41;
    in.a4_hz = 442.5f;
    in.organism_visual = 7;
    in.organism_gain = 175;
    in.organism_speed = 125;
    in.organism_trail = 42;
    in.screen_saver_minutes = 7;
    in.screen_off_minutes = 33;
    strcpy(in.wifi_ssid, "Battlestation");
    strcpy(in.wifi_password, "secret");
    strcpy(in.ha_url, "http://192.168.1.10:8123");
    strcpy(in.ha_token, "token-not-logged");
    strcpy(in.timezone, "<-03>3");
    strcpy(in.light_entity[0], "light.one");
    strcpy(in.light_entity[3], "light.four");
    strcpy(in.weather_entity, "weather.home");

    size_t length = settings_codec_serialize(&in, blob, sizeof(blob));
    CHECK(length > 0);
    CHECK(length <= sizeof(blob));

    memset(&out, 0, sizeof(out));
    CHECK(settings_codec_deserialize(&out, blob, length));
    CHECK(out.brightness == 73);
    CHECK(out.mic_gain_db == 12);
    CHECK(out.output_volume == 41);
    CHECK_NEAR(out.a4_hz, 442.5, 0.001);
    CHECK(out.organism_visual == 7);
    CHECK(out.organism_gain == 175);
    CHECK(out.organism_speed == 125);
    CHECK(out.organism_trail == 42);
    CHECK(out.screen_saver_minutes == 7);
    CHECK(out.screen_off_minutes == 33);
    CHECK(strcmp(out.wifi_ssid, "Battlestation") == 0);
    CHECK(strcmp(out.wifi_password, "secret") == 0);
    CHECK(strcmp(out.ha_url, "http://192.168.1.10:8123") == 0);
    CHECK(strcmp(out.light_entity[0], "light.one") == 0);
    CHECK(strcmp(out.light_entity[3], "light.four") == 0);
    CHECK(strcmp(out.weather_entity, "weather.home") == 0);

    CHECK(settings_codec_serialize(&in, blob, length - 1) == 0);
}

static void test_v1_migration(void)
{
    const size_t legacy_size = offsetof(app_settings_t, organism_visual);
    uint8_t blob[sizeof(settings_codec_header_t) + sizeof(app_settings_t) + 4u];
    app_settings_t legacy;
    app_settings_t out;

    settings_codec_defaults(&legacy);
    legacy.brightness = 81;
    legacy.mic_gain_db = 17;
    legacy.output_volume = 33;
    legacy.a4_hz = 444.0f;
    strcpy(legacy.wifi_ssid, "LegacyWifi");
    strcpy(legacy.wifi_password, "LegacyPass");
    strcpy(legacy.ha_url, "http://legacy.local:8123");
    strcpy(legacy.ha_token, "legacy-token");
    strcpy(legacy.timezone, "<-03>3");
    strcpy(legacy.light_entity[0], "light.legacy_one");
    strcpy(legacy.light_entity[3], "light.legacy_four");
    strcpy(legacy.weather_entity, "weather.legacy");

    settings_codec_header_t header = {
        .magic = SETTINGS_MAGIC,
        .version = 1u,
        .size = (uint16_t)legacy_size,
    };
    memset(blob, 0, sizeof(blob));
    size_t offset = 0;
    memcpy(blob + offset, &header, sizeof(header));
    offset += sizeof(header);
    memcpy(blob + offset, &legacy, legacy_size);
    offset += legacy_size;
    uint32_t crc = test_crc32(blob, offset);
    memcpy(blob + offset, &crc, sizeof(crc));
    offset += sizeof(crc);

    memset(&out, 0xA5, sizeof(out));
    CHECK(settings_codec_deserialize(&out, blob, offset));
    CHECK(memcmp(&out, &legacy, legacy_size) == 0);
    CHECK(out.organism_visual == 0);
    CHECK(out.organism_gain == 100);
    CHECK(out.organism_speed == 100);
    CHECK(out.organism_trail == 60);
    CHECK(out.screen_saver_minutes == 10);
    CHECK(out.screen_off_minutes == 20);
}

static void test_v2_migration(void)
{
    const size_t v2_size = offsetof(app_settings_t, screen_saver_minutes);
    uint8_t blob[sizeof(settings_codec_header_t) + sizeof(app_settings_t) + 4u];
    app_settings_t legacy;
    app_settings_t out;

    settings_codec_defaults(&legacy);
    legacy.brightness = 77;
    legacy.organism_visual = 6;
    legacy.organism_gain = 190;
    legacy.organism_speed = 140;
    legacy.organism_trail = 35;
    strcpy(legacy.wifi_ssid, "V2Wifi");
    strcpy(legacy.ha_url, "http://v2.local:8123");

    settings_codec_header_t header = {
        .magic = SETTINGS_MAGIC,
        .version = 2u,
        .size = (uint16_t)v2_size,
    };
    memset(blob, 0, sizeof(blob));
    size_t offset = 0;
    memcpy(blob + offset, &header, sizeof(header));
    offset += sizeof(header);
    memcpy(blob + offset, &legacy, v2_size);
    offset += v2_size;
    uint32_t crc = test_crc32(blob, offset);
    memcpy(blob + offset, &crc, sizeof(crc));
    offset += sizeof(crc);

    memset(&out, 0xA5, sizeof(out));
    CHECK(settings_codec_deserialize(&out, blob, offset));
    CHECK(memcmp(&out, &legacy, v2_size) == 0);
    CHECK(out.organism_visual == 6);
    CHECK(out.screen_saver_minutes == 10);
    CHECK(out.screen_off_minutes == 20);
}

/* A blob from a build with a newer codec (here: a v4 that appends one int)
 * must be rejected without touching the output, so the NVS service keeps
 * the stored blob and runs on defaults in RAM. */
static void test_newer_version_rejected(void)
{
    const size_t newer_size = sizeof(app_settings_t) + sizeof(int32_t);
    uint8_t blob[sizeof(settings_codec_header_t) + sizeof(app_settings_t) +
                 sizeof(int32_t) + 4u];
    app_settings_t newer;
    app_settings_t out;
    app_settings_t before;

    settings_codec_defaults(&newer);
    strcpy(newer.wifi_ssid, "NewerWifi");
    strcpy(newer.ha_token, "newer-token");

    settings_codec_header_t header = {
        .magic = SETTINGS_MAGIC,
        .version = (uint16_t)(SETTINGS_VERSION + 1u),
        .size = (uint16_t)newer_size,
    };
    const int32_t extra = 1;
    memset(blob, 0, sizeof(blob));
    size_t offset = 0;
    memcpy(blob + offset, &header, sizeof(header));
    offset += sizeof(header);
    memcpy(blob + offset, &newer, sizeof(newer));
    offset += sizeof(newer);
    memcpy(blob + offset, &extra, sizeof(extra));
    offset += sizeof(extra);
    uint32_t crc = test_crc32(blob, offset);
    memcpy(blob + offset, &crc, sizeof(crc));
    offset += sizeof(crc);

    memset(&out, 0x5A, sizeof(out));
    memcpy(&before, &out, sizeof(out));
    CHECK(!settings_codec_deserialize(&out, blob, offset));
    CHECK(memcmp(&out, &before, sizeof(out)) == 0);

    /* The current version with the newer payload size is rejected too. */
    header.version = SETTINGS_VERSION;
    memcpy(blob, &header, sizeof(header));
    crc = test_crc32(blob, offset - sizeof(crc));
    memcpy(blob + offset - sizeof(crc), &crc, sizeof(crc));
    CHECK(!settings_codec_deserialize(&out, blob, offset));
    CHECK(memcmp(&out, &before, sizeof(out)) == 0);
}

static void test_corruption(void)
{
    app_settings_t in;
    app_settings_t out;
    uint8_t blob[sizeof(settings_codec_header_t) + sizeof(app_settings_t) + 4u];

    settings_codec_defaults(&in);
    size_t length = settings_codec_serialize(&in, blob, sizeof(blob));
    CHECK(length > 0);

    uint8_t copy[sizeof(blob)];
    memcpy(copy, blob, length);
    CHECK(settings_codec_deserialize(&out, copy, length));

    memcpy(copy, blob, length);
    copy[length - 1] ^= 0x5Au;
    CHECK(!settings_codec_deserialize(&out, copy, length));

    memcpy(copy, blob, length);
    copy[0] ^= 0xFFu;
    CHECK(!settings_codec_deserialize(&out, copy, length));

    memcpy(copy, blob, length);
    copy[4] ^= 0xFFu;
    CHECK(!settings_codec_deserialize(&out, copy, length));

    memcpy(copy, blob, length);
    copy[6] ^= 0xFFu;
    CHECK(!settings_codec_deserialize(&out, copy, length));

    CHECK(!settings_codec_deserialize(&out, blob, length - 1));
    CHECK(!settings_codec_deserialize(&out, blob, length + 1));
    CHECK(!settings_codec_deserialize(&out, NULL, length));
    CHECK(!settings_codec_deserialize(NULL, blob, length));
}

int main(void)
{
    test_defaults();
    test_validation();
    test_roundtrip();
    test_v1_migration();
    test_v2_migration();
    test_newer_version_rejected();
    test_corruption();
    return test_report("test_settings");
}
