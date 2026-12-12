#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include "board.h"
#include "wifi.h"
#include "esp_check.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/event_groups.h"
#include "mdns.h"
#include "nvs_flash.h"

static const char *TAG = "wifi";

#define RETRY_MIN_MS 1000
#define RETRY_MAX_MS 60000
#define FAILS_BEFORE_ROTATE 3
#define MAX_AVOID 4
#define MAX_SCAN 16

#define STA_STARTED      (1U << 0)
#define STARTUP_COMPLETE (1U << 1)
#define STA_DISCONNECTED (1U << 2)

#define MAC_FMT "%02x:%02x:%02x:%02x:%02x:%02x"
#define MAC_ARGS(m) (m)[0], (m)[1], (m)[2], (m)[3], (m)[4], (m)[5]

typedef struct {
    uint8_t bssid[MAX_AVOID][6];
    size_t count;
} avoid_list_t;

// The event loop publishes network state and failures. Copy what the worker
// needs under the lock, then release it before scans, logging, or driver calls.
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static esp_ip4_addr_t s_ip;
static void (*s_changed)(void);
static EventGroupHandle_t s_status;
#define HAS_IP BIT0

void wifi_wait_connected(void)
{
    xEventGroupWaitBits(s_status, HAS_IP, pdFALSE, pdTRUE, portMAX_DELAY);
}

void wifi_set_change_callback(void (*callback)(void))
{
    s_changed = callback;
}
static bool s_associated;
static uint32_t s_disconnects;
static uint32_t s_retry_ms = RETRY_MIN_MS;
static avoid_list_t s_avoid;
static uint8_t s_last_fail[6];
static int s_fail_streak;
static bool s_rotate;

static TaskHandle_t s_reconnect_task;

static bool avoided(const avoid_list_t *avoid, const uint8_t *bssid)
{
    for (size_t i = 0; i < avoid->count; i++) {
        if (memcmp(avoid->bssid[i], bssid, sizeof(avoid->bssid[i])) == 0) return true;
    }
    return false;
}

static esp_err_t pick_other_ap(const avoid_list_t *avoid, bool *any_ap)
{
    wifi_config_t cfg;
    ESP_RETURN_ON_ERROR(esp_wifi_get_config(WIFI_IF_STA, &cfg), TAG, "Read station configuration");

    // Station config permits a full-width SSID. The scan filter needs a C string.
    uint8_t ssid[sizeof(cfg.sta.ssid) + 1] = { 0 };
    memcpy(ssid, cfg.sta.ssid, sizeof(cfg.sta.ssid));
    const wifi_scan_config_t scan = { .ssid = ssid, .max_scan_ap_num = MAX_SCAN };
    ESP_RETURN_ON_ERROR(esp_wifi_scan_start(&scan, true), TAG, "AP scan failed");

    static wifi_ap_record_t aps[MAX_SCAN];
    uint16_t n = MAX_SCAN;
    const esp_err_t err = esp_wifi_scan_get_ap_records(&n, aps);
    if (err != ESP_OK) {
        ESP_ERROR_CHECK_WITHOUT_ABORT(esp_wifi_clear_ap_list());
        ESP_LOGW(TAG, "Could not read AP scan results: %s", esp_err_to_name(err));
        return err;
    }

    // ESP-IDF returns the scan results in descending RSSI order.
    const wifi_ap_record_t *best = NULL;
    for (size_t i = 0; i < n; i++) {
        if (!avoided(avoid, aps[i].bssid)) {
            best = &aps[i];
            break;
        }
    }
    if (best) {
        memcpy(cfg.sta.bssid, best->bssid, sizeof(cfg.sta.bssid));
        cfg.sta.bssid_set = true;
        cfg.sta.channel = best->primary;
        cfg.sta.scan_method = WIFI_FAST_SCAN; // BSSID is fixed; start on its known channel
    } else {
        cfg.sta.bssid_set = false;
        cfg.sta.channel = 0;
        cfg.sta.scan_method = WIFI_ALL_CHANNEL_SCAN;
    }

    ESP_RETURN_ON_ERROR(esp_wifi_set_config(WIFI_IF_STA, &cfg), TAG, "Apply AP selection");
    *any_ap = best == NULL;
    if (best) {
        ESP_LOGI(TAG, "Trying AP " MAC_FMT " on channel %d (RSSI %d dBm)",
                 MAC_ARGS(best->bssid), best->primary, best->rssi);
    } else {
        ESP_LOGW(TAG, "No other AP found (%u seen); trying any AP again", (unsigned)n);
    }
    return ESP_OK;
}

