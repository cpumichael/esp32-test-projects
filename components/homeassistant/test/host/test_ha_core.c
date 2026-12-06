// Host unit tests for ha_core.c (entity list, state parsing, request building).
// Built and run by tools/test_ha.sh; `--live` hands over to ha_live.c.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ha_core.h"

int ha_live_main(int argc, char **argv);   // ha_live.c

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
    char path[96], body[160];
    CHECK(ha_core_toggle_request(&e, true, path, sizeof(path), body, sizeof(body)));
    CHECK_STR(path, "/api/services/light/turn_on");
    CHECK_STR(body, "{\"entity_id\":\"light.bedside\"}");
    CHECK(ha_core_toggle_request(&e, false, path, sizeof(path), body, sizeof(body)));
    CHECK_STR(path, "/api/services/light/turn_off");
    CHECK(!ha_core_value_request(&e, 50, path, sizeof(path), body, sizeof(body)));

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
    char path[96], body[160];
    CHECK(ha_core_value_request(&e, 40, path, sizeof(path), body, sizeof(body)));
    CHECK_STR(path, "/api/services/light/turn_on");
    CHECK_STR(body, "{\"entity_id\":\"light.kitchen\",\"brightness_pct\":40}");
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
    char path[96], body[160];
    CHECK(!ha_core_toggle_request(&d, true, path, sizeof(path), body, sizeof(body)));   // read-only
}

static void test_cover_climate_number(void)
{
    s_case = "cover, climate, number";
    char path[96], body[160];
    ha_reading_t r;
    ha_entity_t c = one("{\"entities\":[{\"id\":\"cover.garage\",\"type\":\"cover\",\"unit\":\"%\"}]}");
    CHECK(ha_core_parse_state(&c, "{\"state\":\"open\",\"attributes\":{\"current_position\":70}}", &r));
    CHECK(r.on);
    CHECK_STR(r.text, "70 %");
    CHECK(ha_core_toggle_request(&c, true, path, sizeof(path), body, sizeof(body)));
    CHECK_STR(path, "/api/services/cover/open_cover");
    CHECK(ha_core_toggle_request(&c, false, path, sizeof(path), body, sizeof(body)));
    CHECK_STR(path, "/api/services/cover/close_cover");

    ha_entity_t h = one("{\"entities\":[{\"id\":\"climate.hall\",\"type\":\"climate\",\"unit\":\"C\"}]}");
    CHECK(ha_core_parse_state(&h, "{\"state\":\"heat\",\"attributes\":{\"current_temperature\":19.5,\"temperature\":21}}", &r));
    CHECK(r.on);
    CHECK_STR(r.text, "19.5 C");
    CHECK(ha_core_value_request(&h, 21.5f, path, sizeof(path), body, sizeof(body)));
    CHECK_STR(path, "/api/services/climate/set_temperature");
    CHECK_STR(body, "{\"entity_id\":\"climate.hall\",\"temperature\":21.5}");

    ha_entity_t n = one("{\"entities\":[{\"id\":\"input_number.target\",\"type\":\"number\","
                        "\"set\":{\"service\":\"input_number.set_value\",\"field\":\"value\"}}]}");
    CHECK(ha_core_value_request(&n, 21.5f, path, sizeof(path), body, sizeof(body)));
    CHECK_STR(path, "/api/services/input_number/set_value");
    CHECK_STR(body, "{\"entity_id\":\"input_number.target\",\"value\":21.5}");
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
    printf("%d checks passed, %d failed\n", s_passed, s_failed);
    return s_failed ? 1 : 0;
}
