#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cJSON.h"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "homeassistant.h"
#include "wifi.h"

static const char *TAG = "ha";

#define MAX_ENTITIES  24
#define RESPONSE_MAX  8192     // a state with attributes; lights and climate run 1-3 KB
#define HTTP_TIMEOUT_MS 5000

// The entity list is embedded by CMakeLists.txt (EMBED_TXTFILES, NUL-terminated).
#if HA_ENTITIES_EXAMPLE
extern const char entities_json[] asm("_binary_ha_entities_example_json_start");
#else
extern const char entities_json[] asm("_binary_ha_entities_json_start");
#endif

static ha_entity_t s_entities[MAX_ENTITIES];
static int s_count;
static SemaphoreHandle_t s_lock;     // guards s_entities' cached state and s_generation
static SemaphoreHandle_t s_http;     // one request at a time (poll task vs. UI sets)
static uint32_t s_generation;
static char *s_auth;                 // "Bearer <token>"; never logged

static const struct {
    const char *name;
    ha_type_t type;
    const char *get;          // default `get`
    const char *service;      // default set service ("" = none)
    const char *field;        // default set field
} TYPES[] = {
    { "sensor",        HA_SENSOR,        "state",                       "",                       "" },
    { "binary_sensor", HA_BINARY_SENSOR, "state",                       "",                       "" },
    { "switch",        HA_SWITCH,        "state",                       "",                       "" },
    { "light",         HA_LIGHT,         "state",                       "light.turn_on",          "brightness_pct" },
    { "number",        HA_NUMBER,        "state",                       "number.set_value",       "value" },
    { "cover",         HA_COVER,         "attributes.current_position", "cover.set_cover_position", "position" },
    { "climate",       HA_CLIMATE,       "attributes.current_temperature", "climate.set_temperature", "temperature" },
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
    return e->set_service[0] != '\0';
}

bool ha_configured(void)
{
    return CONFIG_HA_URL[0] != '\0' && CONFIG_HA_TOKEN[0] != '\0';
}

static void copy_str(char *dst, size_t size, const cJSON *item, const char *fallback)
{
    const char *s = cJSON_IsString(item) ? item->valuestring : fallback;
    snprintf(dst, size, "%s", s ? s : "");
}

// The domain is the entity_id's prefix: "light.kitchen" -> "light".
static void entity_domain(const char *id, char *out, size_t size)
{
    const char *dot = strchr(id, '.');
    size_t n = dot ? (size_t)(dot - id) : strlen(id);
    if (n >= size) n = size - 1;
    memcpy(out, id, n);
    out[n] = '\0';
}

