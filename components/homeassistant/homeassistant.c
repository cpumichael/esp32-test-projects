#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "ha_core.h"
#include "homeassistant.h"
#include "wifi.h"

// HTTP, locking, polling and the state cache. Parsing and request building live in
// ha_core.c, which tools/test_ha.sh tests on the host.

static const char *TAG = "ha";

#define RESPONSE_MAX    8192     // a state with attributes; lights and climate run 1-3 KB
#define HTTP_TIMEOUT_MS 5000

// The entity list is embedded by CMakeLists.txt (EMBED_TXTFILES, NUL-terminated).
#if HA_ENTITIES_EXAMPLE
extern const char entities_json[] asm("_binary_ha_entities_example_json_start");
#else
extern const char entities_json[] asm("_binary_ha_entities_json_start");
#endif

static ha_entity_t s_entities[HA_MAX_ENTITIES];
static int s_count;
static SemaphoreHandle_t s_lock;     // guards s_entities' cached state and s_generation
static SemaphoreHandle_t s_http;     // one request at a time (poll task vs. UI sets)
static uint32_t s_generation;
static char *s_auth;                 // "Bearer <token>"; never logged

bool ha_configured(void)
{
    return CONFIG_HA_URL[0] != '\0' && CONFIG_HA_TOKEN[0] != '\0';
}

static void core_log(const char *msg)
{
    ESP_LOGW(TAG, "%s", msg);
}

esp_err_t ha_init(void)
{
    if (!s_lock) s_lock = xSemaphoreCreateMutex();
    if (!s_http) s_http = xSemaphoreCreateMutex();
    if (!s_lock || !s_http) return ESP_ERR_NO_MEM;

    ha_core_set_log(core_log);
    const int n = ha_core_parse_entities(entities_json, s_entities, HA_MAX_ENTITIES);
    if (n < 0) return ESP_ERR_INVALID_ARG;
    s_count = n;
    for (int i = 0; i < s_count; i++) {
        const ha_entity_t *e = &s_entities[i];
        ESP_LOGI(TAG, "Entity %d: %s (%s), get %s%s%s", i, e->id, ha_type_name(e->type), e->get,
                 ha_entity_settable(e) ? ", set " : "", ha_entity_settable(e) ? e->set_service : "");
    }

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
        err = esp_http_client_open(client, body ? (int)strlen(body) : 0);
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
    ha_reading_t r;
    const bool ok = ha_core_parse_state(&s_entities[i], resp, &r);
    free(resp);
    if (!ok) return ESP_ERR_INVALID_RESPONSE;

    xSemaphoreTake(s_lock, portMAX_DELAY);
    ha_entity_t *e = &s_entities[i];
    const bool changed = !e->valid || e->on != r.on || e->has_value != r.has_value || e->value != r.value ||
                         strcmp(e->text, r.text) != 0;
    e->valid = true;
    e->on = r.on;
    e->has_value = r.has_value;
    e->value = r.value;
    snprintf(e->text, sizeof(e->text), "%s", r.text);
    e->updated_us = esp_timer_get_time();
    if (changed) s_generation++;
    xSemaphoreGive(s_lock);
    return ESP_OK;
}

static esp_err_t call_service(int i, const char *path, const char *body)
{
    char *resp = NULL;
    int status = 0;
    esp_err_t err = request(path, body, &resp, &status);
    if (err != ESP_OK) return err;
    free(resp);
    if (status != 200) {
        ESP_LOGW(TAG, "POST %s for %s: HTTP %d", path, s_entities[i].id, status);
        return ESP_FAIL;
    }
    ESP_LOGI(TAG, "POST %s for %s", path, s_entities[i].id);
    return ha_refresh(i);   // show the new state right away
}

esp_err_t ha_set_on(int i, bool on)
{
    if (i < 0 || i >= s_count) return ESP_ERR_INVALID_ARG;
    char path[96], body[160];
    if (!ha_core_toggle_request(&s_entities[i], on, path, sizeof(path), body, sizeof(body))) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    return call_service(i, path, body);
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
    char path[96], body[160];
    if (!ha_core_value_request(&s_entities[i], value, path, sizeof(path), body, sizeof(body))) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    return call_service(i, path, body);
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