// Both the station event and successful startup are required before connecting.
// The worker owns retry timing, so retries do not depend on the timer command queue.
static void reconnect_task(void *arg)
{
    const uint32_t start_flags = STA_STARTED | STARTUP_COMPLETE;
    uint32_t started = 0;
    while (started != start_flags) {
        uint32_t signals;
        xTaskNotifyWait(0, UINT32_MAX, &signals, portMAX_DELAY);
        started |= signals & start_flags;
    }

    for (;;) {
        taskENTER_CRITICAL(&s_lock);
        const uint32_t disconnects = s_disconnects;
        const bool associated = s_associated;
        const bool rotate = s_rotate && !associated;
        const avoid_list_t avoid = s_avoid;
        if (rotate) s_rotate = false;
        taskEXIT_CRITICAL(&s_lock);

        if (rotate) {
            bool any_ap = false;
            const esp_err_t err = pick_other_ap(&avoid, &any_ap);
            taskENTER_CRITICAL(&s_lock);
            if (err != ESP_OK && !s_associated) s_rotate = true;
            if (err == ESP_OK && any_ap && s_disconnects == disconnects) s_avoid.count = 0;
            taskEXIT_CRITICAL(&s_lock);
        }

        const esp_err_t err = associated ? ESP_OK : esp_wifi_connect();
        if (err == ESP_OK) {
            // Ignore a notification left over from a failed attempt that already
            // advanced the backoff. The counter also catches an immediate event.
            for (;;) {
                taskENTER_CRITICAL(&s_lock);
                const bool disconnected = s_disconnects != disconnects;
                taskEXIT_CRITICAL(&s_lock);
                if (disconnected) break;
                xTaskNotifyWait(0, UINT32_MAX, NULL, portMAX_DELAY);
            }
        } else {
            ESP_LOGW(TAG, "Connection request failed: %s", esp_err_to_name(err));
        }

        taskENTER_CRITICAL(&s_lock);
        const uint32_t retry_ms = s_retry_ms;
        s_retry_ms = retry_ms < RETRY_MAX_MS / 2 ? retry_ms * 2 : RETRY_MAX_MS;
        taskEXIT_CRITICAL(&s_lock);
        ESP_LOGI(TAG, "Retrying in %" PRIu32 " ms", retry_ms);
        vTaskDelay(pdMS_TO_TICKS(retry_ms));
    }
}

// Called with s_lock held. Repeated failures on one AP trigger a new scan.
static void note_failure(const uint8_t *bssid)
{
    if (memcmp(bssid, s_last_fail, sizeof(s_last_fail)) == 0) {
        s_fail_streak++;
    } else {
        memcpy(s_last_fail, bssid, sizeof(s_last_fail));
        s_fail_streak = 1;
    }
    if (s_fail_streak >= FAILS_BEFORE_ROTATE) {
        if (!avoided(&s_avoid, bssid)) {
            if (s_avoid.count == MAX_AVOID) s_avoid.count = 0;
            memcpy(s_avoid.bssid[s_avoid.count++], bssid, sizeof(s_last_fail));
        }
        s_fail_streak = 0;
        s_rotate = true;
    }
}

static void on_wifi_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (id == WIFI_EVENT_STA_START) {
        xTaskNotify(s_reconnect_task, STA_STARTED, eSetBits);
    } else if (id == WIFI_EVENT_STA_CONNECTED) {
        taskENTER_CRITICAL(&s_lock);
        s_associated = true;
        taskEXIT_CRITICAL(&s_lock);
    } else if (id == WIFI_EVENT_STA_DISCONNECTED) {
        const wifi_event_sta_disconnected_t *d = data;
        taskENTER_CRITICAL(&s_lock);
        s_associated = false;
        s_ip.addr = 0;
        s_disconnects++;
        note_failure(d->bssid);
        taskEXIT_CRITICAL(&s_lock);
        xEventGroupClearBits(s_status, HAS_IP);
        if (s_changed) s_changed();
        ESP_LOGW(TAG, "Disconnected (reason %d, AP " MAC_FMT ", RSSI %d dBm)",
                 d->reason, MAC_ARGS(d->bssid), d->rssi);
        xTaskNotify(s_reconnect_task, STA_DISCONNECTED, eSetBits);
    }
}