esp_err_t ha_init(void)
{
    if (!s_lock) s_lock = xSemaphoreCreateMutex();
    if (!s_http) s_http = xSemaphoreCreateMutex();
    if (!s_lock || !s_http) return ESP_ERR_NO_MEM;

    cJSON *root = cJSON_Parse(entities_json);
    if (!root) {
        ESP_LOGE(TAG, "Entity list is not valid JSON (near: %.20s)", cJSON_GetErrorPtr() ? cJSON_GetErrorPtr() : "?");
        return ESP_ERR_INVALID_ARG;
    }
    const cJSON *list = cJSON_GetObjectItem(root, "entities");
    s_count = 0;
    const cJSON *item;
    cJSON_ArrayForEach(item, list) {
        if (s_count == MAX_ENTITIES) {
            ESP_LOGW(TAG, "More than %d entities; ignoring the rest", MAX_ENTITIES);
            break;
        }
        const cJSON *id = cJSON_GetObjectItem(item, "id");
        const cJSON *type = cJSON_GetObjectItem(item, "type");
        if (!cJSON_IsString(id) || !cJSON_IsString(type)) {
            ESP_LOGW(TAG, "Entity %d needs \"id\" and \"type\"; skipped", s_count);
            continue;
        }
        size_t t = 0;
        while (t < TYPE_COUNT && strcmp(TYPES[t].name, type->valuestring) != 0) t++;
        if (t == TYPE_COUNT) {
            ESP_LOGW(TAG, "%s: unknown type \"%s\"; skipped", id->valuestring, type->valuestring);
            continue;
        }
        ha_entity_t *e = &s_entities[s_count];
        memset(e, 0, sizeof(*e));
        e->type = TYPES[t].type;
        copy_str(e->id, sizeof(e->id), id, "");
        copy_str(e->name, sizeof(e->name), cJSON_GetObjectItem(item, "name"), e->id);
        copy_str(e->get, sizeof(e->get), cJSON_GetObjectItem(item, "get"), TYPES[t].get);
        copy_str(e->unit, sizeof(e->unit), cJSON_GetObjectItem(item, "unit"), "");
        const cJSON *set = cJSON_GetObjectItem(item, "set");
        copy_str(e->set_service, sizeof(e->set_service), cJSON_GetObjectItem(set, "service"), TYPES[t].service);
        copy_str(e->set_field, sizeof(e->set_field), cJSON_GetObjectItem(set, "field"), TYPES[t].field);
        if (cJSON_IsFalse(set)) e->set_service[0] = '\0';   // "set": false makes it read-only
        snprintf(e->text, sizeof(e->text), "--");
        ESP_LOGI(TAG, "Entity %d: %s (%s), get %s%s%s", s_count, e->id, TYPES[t].name, e->get,
                 e->set_service[0] ? ", set " : "", e->set_service);
        s_count++;
    }
    cJSON_Delete(root);

    if (ha_configured()) {
        const size_t len = strlen("Bearer ") + strlen(CONFIG_HA_TOKEN) + 1;
        s_auth = malloc(len);
        if (!s_auth) return ESP_ERR_NO_MEM;
        snprintf(s_auth, len, "Bearer %s", CONFIG_HA_TOKEN);
        ESP_LOGI(TAG, "%d entities from %s, server %s, token %d chars", s_count,
                 HA_ENTITIES_EXAMPLE ? "ha_entities.example.json" : "ha_entities.json", CONFIG_HA_URL,
                 (int)strlen(CONFIG_HA_TOKEN));
    } else {
        ESP_LOGW(TAG, "%d entities, but CONFIG_HA_URL or CONFIG_HA_TOKEN is not set (secrets.defaults)", s_count);
    }
    return ESP_OK;
}

int ha_entity_count(void) { return s_count; }

uint32_t ha_generation(void)
{
    if (!s_lock) return 0;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    uint32_t g = s_generation;
    xSemaphoreGive(s_lock);
    return g;
}

bool ha_entity_get(int i, ha_entity_t *out)
{
    if (i < 0 || i >= s_count || !out) return false;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    *out = s_entities[i];
    xSemaphoreGive(s_lock);
    return true;
}

// One request to the HA API. body == NULL means GET. On success *response holds the body
// (NUL-terminated, caller frees) and *status the HTTP status.
static esp_err_t request(const char *path, const char *body, char **response, int *status)
{
    if (!ha_configured() || !s_auth) return ESP_ERR_INVALID_STATE;
    if (!wifi_is_connected()) return ESP_ERR_INVALID_STATE;

    char url[192];
    snprintf(url, sizeof(url), "%s%s", CONFIG_HA_URL, path);
    esp_http_client_config_t cfg = {
        .url = url,
        .method = body ? HTTP_METHOD_POST : HTTP_METHOD_GET,
        .timeout_ms = HTTP_TIMEOUT_MS,
        .crt_bundle_attach = esp_crt_bundle_attach,   // used only for https:// URLs
    };
    char *buf = malloc(RESPONSE_MAX);
    if (!buf) return ESP_ERR_NO_MEM;

    xSemaphoreTake(s_http, portMAX_DELAY);
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    esp_err_t err = client ? ESP_OK : ESP_FAIL;
    int len = 0;
    if (err == ESP_OK) {
        esp_http_client_set_header(client, "Authorization", s_auth);
        esp_http_client_set_header(client, "Content-Type", "application/json");
        const int body_len = body ? (int)strlen(body) : 0;
        err = esp_http_client_open(client, body_len);
    }
    if (err == ESP_OK && body && esp_http_client_write(client, body, strlen(body)) < 0) err = ESP_FAIL;
    if (err == ESP_OK && esp_http_client_fetch_headers(client) < 0) err = ESP_FAIL;
    if (err == ESP_OK) {
        int n;
        while (len < RESPONSE_MAX - 1 && (n = esp_http_client_read(client, buf + len, RESPONSE_MAX - 1 - len)) > 0) {
            len += n;
        }
        *status = esp_http_client_get_status_code(client);
    }
    if (client) {
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
    }
    xSemaphoreGive(s_http);

    if (err != ESP_OK) {
        free(buf);
        return err;
    }
    buf[len] = '\0';
    *response = buf;
    return ESP_OK;
}

