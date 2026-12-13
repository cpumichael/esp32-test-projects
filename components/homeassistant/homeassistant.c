#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_crt_bundle.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_websocket_client.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "ha_core.h"
#include "homeassistant.h"
#include "wifi.h"

// Home Assistant WebSocket API: one connection, authenticated with the long-lived token,
// with one subscribe_entities subscription per entity (subscription id i + 1 is entity i,
// so each message carries a single entity's state and stays small). Service calls go over
// the same socket; their new state comes back through the subscription. Parsing and message
// building live in ha_core.c, which tools/test_ha.sh tests on the host.

static const char *TAG = "ha";

#define MSG_MAX         16384    // largest message we reassemble (one entity's full state)
#define CALL_TIMEOUT_MS 5000
#define SEND_TIMEOUT_MS 2000
#define RECONNECT_MS    10000
#define PENDING_US      (8 * 1000 * 1000)   // ha_toggle: give up waiting for HA's new state
#define CMD_QUEUE_LEN   8
#define LIGHT_GAP_US    (250 * 1000)        // minimum spacing of light commands

// The entity list is embedded by CMakeLists.txt (EMBED_TXTFILES, NUL-terminated).
#if HA_ENTITIES_EXAMPLE
extern const char entities_json[] asm("_binary_ha_entities_example_json_start");
#else
extern const char entities_json[] asm("_binary_ha_entities_json_start");
#endif

typedef enum { ST_DISCONNECTED, ST_AUTH, ST_SUBSCRIBING, ST_READY } ws_state_t;

static ha_entity_t s_entities[HA_MAX_ENTITIES];
static int s_count;
static SemaphoreHandle_t s_lock;     // guards s_entities' cached state, s_generation, s_state, s_call
static SemaphoreHandle_t s_call_mx;  // one service call at a time
static SemaphoreHandle_t s_call_done;
static uint32_t s_generation;
static void (*s_change_cb)(void *);
static void *s_change_arg;

// Every generation bump goes through here so a UI can block on the change callback instead
// of polling. Callers hold s_lock (except during init), so the callback must not block.
static void bump_generation(void)
{
    s_generation++;
    if (s_change_cb) s_change_cb(s_change_arg);
}
static QueueHandle_t s_cmds;         // CMD(i, op) items for the worker task
#define CMD(i, op)  ((i) * 2 + (op))
enum { OP_TOGGLE, OP_LIGHT };

// Under s_lock: ha_light_set's newest wanted values per entity (coalesced), whether they
// still wait in the queue, and whether a light command is queued or in flight.
static ha_light_cmd_t s_light_want[HA_MAX_ENTITIES];
static bool s_light_queued[HA_MAX_ENTITIES];
static ha_light_status_t s_light_status[HA_MAX_ENTITIES];

// Under s_lock: the last state HA reported, and ha_toggle's expected state.
static ha_reading_t s_real[HA_MAX_ENTITIES];
static bool s_real_valid[HA_MAX_ENTITIES];
static bool s_expect[HA_MAX_ENTITIES];
static int64_t s_deadline_us[HA_MAX_ENTITIES];
static esp_websocket_client_handle_t s_client;
static TaskHandle_t s_worker;
static bool s_started;               // under s_lock

// Touched only by the websocket task.
static ha_raw_t s_raw[HA_MAX_ENTITIES];
static char *s_msg;                  // reassembly buffer for the current frame
static int s_acked;                  // subscription results received on this connection
static bool s_auth_failed_logged;

// Under s_lock.
static ws_state_t s_state;
static bool s_paused;
static int s_next_id;
static struct {
    int id;                          // pending call id, 0 = none
    bool success;
    char error[96];
} s_call;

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
    if (!s_call_mx) s_call_mx = xSemaphoreCreateMutex();
    if (!s_call_done) s_call_done = xSemaphoreCreateBinary();
    if (!s_cmds) s_cmds = xQueueCreate(CMD_QUEUE_LEN, sizeof(int));
    if (!s_lock || !s_call_mx || !s_call_done || !s_cmds) return ESP_ERR_NO_MEM;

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

