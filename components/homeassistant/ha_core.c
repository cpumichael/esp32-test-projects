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
#define DEFAULT_MIN_KELVIN 2000
#define DEFAULT_MAX_KELVIN 6500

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
        e->light.min_kelvin = DEFAULT_MIN_KELVIN;
        e->light.max_kelvin = DEFAULT_MAX_KELVIN;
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
        const cJSON *controls = cJSON_GetObjectItem(item, "controls");
        if (controls && e->type != HA_LIGHT) {
            warn("%s: \"controls\" only applies to lights; ignored", e->id);
        } else {
            const cJSON *c;
            cJSON_ArrayForEach(c, controls) {
                const char *n = cJSON_IsString(c) ? c->valuestring : "";
                if (strcmp(n, "brightness") == 0) e->controls |= HA_CTL_BRIGHTNESS;
                else if (strcmp(n, "color_temp") == 0) e->controls |= HA_CTL_COLOR_TEMP;
                else if (strcmp(n, "color") == 0) e->controls |= HA_CTL_COLOR;
                else warn("%s: unknown control \"%.20s\" (brightness, color_temp, color); ignored", e->id, n);
            }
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

// The attribute name of a `get` of "attributes.<name>", or NULL for "state".
static const char *get_attr(const ha_entity_t *cfg)
{
    return strncmp(cfg->get, "attributes.", 11) == 0 ? cfg->get + 11 : NULL;
}

static void raw_set_state(ha_raw_t *raw, const cJSON *st)
{
    if (!cJSON_IsString(st)) return;
    raw->has_state = true;
    snprintf(raw->state, sizeof(raw->state), "%s", st->valuestring);
}

// An attribute value: number, string, or anything else (null, list, ...) = none.
static void raw_set_field(ha_raw_t *raw, const cJSON *v)
{
    if (cJSON_IsNumber(v)) {
        raw->kind = HA_FIELD_NUMBER;
        raw->num = v->valuedouble;
    } else if (cJSON_IsString(v)) {
        raw->kind = HA_FIELD_STRING;
        snprintf(raw->str, sizeof(raw->str), "%s", v->valuestring);
    } else {
        raw->kind = HA_FIELD_NONE;
    }
}

// Light attributes (entities with controls). A null or malformed value clears the attribute.
static void raw_set_light_attr(ha_raw_t *raw, const char *name, const cJSON *v)
{
    const bool num = cJSON_IsNumber(v);
    if (strcmp(name, "brightness") == 0) {
        raw->has_brightness = num;
        if (num) raw->brightness = v->valueint;
    } else if (strcmp(name, "color_temp_kelvin") == 0) {
        raw->has_kelvin = num;
        if (num) raw->kelvin = v->valueint;
    } else if (strcmp(name, "min_color_temp_kelvin") == 0) {
        raw->has_min_k = num;
        if (num) raw->min_k = v->valueint;
    } else if (strcmp(name, "max_color_temp_kelvin") == 0) {
        raw->has_max_k = num;
        if (num) raw->max_k = v->valueint;
    } else if (strcmp(name, "hs_color") == 0) {
        const cJSON *h = cJSON_GetArrayItem(v, 0), *sat = cJSON_GetArrayItem(v, 1);
        raw->has_hs = cJSON_IsArray(v) && cJSON_IsNumber(h) && cJSON_IsNumber(sat);
        if (raw->has_hs) {
            raw->hue = (float)h->valuedouble;
            raw->sat = (float)sat->valuedouble;
        }
    } else if (strcmp(name, "xy_color") == 0) {
        const cJSON *x = cJSON_GetArrayItem(v, 0), *y = cJSON_GetArrayItem(v, 1);
        raw->has_xy = cJSON_IsArray(v) && cJSON_IsNumber(x) && cJSON_IsNumber(y);
        if (raw->has_xy) {
            raw->x = (float)x->valuedouble;
            raw->y = (float)y->valuedouble;
        }
    } else if (strcmp(name, "color_mode") == 0) {
        snprintf(raw->color_mode, sizeof(raw->color_mode), "%s", cJSON_IsString(v) ? v->valuestring : "");
    }
}

// Every light attribute in an attributes object.
static void raw_set_light_attrs(ha_raw_t *raw, const cJSON *attrs)
{
    const cJSON *a;
    cJSON_ArrayForEach(a, attrs) {
        if (a->string) raw_set_light_attr(raw, a->string, a);
    }
}

void ha_core_light(const ha_entity_t *cfg, const ha_raw_t *raw, ha_light_t *out)
{
    memset(out, 0, sizeof(*out));
    out->has_brightness = raw->has_brightness;
    if (raw->has_brightness) {
        int pct = (raw->brightness * 100 + 127) / 255;
        if (pct < 1 && raw->brightness > 0) pct = 1;
        out->brightness_pct = pct > 100 ? 100 : pct;
    }
    out->min_kelvin = raw->has_min_k ? raw->min_k : DEFAULT_MIN_KELVIN;
    out->max_kelvin = raw->has_max_k ? raw->max_k : DEFAULT_MAX_KELVIN;
    if (out->min_kelvin <= 0 || out->max_kelvin <= out->min_kelvin) {
        out->min_kelvin = DEFAULT_MIN_KELVIN;
        out->max_kelvin = DEFAULT_MAX_KELVIN;
    }
    out->has_kelvin = raw->has_kelvin;
    out->kelvin = raw->kelvin;
    if (!raw->has_kelvin && raw->has_xy) {
        // Color mode reports no Kelvin: estimate the nearest white from xy (McCamy's
        // approximation of the correlated color temperature), clamped to the bulb's range.
        const float d = 0.1858f - raw->y;
        int k = out->max_kelvin;   // y at the formula's pole: far from any white
        if (d > 0.001f || d < -0.001f) {
            const float n = (raw->x - 0.3320f) / d;
            k = (int)(449.0f * n * n * n + 3525.0f * n * n + 6823.3f * n + 5520.33f);
        }
        out->has_kelvin = true;
        out->kelvin_estimated = true;
        out->kelvin = k < out->min_kelvin ? out->min_kelvin : k > out->max_kelvin ? out->max_kelvin : k;
    }
    out->has_hs = raw->has_hs;
    out->hue = raw->hue;
    out->sat = raw->sat;
    const char *m = raw->color_mode;
    if (strcmp(m, "color_temp") == 0) {
        out->mode = HA_LIGHT_MODE_TEMP;
    } else if (strcmp(m, "hs") == 0 || strcmp(m, "xy") == 0 || strncmp(m, "rgb", 3) == 0) {
        out->mode = HA_LIGHT_MODE_COLOR;
    }
}

void ha_core_reading(const ha_entity_t *cfg, const ha_raw_t *raw, ha_reading_t *out)
{
    memset(out, 0, sizeof(*out));
    snprintf(out->text, sizeof(out->text), "--");
    if (!raw->has_state) return;
    out->on = state_is_on(raw->state);

    // The field: the state itself for get "state", otherwise the attribute.
    ha_field_kind_t kind = HA_FIELD_STRING;
    const char *str = raw->state;
    if (get_attr(cfg)) {
        kind = raw->kind;
        str = raw->str;
    }
    if (kind == HA_FIELD_NUMBER) {
        out->has_value = true;
        out->value = (float)raw->num;
    } else if (kind == HA_FIELD_STRING && str[0]) {
        char *end;
        float v = strtof(str, &end);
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
    } else if (kind == HA_FIELD_STRING) {
        snprintf(out->text, sizeof(out->text), "%.*s", (int)sizeof(out->text) - 1, str);
    } else {
        snprintf(out->text, sizeof(out->text), "%.*s", (int)sizeof(out->text) - 1, raw->state);   // e.g. a light that is off
    }
}

bool ha_core_parse_state(const ha_entity_t *cfg, const char *body, ha_reading_t *out)
{
    ha_raw_t raw = { 0 };
    cJSON *state = cJSON_Parse(body);
    if (!state) {
        ha_core_reading(cfg, &raw, out);
        return false;
    }
    raw_set_state(&raw, cJSON_GetObjectItem(state, "state"));
    const char *attr = get_attr(cfg);
    if (attr) raw_set_field(&raw, cJSON_GetObjectItem(cJSON_GetObjectItem(state, "attributes"), attr));
    if (cfg->controls) raw_set_light_attrs(&raw, cJSON_GetObjectItem(state, "attributes"));
    cJSON_Delete(state);
    ha_core_reading(cfg, &raw, out);
    return true;
}

// ---- WebSocket API

bool ha_core_ws_url(const char *base, char *out, size_t size)
{
    const char *scheme, *rest;
    if (strncmp(base, "http://", 7) == 0) {
        scheme = "ws://";
        rest = base + 7;
    } else if (strncmp(base, "https://", 8) == 0) {
        scheme = "wss://";
        rest = base + 8;
    } else {
        return false;
    }
    size_t len = strlen(rest);
    while (len && rest[len - 1] == '/') len--;
    if (len == 0) return false;
    return snprintf(out, size, "%s%.*s/api/websocket", scheme, (int)len, rest) < (int)size;
}

// Print and free a message object.
static char *finish(cJSON *msg)
{
    char *s = msg ? cJSON_PrintUnformatted(msg) : NULL;
    cJSON_Delete(msg);
    return s;
}

char *ha_core_auth_msg(const char *token)
{
    cJSON *m = cJSON_CreateObject();
    cJSON_AddStringToObject(m, "type", "auth");
    cJSON_AddStringToObject(m, "access_token", token);
    return finish(m);
}

static cJSON *new_msg(int id, const char *type)
{
    cJSON *m = cJSON_CreateObject();
    cJSON_AddNumberToObject(m, "id", id);
    cJSON_AddStringToObject(m, "type", type);
    return m;
}

char *ha_core_subscribe_msg(int id, const ha_entity_t *entities, int n)
{
    if (n <= 0) return NULL;
    cJSON *m = new_msg(id, "subscribe_entities");
    cJSON *ids = cJSON_AddArrayToObject(m, "entity_ids");
    for (int i = 0; i < n; i++) cJSON_AddItemToArray(ids, cJSON_CreateString(entities[i].id));
    return finish(m);
}

// call_service <domain>.<service> on cfg, with field = value in service_data if field != NULL.
static char *service_msg(int id, const ha_entity_t *cfg, const char *domain, const char *service,
                         const char *field, float value)
{
    cJSON *m = new_msg(id, "call_service");
    cJSON_AddStringToObject(m, "domain", domain);
    cJSON_AddStringToObject(m, "service", service);
    cJSON *data = cJSON_AddObjectToObject(m, "service_data");
    if (field) {
        // Through %g so 21.5f goes out as 21.5, not 21.500000953674316.
        char num[32];
        snprintf(num, sizeof(num), "%g", value);
        cJSON_AddNumberToObject(data, field, strtod(num, NULL));
    }
    cJSON *target = cJSON_AddObjectToObject(m, "target");
    cJSON_AddStringToObject(target, "entity_id", cfg->id);
    return finish(m);
}

char *ha_core_toggle_msg(int id, const ha_entity_t *cfg, bool on)
{
    if (!ha_type_switchable(cfg->type)) return NULL;
    char domain[24];
    if (!split_dot(cfg->id, domain, sizeof(domain), NULL)) return NULL;
    const char *service = cfg->type == HA_COVER ? (on ? "open_cover" : "close_cover")
                                                : (on ? "turn_on" : "turn_off");
    return service_msg(id, cfg, domain, service, NULL, 0);
}

char *ha_core_flip_msg(int id, const ha_entity_t *cfg)
{
    if (!ha_type_switchable(cfg->type)) return NULL;
    char domain[24];
    if (!split_dot(cfg->id, domain, sizeof(domain), NULL)) return NULL;
    return service_msg(id, cfg, domain, "toggle", NULL, 0);
}

char *ha_core_value_msg(int id, const ha_entity_t *cfg, float value)
{
    if (!ha_entity_settable(cfg)) return NULL;
    char domain[24];
    const char *service;
    if (!split_dot(cfg->set_service, domain, sizeof(domain), &service)) return NULL;
    return service_msg(id, cfg, domain, service, cfg->set_field, value);
}

// Round to one decimal, so 21.5f goes out as 21.5, not 21.500000953674316.
static double round1(float v)
{
    char num[32];
    snprintf(num, sizeof(num), "%.1f", v);
    return strtod(num, NULL);
}

char *ha_core_light_msg(int id, const ha_entity_t *cfg, const ha_light_cmd_t *cmd)
{
    if (cfg->type != HA_LIGHT || !cmd->set) return NULL;
    cJSON *m = new_msg(id, "call_service");
    cJSON_AddStringToObject(m, "domain", "light");
    cJSON_AddStringToObject(m, "service", "turn_on");
    cJSON *data = cJSON_AddObjectToObject(m, "service_data");
    if (cmd->set & HA_LIGHT_SET_BRIGHTNESS) {
        const int b = cmd->brightness_pct < 1 ? 1 : cmd->brightness_pct > 100 ? 100 : cmd->brightness_pct;
        cJSON_AddNumberToObject(data, "brightness_pct", b);
    }
    if (cmd->set & HA_LIGHT_SET_KELVIN) cJSON_AddNumberToObject(data, "color_temp_kelvin", cmd->kelvin);
    if (cmd->set & HA_LIGHT_SET_HS) {
        cJSON *hs = cJSON_AddArrayToObject(data, "hs_color");
        cJSON_AddItemToArray(hs, cJSON_CreateNumber(round1(cmd->hue)));
        cJSON_AddItemToArray(hs, cJSON_CreateNumber(round1(cmd->sat)));
    }
    cJSON *target = cJSON_AddObjectToObject(m, "target");
    cJSON_AddStringToObject(target, "entity_id", cfg->id);
    return finish(m);
}

static int find_entity(const ha_entity_t *cfg, int n, const char *id)
{
    for (int i = 0; i < n; i++) {
        if (strcmp(cfg[i].id, id) == 0) return i;
    }
    return -1;
}

// Apply one subscribe_entities event to raw[]. Compressed states: "s" = state,
// "a" = attributes; diffs: "+" = new/changed, "-": {"a": [removed attribute names]}.
static uint32_t apply_event(const cJSON *ev, const ha_entity_t *cfg, int n, ha_raw_t *raw)
{
    uint32_t changed = 0;
    const cJSON *item;

    cJSON_ArrayForEach(item, cJSON_GetObjectItem(ev, "a")) {
        const int i = find_entity(cfg, n, item->string);
        if (i < 0) continue;
        const char *attr = get_attr(&cfg[i]);
        memset(&raw[i], 0, sizeof(raw[i]));
        raw_set_state(&raw[i], cJSON_GetObjectItem(item, "s"));
        if (attr) raw_set_field(&raw[i], cJSON_GetObjectItem(cJSON_GetObjectItem(item, "a"), attr));
        if (cfg[i].controls) raw_set_light_attrs(&raw[i], cJSON_GetObjectItem(item, "a"));
        changed |= 1u << i;
    }

    cJSON_ArrayForEach(item, cJSON_GetObjectItem(ev, "c")) {
        const int i = find_entity(cfg, n, item->string);
        if (i < 0) continue;
        const char *attr = get_attr(&cfg[i]);
        const cJSON *add = cJSON_GetObjectItem(item, "+");
        const cJSON *del = cJSON_GetObjectItem(item, "-");
        raw_set_state(&raw[i], cJSON_GetObjectItem(add, "s"));
        if (cfg[i].controls) {
            raw_set_light_attrs(&raw[i], cJSON_GetObjectItem(add, "a"));
            const cJSON *gone;
            cJSON_ArrayForEach(gone, cJSON_GetObjectItem(del, "a")) {
                if (cJSON_IsString(gone)) raw_set_light_attr(&raw[i], gone->valuestring, NULL);
            }
        }
        if (attr) {
            const cJSON *v = cJSON_GetObjectItem(cJSON_GetObjectItem(add, "a"), attr);
            if (v) raw_set_field(&raw[i], v);
            const cJSON *gone;
            cJSON_ArrayForEach(gone, cJSON_GetObjectItem(del, "a")) {
                if (cJSON_IsString(gone) && strcmp(gone->valuestring, attr) == 0) raw[i].kind = HA_FIELD_NONE;
            }
        }
        changed |= 1u << i;
    }

    cJSON_ArrayForEach(item, cJSON_GetObjectItem(ev, "r")) {
        const int i = cJSON_IsString(item) ? find_entity(cfg, n, item->valuestring) : -1;
        if (i < 0) continue;
        memset(&raw[i], 0, sizeof(raw[i]));
        changed |= 1u << i;
    }
    return changed;
}

void ha_core_ws_message(const char *json, const ha_entity_t *cfg, int n, ha_raw_t *raw, ha_ws_msg_t *msg)
{
    memset(msg, 0, sizeof(*msg));
    cJSON *m = cJSON_Parse(json);
    const cJSON *type = cJSON_GetObjectItem(m, "type");
    if (!cJSON_IsString(type)) {
        cJSON_Delete(m);
        return;   // HA_WS_INVALID
    }
    const cJSON *id = cJSON_GetObjectItem(m, "id");
    if (cJSON_IsNumber(id)) msg->id = id->valueint;
    const char *t = type->valuestring;

    if (strcmp(t, "auth_required") == 0) {
        msg->kind = HA_WS_AUTH_REQUIRED;
    } else if (strcmp(t, "auth_ok") == 0) {
        msg->kind = HA_WS_AUTH_OK;
    } else if (strcmp(t, "auth_invalid") == 0) {
        msg->kind = HA_WS_AUTH_INVALID;
        copy_str(msg->error, sizeof(msg->error), cJSON_GetObjectItem(m, "message"), "");
    } else if (strcmp(t, "result") == 0) {
        msg->kind = HA_WS_RESULT;
        msg->success = cJSON_IsTrue(cJSON_GetObjectItem(m, "success"));
        if (!msg->success) {
            const cJSON *err = cJSON_GetObjectItem(m, "error");
            const cJSON *code = cJSON_GetObjectItem(err, "code");
            const cJSON *text = cJSON_GetObjectItem(err, "message");
            snprintf(msg->error, sizeof(msg->error), "%s%s%s", cJSON_IsString(code) ? code->valuestring : "",
                     cJSON_IsString(code) && cJSON_IsString(text) ? ": " : "",
                     cJSON_IsString(text) ? text->valuestring : "");
        }
    } else if (strcmp(t, "event") == 0) {
        msg->kind = HA_WS_EVENT;
        if (n > 32) n = 32;
        if (cfg && raw) msg->changed = apply_event(cJSON_GetObjectItem(m, "event"), cfg, n, raw);
    } else {
        msg->kind = HA_WS_OTHER;
    }
    cJSON_Delete(m);
}