// Pick the `get` field out of a state object: "state" or "attributes.<name>".
static const cJSON *get_field(const cJSON *state, const char *get)
{
    if (strncmp(get, "attributes.", 11) == 0) {
        return cJSON_GetObjectItem(cJSON_GetObjectItem(state, "attributes"), get + 11);
    }
    return cJSON_GetObjectItem(state, get);
}

static bool state_is_on(const char *s)
{
    static const char *const ON[] = { "on", "open", "opening", "heat", "cool", "heat_cool", "auto", "dry", "fan_only", "home" };
    for (size_t i = 0; i < sizeof(ON) / sizeof(ON[0]); i++) {
        if (strcmp(s, ON[i]) == 0) return true;
    }
    return false;
}

esp_err_t ha_refresh(int i)
{
    if (i < 0 || i >= s_count) return ESP_ERR_INVALID_ARG;
    char path[96];
    snprintf(path, sizeof(path), "/api/states/%s", s_entities[i].id);
    char *resp = NULL;
    int status = 0;
    esp_err_t err = request(path, NULL, &resp, &status);
    if (err != ESP_OK) return err;
    if (status != 200) {
        ESP_LOGW(TAG, "GET %s: HTTP %d%s", s_entities[i].id, status,
                 status == 401 ? " (check CONFIG_HA_TOKEN)" : status == 404 ? " (unknown entity_id)" : "");
        free(resp);
        return ESP_FAIL;
    }
    cJSON *state = cJSON_Parse(resp);
    free(resp);
    if (!state) return ESP_ERR_INVALID_RESPONSE;

    const cJSON *st = cJSON_GetObjectItem(state, "state");
    const cJSON *field = get_field(state, s_entities[i].get);
    bool on = cJSON_IsString(st) && state_is_on(st->valuestring);
    bool has_value = false;
    float value = 0;
    char text[24] = "--";
    if (cJSON_IsNumber(field)) {
        has_value = true;
        value = (float)field->valuedouble;
    } else if (cJSON_IsString(field)) {
        char *end;
        value = strtof(field->valuestring, &end);
        has_value = end != field->valuestring && *end == '\0';
    }
    if (has_value) {
        // Light brightness comes as 0-255; show it as a percentage like brightness_pct.
        if (s_entities[i].type == HA_LIGHT && strcmp(s_entities[i].get, "attributes.brightness") == 0) {
            value = value * 100.0f / 255.0f;
        }
        snprintf(text, sizeof(text), "%.*f%s%s", value == (int)value ? 0 : 1, value,
                 s_entities[i].unit[0] ? " " : "", s_entities[i].unit);
    } else if (cJSON_IsString(field)) {
        snprintf(text, sizeof(text), "%s", field->valuestring);
    } else if (cJSON_IsNull(field) && cJSON_IsString(st)) {
        snprintf(text, sizeof(text), "%s", st->valuestring);   // e.g. a light that is off
    }
    cJSON_Delete(state);

    xSemaphoreTake(s_lock, portMAX_DELAY);
    ha_entity_t *e = &s_entities[i];
    const bool changed = !e->valid || e->on != on || e->has_value != has_value || e->value != value ||
                         strcmp(e->text, text) != 0;
    e->valid = true;
    e->on = on;
    e->has_value = has_value;
    e->value = value;
    snprintf(e->text, sizeof(e->text), "%s", text);
    e->updated_us = esp_timer_get_time();
    if (changed) s_generation++;
    xSemaphoreGive(s_lock);
    return ESP_OK;
}