bool ha_connected(void)
{
    if (!s_lock) return false;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    bool ready = s_state == ST_READY;
    xSemaphoreGive(s_lock);
    return ready;
}

bool ha_entity_get(int i, ha_entity_t *out)
{
    if (i < 0 || i >= s_count || !out) return false;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    *out = s_entities[i];
    xSemaphoreGive(s_lock);
    return true;
}

// Change the connection state; entering or leaving READY bumps the generation so a UI
// redraws its online/offline indication. Call with s_lock held.
static void set_state_locked(ws_state_t st)
{
    if (s_paused) st = ST_DISCONNECTED;
    if ((s_state == ST_READY) != (st == ST_READY)) bump_generation();
    s_state = st;
}

static void set_state(ws_state_t st)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    set_state_locked(st);
    xSemaphoreGive(s_lock);
}

// Send from the websocket task (event handler). The message is freed.
static void send_owned(char *msg)
{
    if (!msg) return;
    if (esp_websocket_client_send_text(s_client, msg, strlen(msg), pdMS_TO_TICKS(SEND_TIMEOUT_MS)) < 0) {
        ESP_LOGW(TAG, "Send failed");
    }
    free(msg);
}

static void subscribe_all(void)
{
    s_acked = 0;
    for (int i = 0; i < s_count; i++) send_owned(ha_core_subscribe_msg(i + 1, &s_entities[i], 1));
}

// Refresh entity i from s_real, showing s_expect while a toggle is pending. Bumps the
// generation if anything visible changed. Call with s_lock held.
static void show_locked(int i)
{
    ha_entity_t *e = &s_entities[i];
    const ha_reading_t *r = &s_real[i];
    const bool valid = e->pending || s_real_valid[i];
    const bool on = e->pending ? s_expect[i] : r->on;
    const bool changed = e->valid != valid || e->on != on || e->has_value != r->has_value ||
                         e->value != r->value || strcmp(e->text, r->text) != 0;
    e->valid = valid;
    e->on = on;
    e->has_value = r->has_value;
    e->value = r->value;
    snprintf(e->text, sizeof(e->text), "%s", r->text);
    if (changed) bump_generation();
}

// End a pending toggle and show HA's real state. Call with s_lock held.
static void settle_locked(int i)
{
    if (!s_entities[i].pending) return;
    s_entities[i].pending = false;
    bump_generation();   // the pending mark goes away even if the state matches
    show_locked(i);
}

// Update the cache from s_raw for the entities in mask.
static void publish(uint32_t mask)
{
    const int64_t now = esp_timer_get_time();
    xSemaphoreTake(s_lock, portMAX_DELAY);
    for (int i = 0; i < s_count; i++) {
        if (!(mask & (1u << i))) continue;
        ha_core_reading(&s_entities[i], &s_raw[i], &s_real[i]);
        if (s_entities[i].controls) {
            ha_light_t l;
            ha_core_light(&s_entities[i], &s_raw[i], &l);
            if (memcmp(&l, &s_entities[i].light, sizeof(l)) != 0) {
                s_entities[i].light = l;
                bump_generation();
            }
        }
        s_real_valid[i] = s_raw[i].has_state;
        if (s_real_valid[i]) s_entities[i].updated_us = now;
        // HA reached the state the user asked for: the toggle is confirmed. (Other
        // changes, such as the old state after a quick second tap, keep it pending.)
        if (s_entities[i].pending && s_real_valid[i] && s_real[i].on == s_expect[i]) {
            settle_locked(i);
        } else {
            show_locked(i);
        }
    }
    xSemaphoreGive(s_lock);
}

// Fail a pending call (connection lost). Call with s_lock held.
static void fail_call_locked(const char *why)
{
    if (s_call.id == 0) return;
    s_call.id = 0;
    s_call.success = false;
    snprintf(s_call.error, sizeof(s_call.error), "%s", why);
    xSemaphoreGive(s_call_done);
}

