// Host unit tests for ha_core.c (entity list, state parsing, WebSocket messages).
// Built and run by tools/test_ha.sh; `--live` hands over to ha_live.c.
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ha_core.h"

#ifdef HA_LIVE
int ha_live_main(int argc, char **argv);   // ha_live.c, built only for --live (needs libcurl with ws)
#else
static int ha_live_main(int argc, char **argv)
{
    fprintf(stderr, "built without the live test: run tools/test_ha.sh --live\n");
    return 2;
}
#endif

static int s_failed, s_passed;
static const char *s_case;

#define CHECK(cond) do { \
        if (cond) { s_passed++; } \
        else { s_failed++; printf("FAIL %s: %s (line %d)\n", s_case, #cond, __LINE__); } \
    } while (0)
#define CHECK_STR(a, b) do { \
        const char *_a = (a), *_b = (b); \
        if (strcmp(_a, _b) == 0) { s_passed++; } \
        else { s_failed++; printf("FAIL %s: %s == \"%s\", expected \"%s\" (line %d)\n", s_case, #a, _a, _b, __LINE__); } \
    } while (0)

// Compare a malloc'd message with the expected JSON text, then free it.
#define CHECK_MSG(m, expected) do { \
        char *_m = (m); \
        CHECK_STR(_m ? _m : "(null)", expected); \
        free(_m); \
    } while (0)

// Whether a malloc'd message contains part (and free it).
static bool msg_has(char *m, const char *part)
{
    bool ok = m && strstr(m, part);
    if (!ok) printf("  message %s lacks %s\n", m ? m : "(null)", part);
    free(m);
    return ok;
}

static char s_last_warning[200];
static int s_warnings;
static void capture_log(const char *msg)
{
    s_warnings++;
    snprintf(s_last_warning, sizeof(s_last_warning), "%s", msg);
}

static char *read_file(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *buf = malloc(n + 1);
    fread(buf, 1, n, f);
    buf[n] = '\0';
    fclose(f);
    return buf;
}

static ha_entity_t one(const char *json)
{
    ha_entity_t e[2];
    memset(e, 0, sizeof(e));
    int n = ha_core_parse_entities(json, e, 2);
    CHECK(n == 1);
    return e[0];
}

static void test_example_list(const char *path)
{
    s_case = "example list";
    char *json = read_file(path);
    CHECK(json != NULL);
    if (!json) return;
    ha_entity_t e[HA_MAX_ENTITIES];
    int n = ha_core_parse_entities(json, e, HA_MAX_ENTITIES);
    free(json);
    CHECK(n == 7);
    if (n != 7) return;
    CHECK(e[0].type == HA_SENSOR);
    CHECK_STR(e[0].get, "state");
    CHECK(!ha_entity_settable(&e[0]));
    CHECK(e[2].type == HA_LIGHT);
    CHECK_STR(e[2].get, "attributes.brightness");
    CHECK_STR(e[2].set_field, "brightness_pct");
    CHECK(e[5].type == HA_COVER);
    CHECK_STR(e[5].get, "attributes.current_position");   // default for covers
    CHECK_STR(e[5].set_service, "cover.set_cover_position");
    CHECK(e[6].type == HA_CLIMATE);
    CHECK_STR(e[6].set_field, "temperature");
}

static void test_onoff_light(void)
{
    s_case = "on/off light, set false";
    ha_entity_t e = one("{\"entities\":[{\"id\":\"light.bedside\",\"type\":\"light\",\"name\":\"Bedside\",\"set\":false}]}");
    CHECK_STR(e.name, "Bedside");
    CHECK_STR(e.get, "state");
    CHECK(ha_type_switchable(e.type));
    CHECK(!ha_entity_settable(&e));
    CHECK_MSG(ha_core_toggle_msg(5, &e, true),
              "{\"id\":5,\"type\":\"call_service\",\"domain\":\"light\",\"service\":\"turn_on\","
              "\"service_data\":{},\"target\":{\"entity_id\":\"light.bedside\"}}");
    CHECK_MSG(ha_core_toggle_msg(6, &e, false),
              "{\"id\":6,\"type\":\"call_service\",\"domain\":\"light\",\"service\":\"turn_off\","
              "\"service_data\":{},\"target\":{\"entity_id\":\"light.bedside\"}}");
    CHECK(ha_core_value_msg(7, &e, 50) == NULL);
    CHECK_MSG(ha_core_flip_msg(8, &e),
              "{\"id\":8,\"type\":\"call_service\",\"domain\":\"light\",\"service\":\"toggle\","
              "\"service_data\":{},\"target\":{\"entity_id\":\"light.bedside\"}}");

    // A state body shaped like a real on/off light (supported_color_modes: onoff).
    ha_reading_t r;
    CHECK(ha_core_parse_state(&e,
        "{\"entity_id\":\"light.bedside\",\"state\":\"off\",\"attributes\":{\"supported_color_modes\":[\"onoff\"],"
        "\"color_mode\":null,\"friendly_name\":\"Bedside\",\"supported_features\":0},"
        "\"last_changed\":\"2026-12-05T19:13:10.755771+00:00\"}", &r));
    CHECK(!r.on);
    CHECK(!r.has_value);
    CHECK_STR(r.text, "off");
    CHECK(ha_core_parse_state(&e, "{\"state\":\"on\",\"attributes\":{\"color_mode\":\"onoff\"}}", &r));
    CHECK(r.on);
    CHECK_STR(r.text, "on");
}

static void test_name_defaults(void)
{
    s_case = "name defaults to id";
    ha_entity_t e = one("{\"entities\":[{\"id\":\"switch.fan\",\"type\":\"switch\"}]}");
    CHECK_STR(e.name, "switch.fan");
    CHECK_STR(e.text, "--");
    CHECK(!e.valid);
}

static void test_dimmable_light(void)
{
    s_case = "dimmable light";
    ha_entity_t e = one("{\"entities\":[{\"id\":\"light.kitchen\",\"type\":\"light\",\"get\":\"attributes.brightness\",\"unit\":\"%\"}]}");
    ha_reading_t r;
    CHECK(ha_core_parse_state(&e, "{\"state\":\"on\",\"attributes\":{\"brightness\":255}}", &r));
    CHECK(r.on && r.has_value);
    CHECK_STR(r.text, "100 %");
    CHECK(ha_core_parse_state(&e, "{\"state\":\"on\",\"attributes\":{\"brightness\":128}}", &r));
    CHECK(r.value > 50.1f && r.value < 50.3f);
    CHECK_STR(r.text, "50.2 %");
    CHECK(ha_core_parse_state(&e, "{\"state\":\"off\",\"attributes\":{\"brightness\":null}}", &r));
    CHECK(!r.on && !r.has_value);
    CHECK_STR(r.text, "off");
    CHECK_MSG(ha_core_value_msg(9, &e, 40),
              "{\"id\":9,\"type\":\"call_service\",\"domain\":\"light\",\"service\":\"turn_on\","
              "\"service_data\":{\"brightness_pct\":40},\"target\":{\"entity_id\":\"light.kitchen\"}}");
}

static void test_sensors(void)
{
    s_case = "sensors";
    ha_entity_t t = one("{\"entities\":[{\"id\":\"sensor.temp\",\"type\":\"sensor\",\"unit\":\"C\"}]}");
    ha_reading_t r;
    CHECK(ha_core_parse_state(&t, "{\"state\":\"21.5\",\"attributes\":{}}", &r));
    CHECK(r.has_value && r.value == 21.5f);
    CHECK_STR(r.text, "21.5 C");
    CHECK(ha_core_parse_state(&t, "{\"state\":\"unavailable\",\"attributes\":{}}", &r));
    CHECK(!r.has_value && !r.on);
    CHECK_STR(r.text, "unavailable");
    CHECK(ha_core_parse_state(&t, "{\"state\":\"\",\"attributes\":{}}", &r));
    CHECK(!r.has_value);
    CHECK(!ha_core_parse_state(&t, "<html>502 Bad Gateway</html>", &r));

    ha_entity_t d = one("{\"entities\":[{\"id\":\"binary_sensor.door\",\"type\":\"binary_sensor\"}]}");
    CHECK(ha_core_parse_state(&d, "{\"state\":\"on\"}", &r));
    CHECK(r.on);
    CHECK(ha_core_toggle_msg(2, &d, true) == NULL);   // read-only
    CHECK(ha_core_flip_msg(2, &d) == NULL);
}

static void test_cover_climate_number(void)
{
    s_case = "cover, climate, number";
    ha_reading_t r;
    ha_entity_t c = one("{\"entities\":[{\"id\":\"cover.garage\",\"type\":\"cover\",\"unit\":\"%\"}]}");
    CHECK(ha_core_parse_state(&c, "{\"state\":\"open\",\"attributes\":{\"current_position\":70}}", &r));
    CHECK(r.on);
    CHECK_STR(r.text, "70 %");
    CHECK(msg_has(ha_core_toggle_msg(3, &c, true), "\"domain\":\"cover\",\"service\":\"open_cover\""));
    CHECK(msg_has(ha_core_toggle_msg(4, &c, false), "\"service\":\"close_cover\""));
    CHECK(msg_has(ha_core_flip_msg(5, &c), "\"domain\":\"cover\",\"service\":\"toggle\""));

    ha_entity_t h = one("{\"entities\":[{\"id\":\"climate.hall\",\"type\":\"climate\",\"unit\":\"C\"}]}");
    CHECK(ha_core_parse_state(&h, "{\"state\":\"heat\",\"attributes\":{\"current_temperature\":19.5,\"temperature\":21}}", &r));
    CHECK(r.on);
    CHECK_STR(r.text, "19.5 C");
    CHECK(msg_has(ha_core_value_msg(5, &h, 21.5f),
                  "\"domain\":\"climate\",\"service\":\"set_temperature\",\"service_data\":{\"temperature\":21.5}"));

    ha_entity_t n = one("{\"entities\":[{\"id\":\"input_number.target\",\"type\":\"number\","
                        "\"set\":{\"service\":\"input_number.set_value\",\"field\":\"value\"}}]}");
    CHECK(msg_has(ha_core_value_msg(6, &n, 0.1f),
                  "\"domain\":\"input_number\",\"service\":\"set_value\",\"service_data\":{\"value\":0.1}"));
}

static void test_bad_input(void)
{
    s_case = "bad input";
    ha_entity_t e[HA_MAX_ENTITIES];
    s_warnings = 0;
    CHECK(ha_core_parse_entities("{\"entities\":[{\"id\":\"light.a\",\"type\":\"light\",}]}", e, 4) == -1);
    CHECK(s_warnings == 1);
    CHECK(ha_core_parse_entities("{\"entities\":[{\"type\":\"light\"},{\"id\":\"light.b\"}]}", e, 4) == 0);
    CHECK(strstr(s_last_warning, "needs \"id\" and \"type\"") != NULL);
    CHECK(ha_core_parse_entities("{\"entities\":[{\"id\":\"fan.x\",\"type\":\"fan\"}]}", e, 4) == 0);
    CHECK(strstr(s_last_warning, "unknown type") != NULL);
    CHECK(ha_core_parse_entities("{\"entities\":[{\"id\":\"nodot\",\"type\":\"switch\"}]}", e, 4) == 0);
    CHECK(strstr(s_last_warning, "not <domain>.<name>") != NULL);
    char long_id[200] = "{\"entities\":[{\"type\":\"switch\",\"id\":\"switch.";
    for (int i = 0; i < 80; i++) strcat(long_id, "x");
    strcat(long_id, "\"}]}");
    CHECK(ha_core_parse_entities(long_id, e, 4) == 0);
    CHECK(strstr(s_last_warning, "too long") != NULL);

    char many[4096] = "{\"entities\":[";
    for (int i = 0; i < HA_MAX_ENTITIES + 2; i++) {
        char item[64];
        snprintf(item, sizeof(item), "%s{\"id\":\"switch.s%d\",\"type\":\"switch\"}", i ? "," : "", i);
        strcat(many, item);
    }
    strcat(many, "]}");
    CHECK(ha_core_parse_entities(many, e, HA_MAX_ENTITIES) == HA_MAX_ENTITIES);
    CHECK(strstr(s_last_warning, "More than") != NULL);
    CHECK(ha_core_parse_entities("{\"nothing\":1}", e, 4) == 0);
}

static void test_ws_url(void)
{
    s_case = "ws url";
    char u[96];
    CHECK(ha_core_ws_url("http://homeassistant.local:8123", u, sizeof(u)));
    CHECK_STR(u, "ws://homeassistant.local:8123/api/websocket");
    CHECK(ha_core_ws_url("https://ha.example.com/", u, sizeof(u)));
    CHECK_STR(u, "wss://ha.example.com/api/websocket");
    CHECK(!ha_core_ws_url("ftp://x", u, sizeof(u)));
    CHECK(!ha_core_ws_url("http://", u, sizeof(u)));
    CHECK(!ha_core_ws_url("http://a-very-long-host-name.example.com:8123", u, 20));
}

static void test_ws_out(void)
{
    s_case = "ws outgoing";
    CHECK_MSG(ha_core_auth_msg("t\"ok"), "{\"type\":\"auth\",\"access_token\":\"t\\\"ok\"}");   // escaped
    ha_entity_t e[2];
    CHECK(ha_core_parse_entities("{\"entities\":[{\"id\":\"light.a\",\"type\":\"light\"},"
                                 "{\"id\":\"sensor.b\",\"type\":\"sensor\"}]}", e, 2) == 2);
    CHECK_MSG(ha_core_subscribe_msg(1, e, 2),
              "{\"id\":1,\"type\":\"subscribe_entities\",\"entity_ids\":[\"light.a\",\"sensor.b\"]}");
    CHECK_MSG(ha_core_subscribe_msg(2, &e[1], 1),
              "{\"id\":2,\"type\":\"subscribe_entities\",\"entity_ids\":[\"sensor.b\"]}");
    CHECK(ha_core_subscribe_msg(1, e, 0) == NULL);
}

static void test_ws_classify(void)
{
    s_case = "ws classify";
    ha_ws_msg_t m;
    ha_core_ws_message("{\"type\":\"auth_required\",\"ha_version\":\"2026.12.0\"}", NULL, 0, NULL, &m);
    CHECK(m.kind == HA_WS_AUTH_REQUIRED);
    ha_core_ws_message("{\"type\":\"auth_ok\",\"ha_version\":\"2026.12.0\"}", NULL, 0, NULL, &m);
    CHECK(m.kind == HA_WS_AUTH_OK);
    ha_core_ws_message("{\"type\":\"auth_invalid\",\"message\":\"Invalid access token or password\"}", NULL, 0, NULL, &m);
    CHECK(m.kind == HA_WS_AUTH_INVALID);
    CHECK_STR(m.error, "Invalid access token or password");
    ha_core_ws_message("{\"id\":7,\"type\":\"result\",\"success\":true,\"result\":null}", NULL, 0, NULL, &m);
    CHECK(m.kind == HA_WS_RESULT && m.id == 7 && m.success);
    ha_core_ws_message("{\"id\":8,\"type\":\"result\",\"success\":false,"
                       "\"error\":{\"code\":\"not_found\",\"message\":\"Service light.nope not found.\"}}", NULL, 0, NULL, &m);
    CHECK(m.kind == HA_WS_RESULT && m.id == 8 && !m.success);
    CHECK_STR(m.error, "not_found: Service light.nope not found.");
    ha_core_ws_message("{\"id\":9,\"type\":\"pong\"}", NULL, 0, NULL, &m);
    CHECK(m.kind == HA_WS_OTHER && m.id == 9);
    ha_core_ws_message("not json", NULL, 0, NULL, &m);
    CHECK(m.kind == HA_WS_INVALID);
    ha_core_ws_message("{\"id\":1}", NULL, 0, NULL, &m);
    CHECK(m.kind == HA_WS_INVALID);
}

static void test_ws_events(void)
{
    s_case = "ws subscribe_entities events";
    ha_entity_t e[3];
    CHECK(ha_core_parse_entities(
        "{\"entities\":[{\"id\":\"light.kitchen\",\"type\":\"light\",\"get\":\"attributes.brightness\",\"unit\":\"%\"},"
        "{\"id\":\"sensor.temp\",\"type\":\"sensor\",\"unit\":\"C\"},"
        "{\"id\":\"climate.hall\",\"type\":\"climate\",\"unit\":\"C\"}]}", e, 3) == 3);
    ha_raw_t raw[3] = { 0 };
    ha_reading_t r;
    ha_ws_msg_t m;

    ha_core_reading(&e[0], &raw[0], &r);
    CHECK_STR(r.text, "--");

    // Initial full states (only two of three; plus one entity we don't know).
    ha_core_ws_message("{\"id\":1,\"type\":\"event\",\"event\":{\"a\":{"
        "\"light.kitchen\":{\"s\":\"on\",\"a\":{\"brightness\":255,\"color_mode\":\"brightness\",\"friendly_name\":\"Kitchen\"},"
        "\"c\":\"01JX\",\"lc\":1765050000.1},"
        "\"sensor.temp\":{\"s\":\"21.5\",\"a\":{\"unit_of_measurement\":\"C\"},\"c\":\"01JY\",\"lc\":1765050000.2},"
        "\"light.other\":{\"s\":\"on\",\"a\":{}}}}}", e, 3, raw, &m);
    CHECK(m.kind == HA_WS_EVENT && m.id == 1);
    CHECK(m.changed == 0x3);
    ha_core_reading(&e[0], &raw[0], &r);
    CHECK(r.on && r.has_value);
    CHECK_STR(r.text, "100 %");
    ha_core_reading(&e[1], &raw[1], &r);
    CHECK_STR(r.text, "21.5 C");

    // Diff: brightness only.
    ha_core_ws_message("{\"id\":1,\"type\":\"event\",\"event\":{\"c\":{\"light.kitchen\":"
        "{\"+\":{\"a\":{\"brightness\":128},\"c\":\"01JZ\",\"lu\":1765050100.0}}}}}", e, 3, raw, &m);
    CHECK(m.changed == 0x1);
    ha_core_reading(&e[0], &raw[0], &r);
    CHECK(r.on);
    CHECK_STR(r.text, "50.2 %");

    // Diff: light turns off, brightness removed.
    ha_core_ws_message("{\"id\":1,\"type\":\"event\",\"event\":{\"c\":{\"light.kitchen\":"
        "{\"+\":{\"s\":\"off\",\"lc\":1765050200.0},\"-\":{\"a\":[\"brightness\",\"color_mode\"]}}}}}", e, 3, raw, &m);
    ha_core_reading(&e[0], &raw[0], &r);
    CHECK(!r.on && !r.has_value);
    CHECK_STR(r.text, "off");

    // Diff: back on with brightness, set to null in "+".
    ha_core_ws_message("{\"type\":\"event\",\"id\":1,\"event\":{\"c\":{\"light.kitchen\":"
        "{\"+\":{\"s\":\"on\",\"a\":{\"brightness\":null}}}}}}", e, 3, raw, &m);
    ha_core_reading(&e[0], &raw[0], &r);
    CHECK(r.on && !r.has_value);
    CHECK_STR(r.text, "on");

    // A diff that only touches other attributes keeps the field.
    ha_core_ws_message("{\"type\":\"event\",\"id\":3,\"event\":{\"a\":{\"climate.hall\":"
        "{\"s\":\"heat\",\"a\":{\"current_temperature\":19.5,\"temperature\":21}}}}}", e, 3, raw, &m);
    CHECK(m.changed == 0x4);
    ha_core_ws_message("{\"type\":\"event\",\"id\":3,\"event\":{\"c\":{\"climate.hall\":"
        "{\"+\":{\"s\":\"off\",\"a\":{\"temperature\":18}}}}}}", e, 3, raw, &m);
    ha_core_reading(&e[2], &raw[2], &r);
    CHECK(!r.on);
    CHECK_STR(r.text, "19.5 C");

    // Sensor state diff, then removal.
    ha_core_ws_message("{\"type\":\"event\",\"id\":2,\"event\":{\"c\":{\"sensor.temp\":{\"+\":{\"s\":\"unavailable\"}}}}}",
                       e, 3, raw, &m);
    ha_core_reading(&e[1], &raw[1], &r);
    CHECK(!r.has_value);
    CHECK_STR(r.text, "unavailable");
    ha_core_ws_message("{\"type\":\"event\",\"id\":2,\"event\":{\"r\":[\"sensor.temp\",\"sensor.unknown\"]}}", e, 3, raw, &m);
    CHECK(m.changed == 0x2);
    CHECK(!raw[1].has_state);
    ha_core_reading(&e[1], &raw[1], &r);
    CHECK_STR(r.text, "--");

    // Events for unknown entities change nothing.
    ha_core_ws_message("{\"type\":\"event\",\"id\":1,\"event\":{\"c\":{\"switch.x\":{\"+\":{\"s\":\"on\"}}}}}", e, 3, raw, &m);
    CHECK(m.kind == HA_WS_EVENT && m.changed == 0);
}

static void test_light_controls(void)
{
    s_case = "light controls";
    ha_entity_t e[3];
    s_warnings = 0;
    CHECK(ha_core_parse_entities(
        "{\"entities\":[{\"id\":\"light.bed\",\"type\":\"light\",\"controls\":[\"brightness\",\"color_temp\",\"color\"]},"
        "{\"id\":\"light.dim\",\"type\":\"light\",\"controls\":[\"brightness\",\"sparkle\"]},"
        "{\"id\":\"switch.fan\",\"type\":\"switch\",\"controls\":[\"brightness\"]}]}", e, 3) == 3);
    CHECK(e[0].controls == (HA_CTL_BRIGHTNESS | HA_CTL_COLOR_TEMP | HA_CTL_COLOR));
    CHECK(e[0].light.min_kelvin == 2000 && e[0].light.max_kelvin == 6500);
    CHECK(e[1].controls == HA_CTL_BRIGHTNESS);
    CHECK(e[2].controls == 0);
    CHECK(s_warnings == 2);
    CHECK(strstr(s_last_warning, "only applies to lights") != NULL);

    // The bed light's real attributes, in color (xy) mode.
    ha_raw_t raw[3] = { 0 };
    ha_ws_msg_t m;
    ha_light_t l;
    ha_core_ws_message("{\"id\":1,\"type\":\"event\",\"event\":{\"a\":{\"light.bed\":{\"s\":\"on\",\"a\":{"
        "\"min_color_temp_kelvin\":2202,\"max_color_temp_kelvin\":7042,\"supported_color_modes\":[\"color_temp\",\"xy\"],"
        "\"color_mode\":\"xy\",\"brightness\":130,\"color_temp_kelvin\":null,\"hs_color\":[308.125,37.647],"
        "\"rgb_color\":[255,159,242],\"xy_color\":[0.371,0.239],\"friendly_name\":\"Bed\",\"supported_features\":40}}}}}",
        e, 3, raw, &m);
    CHECK(m.changed == 0x1);
    ha_core_light(&e[0], &raw[0], &l);
    CHECK(l.mode == HA_LIGHT_MODE_COLOR);
    CHECK(l.has_brightness && l.brightness_pct == 51);
    // No color_temp_kelvin in color mode: the nearest white comes from xy (pink -> warm end).
    CHECK(l.has_kelvin && l.kelvin_estimated);
    CHECK(l.kelvin >= 2202 && l.kelvin < 2400);
    CHECK(l.min_kelvin == 2202 && l.max_kelvin == 7042);
    CHECK(l.has_hs && l.hue > 308.1f && l.hue < 308.2f && l.sat > 37.6f && l.sat < 37.7f);

    // Switch to white: kelvin appears, hs changes, mode follows.
    ha_core_ws_message("{\"id\":1,\"type\":\"event\",\"event\":{\"c\":{\"light.bed\":{\"+\":{\"a\":{"
        "\"color_mode\":\"color_temp\",\"color_temp_kelvin\":2700,\"hs_color\":[28.0,65.0],\"brightness\":255}}}}}}",
        e, 3, raw, &m);
    ha_core_light(&e[0], &raw[0], &l);
    CHECK(l.mode == HA_LIGHT_MODE_TEMP && l.has_kelvin && l.kelvin == 2700 && l.brightness_pct == 100);
    CHECK(!l.kelvin_estimated);   // reported Kelvin wins over the xy estimate

    // Off: brightness, kelvin, hs and color_mode go away; the range stays.
    ha_core_ws_message("{\"id\":1,\"type\":\"event\",\"event\":{\"c\":{\"light.bed\":{\"+\":{\"s\":\"off\"},"
        "\"-\":{\"a\":[\"brightness\",\"color_temp_kelvin\",\"hs_color\",\"xy_color\",\"color_mode\"]}}}}}", e, 3, raw, &m);
    ha_core_light(&e[0], &raw[0], &l);
    CHECK(l.mode == HA_LIGHT_MODE_NONE && !l.has_brightness && !l.has_kelvin && !l.has_hs);
    CHECK(l.min_kelvin == 2202 && l.max_kelvin == 7042);

    // xy of a 2700 K white estimates ~2700 K; a value past the range clamps.
    ha_raw_t w = { 0 };
    w.has_xy = true;
    w.x = 0.4599f;
    w.y = 0.4106f;
    ha_core_light(&e[0], &w, &l);
    CHECK(l.kelvin_estimated && l.kelvin > 2620 && l.kelvin < 2780);
    w.x = 0.25f;   // bluer than any white the bulb makes
    w.y = 0.25f;
    w.has_max_k = true;
    w.max_k = 7042;
    ha_core_light(&e[0], &w, &l);
    CHECK(l.kelvin == 7042);

    // Without a reported range: fallback; brightness 1/255 still shows 1 %.
    ha_raw_t r2 = { 0 };
    r2.has_brightness = true;
    r2.brightness = 1;
    ha_core_light(&e[1], &r2, &l);
    CHECK(l.min_kelvin == 2000 && l.max_kelvin == 6500 && l.brightness_pct == 1);
    r2.has_min_k = r2.has_max_k = true;
    r2.min_k = r2.max_k = 2700;
    ha_core_light(&e[0], &r2, &l);
    CHECK(l.min_kelvin == 2000 && l.max_kelvin == 6500);

    // Full state object (REST shape) also fills the light attributes.
    ha_reading_t rd;
    CHECK(ha_core_parse_state(&e[0], "{\"state\":\"on\",\"attributes\":{\"brightness\":64}}", &rd));
    CHECK(rd.on);

    // Messages.
    ha_light_cmd_t c = { .set = HA_LIGHT_SET_BRIGHTNESS, .brightness_pct = 40 };
    CHECK_MSG(ha_core_light_msg(4, &e[0], &c),
              "{\"id\":4,\"type\":\"call_service\",\"domain\":\"light\",\"service\":\"turn_on\","
              "\"service_data\":{\"brightness_pct\":40},\"target\":{\"entity_id\":\"light.bed\"}}");
    c = (ha_light_cmd_t){ .set = HA_LIGHT_SET_KELVIN, .kelvin = 4000 };
    CHECK(msg_has(ha_core_light_msg(5, &e[0], &c), "\"service_data\":{\"color_temp_kelvin\":4000}"));
    c = (ha_light_cmd_t){ .set = HA_LIGHT_SET_HS | HA_LIGHT_SET_BRIGHTNESS, .hue = 308.125f, .sat = 37.6f,
                          .brightness_pct = 0 };
    CHECK(msg_has(ha_core_light_msg(6, &e[0], &c), "\"service_data\":{\"brightness_pct\":1,\"hs_color\":[308.1,37.6]}"));
    c = (ha_light_cmd_t){ 0 };
    CHECK(ha_core_light_msg(7, &e[0], &c) == NULL);
    c.set = HA_LIGHT_SET_BRIGHTNESS;
    CHECK(ha_core_light_msg(7, &e[2], &c) == NULL);   // not a light
}

int main(int argc, char **argv)
{
    if (argc > 1 && strcmp(argv[1], "--live") == 0) return ha_live_main(argc - 1, argv + 1);
    if (argc < 2) {
        fprintf(stderr, "usage: %s <ha_entities.example.json> | --live ...\n", argv[0]);
        return 2;
    }
    ha_core_set_log(capture_log);
    test_example_list(argv[1]);
    test_onoff_light();
    test_name_defaults();
    test_dimmable_light();
    test_sensors();
    test_cover_climate_number();
    test_bad_input();
    test_ws_url();
    test_ws_out();
    test_ws_classify();
    test_ws_events();
    test_light_controls();
    printf("%d checks passed, %d failed\n", s_passed, s_failed);
    return s_failed ? 1 : 0;
}
