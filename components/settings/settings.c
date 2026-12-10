#include "settings.h"

#include <inttypes.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"
#include "nvs_flash.h"

static const char *TAG = "settings";
static const char *NAMESPACE = "settings";

#define WORKER_STACK 3072
#define WORKER_PRIORITY 1

static const settings_def_t *s_defs;
static size_t s_count;
static int32_t s_value[SETTINGS_MAX];
static settings_debounce_t s_deb[SETTINGS_MAX];
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static TaskHandle_t s_worker;   // NULL when storage is unavailable: no writes

static esp_err_t write_value(const char *key, int32_t value)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(NAMESPACE, NVS_READWRITE, &h);
    if (err != ESP_OK) return err;
    err = nvs_set_i32(h, key, value);
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    return err;
}

static void worker(void *arg)
{
    (void)arg;
    for (;;) {
        // Sleep until the earliest pending write is due, or until settings_set wakes us.
        int64_t wait = -1;
        const int64_t now = esp_timer_get_time();
        taskENTER_CRITICAL(&s_lock);
        for (size_t i = 0; i < s_count; i++) {
            const int64_t w = settings_debounce_wait_us(&s_deb[i], now);
            if (w >= 0 && (wait < 0 || w < wait)) wait = w;
        }
        taskEXIT_CRITICAL(&s_lock);
        if (wait != 0) {
            const TickType_t ticks = wait < 0 ? portMAX_DELAY : pdMS_TO_TICKS((wait + 999) / 1000) + 1;
            ulTaskNotifyTake(pdTRUE, ticks);
            continue;
        }
        for (size_t i = 0; i < s_count; i++) {
            int32_t value;
            taskENTER_CRITICAL(&s_lock);
            const bool due = settings_debounce_take(&s_deb[i], esp_timer_get_time(), &value);
            taskEXIT_CRITICAL(&s_lock);
            if (!due) continue;
            const esp_err_t err = write_value(s_defs[i].key, value);   // flash write, outside the lock
            taskENTER_CRITICAL(&s_lock);
            settings_debounce_done(&s_deb[i], value, err == ESP_OK);
            taskEXIT_CRITICAL(&s_lock);
            if (err == ESP_OK) ESP_LOGI(TAG, "Saved %s = %" PRId32, s_defs[i].key, value);
            else ESP_LOGW(TAG, "Could not save %s: %s", s_defs[i].key, esp_err_to_name(err));
        }
    }
}

esp_err_t settings_init(const settings_def_t *defs, size_t count)
{
    if (s_defs) return ESP_ERR_INVALID_STATE;
    if (!defs || count == 0 || count > SETTINGS_MAX) return ESP_ERR_INVALID_ARG;
    s_defs = defs;
    s_count = count;
    for (size_t i = 0; i < count; i++) {
        s_value[i] = defs[i].def;
        settings_debounce_init(&s_deb[i], defs[i].def, false);
    }

    esp_err_t err = nvs_flash_init();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "NVS unavailable (%s): using defaults, changes won't be saved", esp_err_to_name(err));
        return err;
    }
    nvs_handle_t h;
    err = nvs_open(NAMESPACE, NVS_READONLY, &h);
    const bool empty = err == ESP_ERR_NVS_NOT_FOUND;   // namespace not created yet: nothing saved
    if (err != ESP_OK && !empty) {
        ESP_LOGW(TAG, "Could not open settings (%s): using defaults", esp_err_to_name(err));
    }
    for (size_t i = 0; i < count; i++) {
        int32_t stored = 0;
        esp_err_t r = empty ? ESP_ERR_NVS_NOT_FOUND : err;
        if (err == ESP_OK) r = nvs_get_i32(h, defs[i].key, &stored);
        const bool found = r == ESP_OK;
        s_value[i] = settings_restore(&defs[i], found, stored);
        if (found && s_value[i] != stored) {
            ESP_LOGW(TAG, "Saved %s = %" PRId32 " is outside %" PRId32 "..%" PRId32 ": using %" PRId32,
                     defs[i].key, stored, defs[i].min, defs[i].max, s_value[i]);
        } else if (r != ESP_OK && r != ESP_ERR_NVS_NOT_FOUND && err == ESP_OK) {
            ESP_LOGW(TAG, "Could not read %s (%s): using %" PRId32, defs[i].key, esp_err_to_name(r), s_value[i]);
        }
        // Missing: flash holds nothing, which restores to the default, so the default counts as
        // persisted. Invalid or unreadable: unknown, so the next change is written.
        const bool known = r == ESP_ERR_NVS_NOT_FOUND || (found && s_value[i] == stored);
        settings_debounce_init(&s_deb[i], s_value[i], known);
        if (found && s_value[i] == stored) ESP_LOGI(TAG, "Restored %s = %" PRId32, defs[i].key, stored);
    }
    if (err == ESP_OK) nvs_close(h);

    if (xTaskCreate(worker, "settings", WORKER_STACK, NULL, WORKER_PRIORITY, &s_worker) != pdPASS) {
        s_worker = NULL;
        ESP_LOGW(TAG, "No memory for the settings task: changes won't be saved");
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

int32_t settings_get(size_t id)
{
    if (!s_defs || id >= s_count) return 0;
    taskENTER_CRITICAL(&s_lock);
    const int32_t v = s_value[id];
    taskEXIT_CRITICAL(&s_lock);
    return v;
}

esp_err_t settings_set(size_t id, int32_t value)
{
    if (!s_defs || id >= s_count || !settings_in_range(&s_defs[id], value)) return ESP_ERR_INVALID_ARG;
    taskENTER_CRITICAL(&s_lock);
    s_value[id] = value;
    if (s_worker) settings_debounce_note(&s_deb[id], value, esp_timer_get_time(), SETTINGS_DEBOUNCE_MS * 1000LL);
    taskEXIT_CRITICAL(&s_lock);
    if (s_worker) xTaskNotifyGive(s_worker);
    return ESP_OK;
}