static void handle_message(const char *json)
{
    ha_ws_msg_t m;
    ha_core_ws_message(json, s_entities, s_count, s_raw, &m);
    switch (m.kind) {
    case HA_WS_AUTH_REQUIRED: {
        set_state(ST_AUTH);
        send_owned(ha_core_auth_msg(CONFIG_HA_TOKEN));
        break;
    }
    case HA_WS_AUTH_OK:
        ESP_LOGI(TAG, "Authenticated; subscribing to %d entities", s_count);
        s_auth_failed_logged = false;
        xSemaphoreTake(s_lock, portMAX_DELAY);
        set_state_locked(ST_SUBSCRIBING);
        s_next_id = s_count + 1;   // ids 1..count are the subscriptions
        xSemaphoreGive(s_lock);
        subscribe_all();
        break;
    case HA_WS_AUTH_INVALID:
        // HA closes the socket; the client reconnects after reconnect_timeout_ms.
        if (!s_auth_failed_logged) {
            ESP_LOGE(TAG, "Authentication failed (%s): check CONFIG_HA_TOKEN", m.error);
            s_auth_failed_logged = true;
        }
        set_state(ST_DISCONNECTED);
        break;
    case HA_WS_RESULT:
        if (m.id >= 1 && m.id <= s_count) {
            // A failed subscription (bad entity_id, ...) still counts as answered.
            if (!m.success) ESP_LOGW(TAG, "Subscribe %s: %s", s_entities[m.id - 1].id, m.error);
            if (++s_acked == s_count) {
                ESP_LOGI(TAG, "Subscribed to %d entities", s_count);
                set_state(ST_READY);
            }
        } else {
            xSemaphoreTake(s_lock, portMAX_DELAY);
            if (m.id != 0 && m.id == s_call.id) {
                s_call.id = 0;
                s_call.success = m.success;
                snprintf(s_call.error, sizeof(s_call.error), "%s", m.error);
                xSemaphoreGive(s_call_done);
            }
            xSemaphoreGive(s_lock);
        }
        break;
    case HA_WS_EVENT:
        if (m.changed) publish(m.changed);
        break;
    case HA_WS_INVALID:
        ESP_LOGW(TAG, "Unparsable message (%d bytes)", (int)strlen(json));
        break;
    default:
        break;
    }
}

static void on_ws_event(void *arg, esp_event_base_t base, int32_t id, void *event_data)
{
    const esp_websocket_event_data_t *d = event_data;
    switch (id) {
    case WEBSOCKET_EVENT_CONNECTED:
        ESP_LOGI(TAG, "Connected to %s", CONFIG_HA_URL);
        set_state(ST_AUTH);   // auth_required comes next
        break;
    case WEBSOCKET_EVENT_DISCONNECTED:
    case WEBSOCKET_EVENT_CLOSED:
    case WEBSOCKET_EVENT_ERROR: {
        xSemaphoreTake(s_lock, portMAX_DELAY);
        const bool was = s_state != ST_DISCONNECTED;
        set_state_locked(ST_DISCONNECTED);
        fail_call_locked("disconnected");
        xSemaphoreGive(s_lock);
        if (was) ESP_LOGW(TAG, "Disconnected; retrying");
        free(s_msg);
        s_msg = NULL;
        break;
    }
    case WEBSOCKET_EVENT_DATA:
        // Text frames only (pings, pongs and close are handled by the client). A frame larger
        // than the client buffer arrives in pieces: payload_offset/payload_len.
        if (d->op_code != 0x1 && !(d->op_code == 0x0 && s_msg)) break;
        if (d->payload_len > MSG_MAX - 1) {
            if (d->payload_offset == 0) ESP_LOGW(TAG, "Dropping a %d-byte message (max %d)", d->payload_len, MSG_MAX - 1);
            break;
        }
        if (d->payload_offset == 0) {
            free(s_msg);
            s_msg = malloc(d->payload_len + 1);
            if (!s_msg) {
                ESP_LOGE(TAG, "No memory for a %d-byte message", d->payload_len);
                break;
            }
        }
        if (!s_msg || d->payload_offset + d->data_len > d->payload_len) break;
        memcpy(s_msg + d->payload_offset, d->data_ptr, d->data_len);
        if (d->payload_offset + d->data_len == d->payload_len) {
            s_msg[d->payload_len] = '\0';
            handle_message(s_msg);
            free(s_msg);
            s_msg = NULL;
        }
        break;
    default:
        break;
    }
}

