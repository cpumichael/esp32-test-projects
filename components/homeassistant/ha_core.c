#include "ha_core.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cJSON.h"

static ha_core_log_fn s_log;

void ha_core_set_log(ha_core_log_fn fn) { s_log = fn; }

static void warn(const char *fmt, ...)
{
    if (!s_log) return;
    char msg[160];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    s_log(msg);
}

static const struct {
    const char *name;
    ha_type_t type;
    const char *get;          // default `get`
    const char *service;      // default set service ("" = none)
    const char *field;        // default set field
} TYPES[] = {
    { "sensor",        HA_SENSOR,        "state",                          "",                         "" },
    { "binary_sensor", HA_BINARY_SENSOR, "state",                          "",                         "" },
    { "switch",        HA_SWITCH,        "state",                          "",                         "" },
    { "light",         HA_LIGHT,         "state",                          "light.turn_on",            "brightness_pct" },
    { "number",        HA_NUMBER,        "state",                          "number.set_value",         "value" },
    { "cover",         HA_COVER,         "attributes.current_position",    "cover.set_cover_position", "position" },
    { "climate",       HA_CLIMATE,       "attributes.current_temperature", "climate.set_temperature",  "temperature" },
};
#define TYPE_COUNT (sizeof(TYPES) / sizeof(TYPES[0]))

const char *ha_type_name(ha_type_t type)
{
    for (size_t i = 0; i < TYPE_COUNT; i++) {
        if (TYPES[i].type == type) return TYPES[i].name;
    }
    return "?";
}

bool ha_type_switchable(ha_type_t type)
{
    return type == HA_SWITCH || type == HA_LIGHT || type == HA_COVER || type == HA_CLIMATE;
}

bool ha_entity_settable(const ha_entity_t *e)
{
    return e->set_service[0] != '\0' && e->set_field[0] != '\0';
}

// Copy a JSON string (or the fallback) into dst. Returns false if it had to be truncated.
static bool copy_str(char *dst, size_t size, const cJSON *item, const char *fallback)
{
    const char *s = cJSON_IsString(item) ? item->valuestring : fallback;
    if (!s) s = "";
    return snprintf(dst, size, "%s", s) < (int)size;
}

// The domain is the prefix before the dot: "light.kitchen" -> "light".
static bool split_dot(const char *s, char *domain, size_t size, const char **rest)
{
    const char *dot = strchr(s, '.');
    if (!dot || dot == s || dot[1] == '\0' || (size_t)(dot - s) >= size) return false;
    memcpy(domain, s, dot - s);
    domain[dot - s] = '\0';
    if (rest) *rest = dot + 1;
    return true;
}

int ha_core_parse_entities(const char *json, ha_entity_t *out, int max)
{
    cJSON *root = cJSON_Parse(json);
    if (!root) {
        const char *at = cJSON_GetErrorPtr();
        warn("Entity list is not valid JSON (near: %.20s)", at ? at : "?");
        return -1;
    }
    const cJSON *list = cJSON_GetObjectItem(root, "entities");
    if (!cJSON_IsArray(list)) warn("Entity list has no \"entities\" array");
    int count = 0, index = -1;
    const cJSON *item;
    cJSON_ArrayForEach(item, list) {
        index++;
        if (count == max) {
            warn("More than %d entities; ignoring the rest", max);
            break;
        }
        const cJSON *id = cJSON_GetObjectItem(item, "id");
        const cJSON *type = cJSON_GetObjectItem(item, "type");
        if (!cJSON_IsString(id) || !cJSON_IsString(type)) {
            warn("Entity %d needs \"id\" and \"type\"; skipped", index);
            continue;
        }
        size_t t = 0;
        while (t < TYPE_COUNT && strcmp(TYPES[t].name, type->valuestring) != 0) t++;
        if (t == TYPE_COUNT) {
            warn("%s: unknown type \"%s\"; skipped", id->valuestring, type->valuestring);
            continue;
        }
        ha_entity_t *e = &out[count];
        memset(e, 0, sizeof(*e));
        e->type = TYPES[t].type;
        char domain[24];
        if (!copy_str(e->id, sizeof(e->id), id, "") || !split_dot(e->id, domain, sizeof(domain), NULL)) {
            warn("%.40s: entity_id too long or not <domain>.<name>; skipped", id->valuestring);
            continue;
        }
        if (!copy_str(e->name, sizeof(e->name), cJSON_GetObjectItem(item, "name"), e->id)) {
            warn("%s: name truncated to %d characters", e->id, (int)sizeof(e->name) - 1);
        }
        copy_str(e->get, sizeof(e->get), cJSON_GetObjectItem(item, "get"), TYPES[t].get);
        copy_str(e->unit, sizeof(e->unit), cJSON_GetObjectItem(item, "unit"), "");
        const cJSON *set = cJSON_GetObjectItem(item, "set");
        if (cJSON_IsFalse(set)) {
            // "set": false: read-only value (on/off still works for switchable types).
        } else {
            copy_str(e->set_service, sizeof(e->set_service), cJSON_GetObjectItem(set, "service"), TYPES[t].service);
            copy_str(e->set_field, sizeof(e->set_field), cJSON_GetObjectItem(set, "field"), TYPES[t].field);
        }
        snprintf(e->text, sizeof(e->text), "--");
        count++;
    }
    cJSON_Delete(root);
    return count;
}