static void on_ip_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (id != IP_EVENT_STA_GOT_IP && id != IP_EVENT_STA_LOST_IP) return;
    const ip_event_got_ip_t *event = data;
    if (!event || event->esp_netif != arg) return;

    taskENTER_CRITICAL(&s_lock);
    if (id == IP_EVENT_STA_GOT_IP) {
        if (!s_associated) {
            taskEXIT_CRITICAL(&s_lock);
            return;
        }
        s_ip = event->ip_info.ip;
        s_retry_ms = RETRY_MIN_MS;
        s_fail_streak = 0;
        s_avoid.count = 0;
        s_rotate = false;
    } else {
        s_ip.addr = 0;
    }
    taskEXIT_CRITICAL(&s_lock);

    if (id == IP_EVENT_STA_GOT_IP) xEventGroupSetBits(s_status, HAS_IP);
    else xEventGroupClearBits(s_status, HAS_IP);
    if (s_changed) s_changed();
    if (id == IP_EVENT_STA_LOST_IP) {
        ESP_LOGW(TAG, "Station lost its IPv4 address");
    } else {
        wifi_ap_record_t ap;
        if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
            ESP_LOGI(TAG, "Connected: IP " IPSTR ", AP " MAC_FMT " channel %d, RSSI %d dBm",
                     IP2STR(&event->ip_info.ip), MAC_ARGS(ap.bssid), ap.primary, ap.rssi);
        } else {
            ESP_LOGI(TAG, "Connected: IP " IPSTR, IP2STR(&event->ip_info.ip));
        }
    }
}

static void start_mdns(void)
{
    esp_err_t err = mdns_init();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "mDNS init failed: %s", esp_err_to_name(err));
        return;
    }
    err = mdns_hostname_set(CONFIG_WIFI_HOSTNAME);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "mDNS hostname setup failed: %s", esp_err_to_name(err));
        mdns_free();
        return;
    }
    ESP_LOGI(TAG, "mDNS hostname: http://%s.local/", CONFIG_WIFI_HOSTNAME);

    err = mdns_instance_name_set(CONFIG_WIFI_HOSTNAME);
    if (err != ESP_OK) ESP_LOGW(TAG, "mDNS instance name setup failed: %s", esp_err_to_name(err));

    err = mdns_service_add(NULL, "_http", "_tcp", 80, NULL, 0);
    if (err != ESP_OK) ESP_LOGW(TAG, "mDNS HTTP service setup failed: %s", esp_err_to_name(err));
}

esp_err_t wifi_start(void)
{
    if (s_reconnect_task) return ESP_OK;

    static const char ssid[] = CONFIG_WIFI_SSID;
    static const char password[] = CONFIG_WIFI_PASSWORD;
    wifi_config_t cfg = {
        .sta = {
            .threshold.rssi = -127,
            .threshold.authmode = WIFI_AUTH_WPA2_PSK,
            .scan_method = WIFI_ALL_CHANNEL_SCAN,
            .sort_method = WIFI_CONNECT_AP_BY_SIGNAL,
            .pmf_cfg = { .capable = true, .required = false },
        },
    };
    if (sizeof(ssid) == 1) {
        ESP_LOGW(TAG, "No SSID configured; running without Wi-Fi. "
                      "Create secrets.defaults at the repo root (see secrets.defaults.example) and rebuild.");
        return ESP_ERR_NOT_FOUND;
    }
    ESP_RETURN_ON_FALSE(sizeof(ssid) - 1 <= sizeof(cfg.sta.ssid) &&
                        sizeof(password) - 1 <= sizeof(cfg.sta.password),
                        ESP_ERR_INVALID_ARG, TAG, "Wi-Fi credential length exceeds the station limits");
    memcpy(cfg.sta.ssid, ssid, sizeof(ssid) - 1);
    memcpy(cfg.sta.password, password, sizeof(password) - 1);

    ESP_RETURN_ON_ERROR(nvs_flash_init(), TAG, "NVS initialization failed");
    ESP_RETURN_ON_ERROR(esp_netif_init(), TAG, "Network stack initialization failed");
    esp_err_t ret = esp_event_loop_create_default();
    const bool owns_event_loop = ret == ESP_OK;
    if (!owns_event_loop && ret != ESP_ERR_INVALID_STATE) return ret;

    ESP_GOTO_ON_ERROR(board_radio_init(), delete_loop, TAG, "Configure board antenna");
    const wifi_init_config_t init_cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_GOTO_ON_ERROR(esp_wifi_init(&init_cfg), delete_loop, TAG, "Wi-Fi driver initialization failed");

    const esp_netif_config_t netif_cfg = ESP_NETIF_DEFAULT_WIFI_STA();
    esp_netif_t *netif = esp_netif_new(&netif_cfg);
    ESP_GOTO_ON_FALSE(netif, ESP_ERR_NO_MEM, deinit_wifi, TAG, "Could not allocate station netif");
    ESP_GOTO_ON_ERROR(esp_netif_attach_wifi_station(netif), destroy_netif, TAG, "Attach station netif");
    ESP_GOTO_ON_ERROR(esp_wifi_set_default_wifi_sta_handlers(), destroy_netif, TAG, "Set station handlers");
    ESP_GOTO_ON_ERROR(esp_netif_set_hostname(netif, CONFIG_WIFI_HOSTNAME), destroy_netif, TAG, "Set station hostname");

    ESP_GOTO_ON_ERROR(esp_wifi_set_storage(WIFI_STORAGE_RAM), destroy_netif, TAG, "Set station storage");
    ESP_GOTO_ON_ERROR(esp_wifi_set_mode(WIFI_MODE_STA), destroy_netif, TAG, "Set station mode");
    ESP_GOTO_ON_ERROR(esp_wifi_set_config(WIFI_IF_STA, &cfg), destroy_netif, TAG, "Set station configuration");

    if (!s_status) s_status = xEventGroupCreate();
    ESP_GOTO_ON_FALSE(s_status, ESP_ERR_NO_MEM, destroy_netif, TAG, "Could not create station status group");
    const BaseType_t created = xTaskCreate(reconnect_task, "wifi_reconnect", 4096, NULL, 5, &s_reconnect_task);
    ESP_GOTO_ON_FALSE(created == pdPASS, ESP_ERR_NO_MEM, destroy_netif, TAG, "Could not create reconnect task");

    esp_event_handler_instance_t wifi_handler, ip_handler;
    ESP_GOTO_ON_ERROR(esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID,
                                                          on_wifi_event, NULL, &wifi_handler),
                      delete_task, TAG, "Register Wi-Fi events");
    ESP_GOTO_ON_ERROR(esp_event_handler_instance_register(IP_EVENT, ESP_EVENT_ANY_ID,
                                                          on_ip_event, netif, &ip_handler),
                      unregister_wifi, TAG, "Register IP events");
    ESP_GOTO_ON_ERROR(esp_wifi_start(), unregister_ip, TAG, "Start station");