// Send a service call (malloc'd msg, freed here) and wait for its result.
static esp_err_t call(int i, char *(*build)(int id, const ha_entity_t *cfg, void *arg), void *arg)
{
    if (i < 0 || i >= s_count) return ESP_ERR_INVALID_ARG;
    xSemaphoreTake(s_call_mx, portMAX_DELAY);
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (s_state != ST_READY) {
        xSemaphoreGive(s_lock);
        xSemaphoreGive(s_call_mx);
        return ESP_ERR_INVALID_STATE;
    }
    const int id = s_next_id++;
    char *msg = build(id, &s_entities[i], arg);
    if (msg) {
        s_call.id = id;
        xSemaphoreTake(s_call_done, 0);   // clear a stale give
    }
    xSemaphoreGive(s_lock);
    if (!msg) {
        xSemaphoreGive(s_call_mx);
        return ESP_ERR_NOT_SUPPORTED;
    }

    esp_err_t err = ESP_OK;
    if (esp_websocket_client_send_text(s_client, msg, strlen(msg), pdMS_TO_TICKS(SEND_TIMEOUT_MS)) < 0) {
        err = ESP_FAIL;
    } else if (xSemaphoreTake(s_call_done, pdMS_TO_TICKS(CALL_TIMEOUT_MS)) != pdTRUE) {
        err = ESP_ERR_TIMEOUT;
    }
    free(msg);

    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (err != ESP_OK) {
        s_call.id = 0;
    } else if (!s_call.success) {
        err = ESP_FAIL;
    }
    char why[sizeof(s_call.error)];
    snprintf(why, sizeof(why), "%s", s_call.error);
    xSemaphoreGive(s_lock);
    xSemaphoreGive(s_call_mx);

    if (err == ESP_OK) ESP_LOGI(TAG, "Service call for %s done", s_entities[i].id);
    else ESP_LOGW(TAG, "Service call for %s: %s%s%s", s_entities[i].id, esp_err_to_name(err),
                  why[0] && err == ESP_FAIL ? ", " : "", err == ESP_FAIL ? why : "");
    return err;
}

static char *build_on(int id, const ha_entity_t *cfg, void *arg)
{
    return ha_core_toggle_msg(id, cfg, *(bool *)arg);
}

static char *build_value(int id, const ha_entity_t *cfg, void *arg)
{
    return ha_core_value_msg(id, cfg, *(float *)arg);
}

esp_err_t ha_set_on(int i, bool on)
{
    return call(i, build_on, &on);
}

static char *build_flip(int id, const ha_entity_t *cfg, void *arg)
{
    return ha_core_flip_msg(id, cfg);
}