static bool state_is_on(const char *s)
{
    static const char *const ON[] = { "on", "open", "opening", "heat", "cool", "heat_cool", "auto",
                                      "dry", "fan_only", "home" };
    for (size_t i = 0; i < sizeof(ON) / sizeof(ON[0]); i++) {
        if (strcmp(s, ON[i]) == 0) return true;
    }
    return false;
}

// The `get` field of a state object: "state" or "attributes.<name>".
static const cJSON *get_field(const cJSON *state, const char *get)
{
    if (strncmp(get, "attributes.", 11) == 0) {
        return cJSON_GetObjectItem(cJSON_GetObjectItem(state, "attributes"), get + 11);
    }
    return cJSON_GetObjectItem(state, get);
}

bool ha_core_parse_state(const ha_entity_t *cfg, const char *body, ha_reading_t *out)
{
    memset(out, 0, sizeof(*out));
    snprintf(out->text, sizeof(out->text), "--");
    cJSON *state = cJSON_Parse(body);
    if (!state) return false;

    const cJSON *st = cJSON_GetObjectItem(state, "state");
    const cJSON *field = get_field(state, cfg->get);
    out->on = cJSON_IsString(st) && state_is_on(st->valuestring);
    if (cJSON_IsNumber(field)) {
        out->has_value = true;
        out->value = (float)field->valuedouble;
    } else if (cJSON_IsString(field) && field->valuestring[0]) {
        char *end;
        float v = strtof(field->valuestring, &end);
        if (*end == '\0') {
            out->has_value = true;
            out->value = v;
        }
    }
    if (out->has_value) {
        // Light brightness comes as 0-255; show it as a percentage like brightness_pct.
        if (cfg->type == HA_LIGHT && strcmp(cfg->get, "attributes.brightness") == 0) {
            out->value = out->value * 100.0f / 255.0f;
        }
        const float v = out->value;
        const bool whole = v == (float)(long)v;
        snprintf(out->text, sizeof(out->text), "%.*f%s%s", whole ? 0 : 1, v, cfg->unit[0] ? " " : "", cfg->unit);
    } else if (cJSON_IsString(field)) {
        snprintf(out->text, sizeof(out->text), "%s", field->valuestring);
    } else if (cJSON_IsString(st)) {
        snprintf(out->text, sizeof(out->text), "%s", st->valuestring);   // e.g. a light that is off
    }
    cJSON_Delete(state);
    return true;
}

static bool service_request(const ha_entity_t *cfg, const char *domain, const char *service, const char *field,
                            float value, char *path, size_t path_size, char *body, size_t body_size)
{
    if (snprintf(path, path_size, "/api/services/%s/%s", domain, service) >= (int)path_size) return false;
    int n;
    if (field) {
        n = snprintf(body, body_size, "{\"entity_id\":\"%s\",\"%s\":%g}", cfg->id, field, value);
    } else {
        n = snprintf(body, body_size, "{\"entity_id\":\"%s\"}", cfg->id);
    }
    return n < (int)body_size;
}

bool ha_core_toggle_request(const ha_entity_t *cfg, bool on, char *path, size_t path_size,
                            char *body, size_t body_size)
{
    if (!ha_type_switchable(cfg->type)) return false;
    char domain[24];
    if (!split_dot(cfg->id, domain, sizeof(domain), NULL)) return false;
    const char *service = cfg->type == HA_COVER ? (on ? "open_cover" : "close_cover")
                                                : (on ? "turn_on" : "turn_off");
    return service_request(cfg, domain, service, NULL, 0, path, path_size, body, body_size);
}

bool ha_core_value_request(const ha_entity_t *cfg, float value, char *path, size_t path_size,
                           char *body, size_t body_size)
{
    if (!ha_entity_settable(cfg)) return false;
    char domain[24];
    const char *service;
    if (!split_dot(cfg->set_service, domain, sizeof(domain), &service)) return false;
    return service_request(cfg, domain, service, cfg->set_field, value, path, path_size, body, body_size);
}
