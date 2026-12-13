#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "cJSON.h"
#include "esp_crt_bundle.h"
#include "esp_timer.h"
#include "esp_websocket_client.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "homeassistant.h"
#include "wifi.h"

const char test_entities[] __asm__("_binary_ha_entities_example_json_start") =
    "{\"entities\":[{\"id\":\"switch.test\",\"type\":\"switch\"}]}";

static TaskHandle_t startup;
static int64_t now_ms;

struct test_semaphore {
    bool available;
};
static struct test_semaphore semaphores[3];
static unsigned semaphore_count;

struct esp_websocket_client {
    esp_websocket_client_config_t config;
    esp_event_handler_t handler;
    void *handler_arg;
    bool running;
    bool connected;
    int64_t next_attempt_ms;
    unsigned attempts;
    unsigned auths;
    unsigned subscriptions;
    int call_id;
};
static struct esp_websocket_client ws;
static bool clean_close;
static bool disconnect_during_call;

static void event(esp_websocket_event_id_t id, const char *json)
{
    const int len = json ? (int)strlen(json) : 0;
    esp_websocket_event_data_t data = {
        .client = &ws, .op_code = 1, .data_ptr = json, .data_len = len, .payload_len = len,
    };
    ws.handler(ws.handler_arg, "WEBSOCKET_EVENTS", id, &data);
}

// Model the managed client's separate clean CLOSE and transport-error paths.
// On either retrying path the SDK closes the old transport before waiting.
static void disconnect(bool clean)
{
    ws.connected = false;
    ws.running = clean ? ws.config.enable_close_reconnect : !ws.config.disable_auto_reconnect;
    ws.next_attempt_ms = now_ms + ws.config.reconnect_timeout_ms;
    if (!clean) event(WEBSOCKET_EVENT_ERROR, NULL);
    event(clean ? WEBSOCKET_EVENT_CLOSED : WEBSOCKET_EVENT_DISCONNECTED, NULL);
    if (!ws.running) event(WEBSOCKET_EVENT_FINISH, NULL);
}

static void attempt(bool server_up, bool entity_on)
{
    if (!ws.running || now_ms < ws.next_attempt_ms) return;
    ws.attempts++;
    if (!server_up) {
        // A refused connection or an HTTP upgrade failure takes this same path.
        disconnect(false);
        return;
    }
    ws.connected = true;
    event(WEBSOCKET_EVENT_CONNECTED, NULL);
    event(WEBSOCKET_EVENT_DATA, "{\"type\":\"auth_required\"}");
    event(WEBSOCKET_EVENT_DATA, "{\"type\":\"auth_ok\"}");
    event(WEBSOCKET_EVENT_DATA, entity_on
          ? "{\"id\":1,\"type\":\"event\",\"event\":{\"a\":{\"switch.test\":{\"s\":\"on\"}}}}"
          : "{\"id\":1,\"type\":\"event\",\"event\":{\"a\":{\"switch.test\":{\"s\":\"off\"}}}}");
    assert(!ha_connected());
    event(WEBSOCKET_EVENT_DATA, "{\"id\":1,\"type\":\"result\",\"success\":true}");
}

esp_websocket_client_handle_t esp_websocket_client_init(const esp_websocket_client_config_t *config)
{
    assert(ws.config.uri == NULL);
    assert(strcmp(config->uri, "ws://ha.test/api/websocket") == 0);
    ws.config = *config;
    return &ws;
}

esp_err_t esp_websocket_register_events(esp_websocket_client_handle_t client,
                                       esp_websocket_event_id_t id,
                                       esp_event_handler_t handler, void *arg)
{
    assert(id == WEBSOCKET_EVENT_ANY);
    client->handler = handler;
    client->handler_arg = arg;
    return ESP_OK;
}

esp_err_t esp_websocket_client_start(esp_websocket_client_handle_t client)
{
    client->running = true;
    return ESP_OK;
}

esp_err_t esp_websocket_client_destroy(esp_websocket_client_handle_t client)
{
    assert(client == &ws && !ha_connected());
    ws = (struct esp_websocket_client){0};
    return ESP_OK;
}

int esp_websocket_client_send_text(esp_websocket_client_handle_t client,
                                  const char *text, int len, TickType_t ticks)
{
    assert(client->connected && ticks > 0 && ticks < portMAX_DELAY);
    cJSON *msg = cJSON_Parse(text);
    assert(msg);
    const char *type = cJSON_GetStringValue(cJSON_GetObjectItem(msg, "type"));
    assert(type);
    if (strcmp(type, "auth") == 0) {
        assert(strcmp(cJSON_GetStringValue(cJSON_GetObjectItem(msg, "access_token")), "test-token") == 0);
        client->auths++;
    } else if (strcmp(type, "subscribe_entities") == 0) {
        assert(client->auths == client->subscriptions + 1);
        const cJSON *ids = cJSON_GetObjectItem(msg, "entity_ids");
        assert(strcmp(cJSON_GetStringValue(cJSON_GetArrayItem(ids, 0)), "switch.test") == 0);
        assert(cJSON_GetNumberValue(cJSON_GetObjectItem(msg, "id")) == 1);
        client->subscriptions++;
    } else {
        assert(strcmp(type, "call_service") == 0);
        assert(client->call_id == 0);
        client->call_id = (int)cJSON_GetNumberValue(cJSON_GetObjectItem(msg, "id"));
        assert(client->call_id > 1);
    }
    cJSON_Delete(msg);
    return len;
}