esp_err_t ha_toggle(int i)
{
    if (i < 0 || i >= s_count) return ESP_ERR_INVALID_ARG;
    if (!ha_type_switchable(s_entities[i].type)) return ESP_ERR_NOT_SUPPORTED;
    if (!ha_connected() || !s_cmds) return ESP_ERR_INVALID_STATE;

    // Show the flipped state right away; the worker sends <domain>.toggle, so HA decides
    // from its own state even if our cache is behind.
    xSemaphoreTake(s_lock, portMAX_DELAY);
    ha_entity_t *e = &s_entities[i];
    s_expect[i] = !e->on;
    s_deadline_us[i] = esp_timer_get_time() + PENDING_US;
    e->pending = true;
    bump_generation();
    show_locked(i);
    xSemaphoreGive(s_lock);

    const int item = CMD(i, OP_TOGGLE);
    if (xQueueSend(s_cmds, &item, 0) != pdTRUE) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
        settle_locked(i);
        xSemaphoreGive(s_lock);
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

static char *build_light(int id, const ha_entity_t *cfg, void *arg)
{
    return ha_core_light_msg(id, cfg, arg);
}

esp_err_t ha_light_set(int i, const ha_light_cmd_t *cmd)
{
    if (i < 0 || i >= s_count || !cmd) return ESP_ERR_INVALID_ARG;
    if (s_entities[i].type != HA_LIGHT || !cmd->set) return ESP_ERR_NOT_SUPPORTED;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (s_state != ST_READY) {
        xSemaphoreGive(s_lock);
        return ESP_ERR_INVALID_STATE;
    }
    ha_light_cmd_t *w = &s_light_want[i];
    if (!s_light_queued[i]) memset(w, 0, sizeof(*w));
    // Merge: newer values win, fields set earlier and not yet sent stay.
    w->set |= cmd->set;
    if (cmd->set & HA_LIGHT_SET_BRIGHTNESS) w->brightness_pct = cmd->brightness_pct;
    if (cmd->set & HA_LIGHT_SET_KELVIN) {
        w->kelvin = cmd->kelvin;
        w->set &= ~HA_LIGHT_SET_HS;          // white and color exclude each other
    }
    if (cmd->set & HA_LIGHT_SET_HS) {
        w->hue = cmd->hue;
        w->sat = cmd->sat;
        w->set &= ~HA_LIGHT_SET_KELVIN;
    }
    esp_err_t err = ESP_OK;
    if (!s_light_queued[i]) {
        const int item = CMD(i, OP_LIGHT);
        if (xQueueSend(s_cmds, &item, 0) == pdTRUE) {
            s_light_queued[i] = true;
            if (!s_light_status[i].busy) bump_generation();
            s_light_status[i].busy = true;
        } else {
            err = ESP_ERR_NO_MEM;
        }
    }
    xSemaphoreGive(s_lock);
    return err;
}

bool ha_light_busy(int i)
{
    return ha_light_status(i).busy;
}

ha_light_status_t ha_light_status(int i)
{
    if (i < 0 || i >= s_count) return (ha_light_status_t){0};
    xSemaphoreTake(s_lock, portMAX_DELAY);
    ha_light_status_t status = s_light_status[i];
    xSemaphoreGive(s_lock);
    return status;
}

// Sends queued commands one at a time, and ends toggles whose new state never arrived.
static void cmd_task(void *arg)
{
    for (;;) {
        int item;
        if (xQueueReceive(s_cmds, &item, pdMS_TO_TICKS(250)) == pdTRUE) {
            const int i = item / 2;
            if (item % 2 == OP_TOGGLE) {
                if (call(i, build_flip, NULL) != ESP_OK) {
                    xSemaphoreTake(s_lock, portMAX_DELAY);
                    settle_locked(i);   // show the real state again
                    xSemaphoreGive(s_lock);
                }
            } else {
                // Space light sends (a Zigbee bulb chokes on a flood while a slider moves);
                // values arriving meanwhile merge into this send.
                static int64_t last_us;
                const int64_t wait_us = last_us + LIGHT_GAP_US - esp_timer_get_time();
                if (wait_us > 0) vTaskDelay(pdMS_TO_TICKS(wait_us / 1000) + 1);
                last_us = esp_timer_get_time();
                xSemaphoreTake(s_lock, portMAX_DELAY);
                ha_light_cmd_t cmd = s_light_want[i];   // the newest values
                s_light_queued[i] = false;
                xSemaphoreGive(s_lock);
                const esp_err_t err = call(i, build_light, &cmd);
                xSemaphoreTake(s_lock, portMAX_DELAY);
                ha_light_status_t *status = &s_light_status[i];
                const uint8_t before = status->failed;
                const uint8_t color = HA_LIGHT_SET_KELVIN | HA_LIGHT_SET_HS;
                const uint8_t replaced = cmd.set & color ? cmd.set | color : cmd.set;
                status->failed &= ~replaced;
                if (err != ESP_OK) status->failed |= cmd.set;
                status->busy = s_light_queued[i];
                if (!status->busy || status->failed != before) bump_generation();
                xSemaphoreGive(s_lock);
            }
        }
        const int64_t now = esp_timer_get_time();
        xSemaphoreTake(s_lock, portMAX_DELAY);
        for (int k = 0; k < s_count; k++) {
            if (s_entities[k].pending && now > s_deadline_us[k]) {
                ESP_LOGW(TAG, "%s: no new state from Home Assistant; showing its last state", s_entities[k].id);
                settle_locked(k);
            }
        }
        xSemaphoreGive(s_lock);
    }
}

esp_err_t ha_set_value(int i, float value)
{
    return call(i, build_value, &value);
}

static esp_err_t start_client(void)
{
    static char uri[192];
    if (!ha_core_ws_url(CONFIG_HA_URL, uri, sizeof(uri))) {
        ESP_LOGE(TAG, "Invalid CONFIG_HA_URL");
        return ESP_ERR_INVALID_ARG;
    }
    const esp_websocket_client_config_t cfg = {
        .uri = uri,
        .crt_bundle_attach = esp_crt_bundle_attach,   // used only for wss://
        .buffer_size = 2048,
        .task_stack = 6144,
        // Home Assistant sends a WebSocket Close frame during shutdown. The
        // SDK's default reconnect policy only covers transport failures.
        .enable_close_reconnect = true,
        .reconnect_timeout_ms = RECONNECT_MS,
        .network_timeout_ms = 10000,
        .ping_interval_sec = 15,
        .pingpong_timeout_sec = 45,
    };
    s_client = esp_websocket_client_init(&cfg);
    if (!s_client) return ESP_ERR_NO_MEM;

    esp_err_t err = esp_websocket_register_events(s_client, WEBSOCKET_EVENT_ANY, on_ws_event, NULL);
    // Keep the worker available for retries if the WebSocket client fails to start.
    if (err == ESP_OK && !s_worker && xTaskCreate(cmd_task, "ha_cmd", 4096, NULL, 4, &s_worker) != pdPASS) {
        err = ESP_ERR_NO_MEM;
    }
    if (err == ESP_OK) err = esp_websocket_client_start(s_client);
    if (err != ESP_OK) {
        esp_websocket_client_destroy(s_client);
        s_client = NULL;
        return err;
    }
    ESP_LOGI(TAG, "Connecting to %s", uri);
    return ESP_OK;
}

static void start_task(void *arg)
{
    // Wait for the first Wi-Fi connection; after that the client reconnects on its own.
    for (;;) {
        wifi_wait_connected();
        const esp_err_t err = start_client();
        if (err == ESP_OK) break;
        ESP_LOGE(TAG, "Home Assistant startup failed: %s", esp_err_to_name(err));
        if (err == ESP_ERR_INVALID_ARG) {
            xSemaphoreTake(s_lock, portMAX_DELAY);
            s_started = false;
            xSemaphoreGive(s_lock);
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(RECONNECT_MS));
    }
    vTaskDelete(NULL);
}

esp_err_t ha_start(void)
{
    if (!ha_configured() || s_count == 0) return ESP_OK;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (!s_started) s_started = xTaskCreate(start_task, "ha_start", 3072, NULL, 4, NULL) == pdPASS;
    const esp_err_t err = s_started ? ESP_OK : ESP_ERR_NO_MEM;
    xSemaphoreGive(s_lock);
    return err;
}

void ha_set_change_callback(void (*cb)(void *arg), void *arg)
{
    s_change_arg = arg;
    s_change_cb = cb;
}

esp_err_t ha_network_set(bool online)
{
    if (!ha_configured() || !s_count) return ESP_OK;
    if (online) {
        if (s_client) return ESP_OK;
        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_paused = false;
        xSemaphoreGive(s_lock);
        return start_client();
    }
    if (!s_client) return ESP_OK;
    // Reject new sends, wake any pending call and wait for its bounded
    // send to leave the client. No application lock held during shutdown.
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_paused = true;
    set_state_locked(ST_DISCONNECTED);
    fail_call_locked("network offline");
    xSemaphoreGive(s_lock);
    xSemaphoreTake(s_call_mx, portMAX_DELAY);
    xSemaphoreGive(s_call_mx);
    esp_err_t err = esp_websocket_client_destroy(s_client);
    if (err == ESP_OK) {
        s_client = NULL;
        free(s_msg);
        s_msg = NULL;
        ESP_LOGI(TAG, "Suspended while Wi-Fi is offline");
    }
    return err;
}