static esp_err_t call_service(int i, const char *domain, const char *service, const char *field, float value)
{
    char path[96];
    snprintf(path, sizeof(path), "/api/services/%s/%s", domain, service);
    char body[160];
    if (field) {
        snprintf(body, sizeof(body), "{\"entity_id\":\"%s\",\"%s\":%g}", s_entities[i].id, field, value);
    } else {
        snprintf(body, sizeof(body), "{\"entity_id\":\"%s\"}", s_entities[i].id);
    }
    char *resp = NULL;
    int status = 0;
    esp_err_t err = request(path, body, &resp, &status);
    if (err != ESP_OK) return err;
    free(resp);
    if (status != 200) {
        ESP_LOGW(TAG, "%s.%s for %s: HTTP %d", domain, service, s_entities[i].id, status);
        return ESP_FAIL;
    }
    ESP_LOGI(TAG, "%s.%s for %s", domain, service, s_entities[i].id);
    return ha_refresh(i);   // show the new state right away
}

esp_err_t ha_set_on(int i, bool on)
{
    if (i < 0 || i >= s_count) return ESP_ERR_INVALID_ARG;
    if (!ha_type_switchable(s_entities[i].type)) return ESP_ERR_NOT_SUPPORTED;
    char domain[24];
    entity_domain(s_entities[i].id, domain, sizeof(domain));
    const char *service = s_entities[i].type == HA_COVER ? (on ? "open_cover" : "close_cover")
                                                         : (on ? "turn_on" : "turn_off");
    return call_service(i, domain, service, NULL, 0);
}

esp_err_t ha_toggle(int i)
{
    ha_entity_t e;
    if (!ha_entity_get(i, &e)) return ESP_ERR_INVALID_ARG;
    return ha_set_on(i, !e.on);
}

esp_err_t ha_set_value(int i, float value)
{
    if (i < 0 || i >= s_count) return ESP_ERR_INVALID_ARG;
    const ha_entity_t *e = &s_entities[i];
    if (!ha_entity_settable(e) || !e->set_field[0]) return ESP_ERR_NOT_SUPPORTED;
    char domain[24];
    entity_domain(e->set_service, domain, sizeof(domain));
    const char *dot = strchr(e->set_service, '.');
    if (!dot) return ESP_ERR_INVALID_ARG;
    return call_service(i, domain, dot + 1, e->set_field, value);
}

static void poll_task(void *arg)
{
    bool reported = false;
    for (;;) {
        if (wifi_is_connected()) {
            int ok = 0;
            esp_err_t last = ESP_OK;
            for (int i = 0; i < s_count; i++) {
                esp_err_t err = ha_refresh(i);
                if (err == ESP_OK) ok++;
                else last = err;
            }
            if (!reported || ok < s_count) {
                ESP_LOGI(TAG, "Poll: %d/%d entities read%s%s", ok, s_count, ok < s_count ? ", last error " : "",
                         ok < s_count ? esp_err_to_name(last) : "");
                reported = ok == s_count;
            }
        }
        vTaskDelay(pdMS_TO_TICKS(CONFIG_HA_POLL_MS));
    }
}

void ha_start_polling(void)
{
    if (!ha_configured() || s_count == 0) return;
    static TaskHandle_t task;
    if (!task) xTaskCreate(poll_task, "ha_poll", 6144, NULL, 4, &task);
}