static SemaphoreHandle_t new_semaphore(bool available)
{
    assert(semaphore_count < sizeof(semaphores) / sizeof(semaphores[0]));
    SemaphoreHandle_t sem = &semaphores[semaphore_count++];
    sem->available = available;
    return sem;
}

SemaphoreHandle_t xSemaphoreCreateMutex(void) { return new_semaphore(true); }
SemaphoreHandle_t xSemaphoreCreateBinary(void) { return new_semaphore(false); }

BaseType_t xSemaphoreTake(SemaphoreHandle_t sem, TickType_t ticks)
{
    if (ticks != 0 && ticks != portMAX_DELAY && ws.call_id) {
        const int id = ws.call_id;
        ws.call_id = 0;
        if (disconnect_during_call) {
            disconnect(clean_close);
        } else {
            char result[80];
            snprintf(result, sizeof(result), "{\"id\":%d,\"type\":\"result\",\"success\":true}", id);
            event(WEBSOCKET_EVENT_DATA, result);
        }
    }
    assert(sem->available || ticks != portMAX_DELAY);
    const bool available = sem->available;
    sem->available = false;
    return available;
}

void xSemaphoreGive(SemaphoreHandle_t sem)
{
    assert(!sem->available);
    sem->available = true;
}

BaseType_t xTaskCreate(TaskHandle_t fn, const char *name, unsigned stack, void *arg,
                       unsigned priority, TaskHandle_t *handle)
{
    if (handle) *handle = fn;
    else startup = fn;
    return pdPASS;
}

void vTaskDelay(TickType_t ticks) { now_ms += ticks; }
void vTaskDelete(TaskHandle_t task) {}
void wifi_wait_connected(void) { if (!now_ms) now_ms = 500; }
int64_t esp_timer_get_time(void) { return now_ms * 1000; }
esp_err_t esp_crt_bundle_attach(void *conf) { return ESP_OK; }
const char *esp_err_to_name(esp_err_t err) { return "test error"; }

QueueHandle_t xQueueCreate(unsigned length, unsigned item_size) { return &ws; }
BaseType_t xQueueSend(QueueHandle_t queue, const void *item, TickType_t ticks) { return 0; }
BaseType_t xQueueReceive(QueueHandle_t queue, void *item, TickType_t ticks) { return 0; }

int main(int argc, char **argv)
{
    assert(argc == 2);
    clean_close = strcmp(argv[1], "clean-close") == 0;
    assert(clean_close || strcmp(argv[1], "transport-loss") == 0);
    assert(ha_init() == ESP_OK);
    assert(ha_start() == ESP_OK && startup);
    startup(NULL);
    assert(now_ms > 0 && ws.config.reconnect_timeout_ms > 0);

    ha_entity_t entity;
    attempt(true, false);
    assert(ha_connected() && ws.auths == 1 && ws.subscriptions == 1);
    assert(ha_entity_get(0, &entity) && entity.valid && !entity.on);
    const uint32_t online_generation = ha_generation();

    disconnect_during_call = true;
    assert(ha_set_on(0, true) == ESP_FAIL);
    disconnect_during_call = false;
    assert(!ha_connected() && ha_generation() > online_generation);

    for (unsigned i = 0; i < 60; i++) {
        now_ms += ws.config.reconnect_timeout_ms;
        attempt(false, false);
        assert(!ha_connected());
        assert(ha_set_on(0, true) == ESP_ERR_INVALID_STATE);
    }
    const uint32_t offline_generation = ha_generation();
    now_ms += ws.config.reconnect_timeout_ms;
    attempt(true, true);
    if (!ha_connected()) {
        fprintf(stderr, "%s: still offline after server recovery (%u connection attempts)\n",
                argv[1], ws.attempts);
        return 1;
    }
    assert(ws.attempts == 62 && ws.auths == 2 && ws.subscriptions == 2);
    assert(ha_generation() > offline_generation);
    assert(ha_entity_get(0, &entity) && entity.valid && entity.on);
    assert(ha_set_on(0, false) == ESP_OK);
    assert(ha_network_set(false) == ESP_OK && !ha_connected() && !ws.running);
    assert(ha_network_set(false) == ESP_OK);
    assert(ha_set_on(0, true) == ESP_ERR_INVALID_STATE);
    assert(ha_network_set(true) == ESP_OK && ws.running);
    assert(ha_network_set(true) == ESP_OK);
    attempt(true, false);
    assert(ha_connected() && ws.subscriptions == 1);
    assert(ha_entity_get(0, &entity) && entity.valid && !entity.on);
    printf("HA reconnect (%s): passed after 60 failed retries\n", argv[1]);
}