#if !CONFIG_WIFI_POWER_SAVE
    // Keep the radio awake so ARP, mDNS and HTTP requests get answered right away.
    ret = esp_wifi_set_ps(WIFI_PS_NONE);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Disable Wi-Fi power save: %s", esp_err_to_name(ret));
        ESP_ERROR_CHECK_WITHOUT_ABORT(esp_wifi_stop());
        goto unregister_ip;
    }
#endif

    start_mdns();
    xTaskNotify(s_reconnect_task, STARTUP_COMPLETE, eSetBits);
    ESP_LOGI(TAG, "Connecting to the configured Wi-Fi network");
    return ESP_OK;

unregister_ip:
    ESP_ERROR_CHECK_WITHOUT_ABORT(esp_event_handler_instance_unregister(IP_EVENT, ESP_EVENT_ANY_ID, ip_handler));
unregister_wifi:
    ESP_ERROR_CHECK_WITHOUT_ABORT(esp_event_handler_instance_unregister(WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_handler));
delete_task:
    vTaskDelete(s_reconnect_task);
    s_reconnect_task = NULL;
destroy_netif:
    esp_netif_destroy_default_wifi(netif);
deinit_wifi:
    ESP_ERROR_CHECK_WITHOUT_ABORT(esp_wifi_deinit());
delete_loop:
    if (owns_event_loop) ESP_ERROR_CHECK_WITHOUT_ABORT(esp_event_loop_delete_default());
    return ret;
}

static esp_ip4_addr_t ip_snapshot(void)
{
    taskENTER_CRITICAL(&s_lock);
    const esp_ip4_addr_t ip = s_ip;
    taskEXIT_CRITICAL(&s_lock);
    return ip;
}

bool wifi_is_connected(void)
{
    return ip_snapshot().addr != 0;
}

bool wifi_ip_copy(char out[WIFI_IP_STR_SIZE])
{
    const esp_ip4_addr_t ip = ip_snapshot();
    if (ip.addr == 0) {
        out[0] = '\0';
        return false;
    }
    snprintf(out, WIFI_IP_STR_SIZE, IPSTR, IP2STR(&ip));
    return true;
}

esp_err_t wifi_set_power_save(bool on)
{
    return esp_wifi_set_ps(on ? WIFI_PS_MIN_MODEM : WIFI_PS_NONE);
}
