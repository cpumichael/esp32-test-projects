#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include "board.h"
#include "wifi.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/timers.h"
#include "mdns.h"
#include "nvs_flash.h"

static const char *TAG = "wifi";

#define RETRY_MIN_MS 1000
#define RETRY_MAX_MS 60000   // a refusing AP sometimes lifts its block after a quiet spell
#define FAILS_BEFORE_ROTATE 3
#define MAX_AVOID 4
#define MAX_SCAN 16

static volatile bool s_connected;
static char s_ip[16];   // dotted IPv4 while connected, "" otherwise
static uint32_t s_retry_ms = RETRY_MIN_MS;
static TimerHandle_t s_retry_timer;
static TaskHandle_t s_reconnect_task;

// Access points that refused us FAILS_BEFORE_ROTATE times in a row. A mesh network has
// several; when one stops answering (reason 2, auth expired) another may still accept.
static uint8_t s_avoid[MAX_AVOID][6];
static int s_avoid_count;
static uint8_t s_last_fail[6];
static int s_fail_streak;
static volatile bool s_rotate;

#define MAC_FMT "%02x:%02x:%02x:%02x:%02x:%02x"
#define MAC_ARGS(m) (m)[0], (m)[1], (m)[2], (m)[3], (m)[4], (m)[5]

static bool avoided(const uint8_t *bssid)
{
    for (int i = 0; i < s_avoid_count; i++) {
        if (memcmp(s_avoid[i], bssid, 6) == 0) return true;
    }
    return false;
}

// Scan for the configured network and lock onto its strongest AP that isn't avoided.
// With none left, forget the avoid list and let the driver pick any AP again.
static void pick_other_ap(void)
{
    wifi_config_t cfg;
    if (esp_wifi_get_config(WIFI_IF_STA, &cfg) != ESP_OK) return;
    wifi_scan_config_t scan = { .ssid = cfg.sta.ssid, .show_hidden = false };
    esp_err_t err = esp_wifi_scan_start(&scan, true);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Scan failed: %s", esp_err_to_name(err));
        return;
    }
    static wifi_ap_record_t aps[MAX_SCAN];
    uint16_t n = MAX_SCAN;
    if (esp_wifi_scan_get_ap_records(&n, aps) != ESP_OK) n = 0;
    int best = -1;
    for (int i = 0; i < n; i++) {
        const bool skip = avoided(aps[i].bssid);
        ESP_LOGI(TAG, "  AP " MAC_FMT " channel %d, RSSI %d dBm%s", MAC_ARGS(aps[i].bssid), aps[i].primary,
                 aps[i].rssi, skip ? " (avoided)" : "");
        if (!skip && (best < 0 || aps[i].rssi > aps[best].rssi)) best = i;
    }
    if (best >= 0) {
        memcpy(cfg.sta.bssid, aps[best].bssid, 6);
        cfg.sta.bssid_set = true;
        ESP_LOGI(TAG, "Trying AP " MAC_FMT " instead", MAC_ARGS(cfg.sta.bssid));
    } else {
        cfg.sta.bssid_set = false;
        s_avoid_count = 0;
        ESP_LOGW(TAG, "No other AP found (%d seen); trying any AP again", n);
    }
    esp_wifi_set_config(WIFI_IF_STA, &cfg);
}

// Reconnects run here rather than in the timer callback, because a scan blocks.
static void reconnect_task(void *arg)
{
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        if (s_rotate) {
            s_rotate = false;
            pick_other_ap();
        }
        esp_wifi_connect();
    }
}

static void retry_cb(TimerHandle_t t)
{
    xTaskNotifyGive(s_reconnect_task);
}

static void note_failure(const uint8_t *bssid)
{
    if (memcmp(bssid, s_last_fail, 6) == 0) {
        s_fail_streak++;
    } else {
        memcpy(s_last_fail, bssid, 6);
        s_fail_streak = 1;
    }
    if (s_fail_streak >= FAILS_BEFORE_ROTATE) {
        if (!avoided(bssid)) {
            if (s_avoid_count == MAX_AVOID) s_avoid_count = 0;
            memcpy(s_avoid[s_avoid_count++], bssid, 6);
        }
        s_fail_streak = 0;
        s_rotate = true;
        ESP_LOGW(TAG, "AP " MAC_FMT " refused %d times; looking for another", MAC_ARGS(bssid), FAILS_BEFORE_ROTATE);
    }
}

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        const wifi_event_sta_disconnected_t *d = data;
        s_connected = false;
        s_ip[0] = '\0';
        // The AP's MAC tells which access point was tried when a network has several.
        ESP_LOGW(TAG, "Disconnected (reason %d, AP " MAC_FMT ", RSSI %d dBm), retrying in %" PRIu32 " ms",
                 d->reason, MAC_ARGS(d->bssid), d->rssi, s_retry_ms);
        note_failure(d->bssid);
        // Retry with exponential backoff, from a timer so the event loop isn't blocked.
        xTimerChangePeriod(s_retry_timer, pdMS_TO_TICKS(s_retry_ms), 0);
        s_retry_ms = s_retry_ms * 2 > RETRY_MAX_MS ? RETRY_MAX_MS : s_retry_ms * 2;
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        const ip_event_got_ip_t *e = data;
        snprintf(s_ip, sizeof(s_ip), IPSTR, IP2STR(&e->ip_info.ip));
        s_connected = true;
        s_retry_ms = RETRY_MIN_MS;
        s_fail_streak = 0;
        s_avoid_count = 0;
        wifi_ap_record_t ap = { 0 };
        esp_wifi_sta_get_ap_info(&ap);
        ESP_LOGI(TAG, "Connected: IP %s, AP %02x:%02x:%02x:%02x:%02x:%02x channel %d, RSSI %d dBm, http://%s.local/",
                 s_ip, ap.bssid[0], ap.bssid[1], ap.bssid[2], ap.bssid[3], ap.bssid[4], ap.bssid[5],
                 ap.primary, ap.rssi, CONFIG_WIFI_HOSTNAME);
    }
}

static void start_mdns(void)
{
    esp_err_t err = mdns_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "mDNS init failed: %s", esp_err_to_name(err));
        return;
    }
    mdns_hostname_set(CONFIG_WIFI_HOSTNAME);
    mdns_instance_name_set(CONFIG_WIFI_HOSTNAME);
    mdns_service_add(NULL, "_http", "_tcp", 80, NULL, 0);
}

void wifi_start(void)
{
    if (strlen(CONFIG_WIFI_SSID) == 0) {
        ESP_LOGW(TAG, "No SSID configured; running without Wi-Fi. "
                      "Create secrets.defaults at the repo root (see secrets.defaults.example) and rebuild.");
        return;
    }

    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);

    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_t *netif = esp_netif_create_default_wifi_sta();
    esp_netif_set_hostname(netif, CONFIG_WIFI_HOSTNAME);

    board_radio_init();
    wifi_init_config_t init_cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init_cfg));

    xTaskCreate(reconnect_task, "wifi_reconnect", 4096, NULL, 5, &s_reconnect_task);
    s_retry_timer = xTimerCreate("wifi_retry", pdMS_TO_TICKS(RETRY_MIN_MS), pdFALSE, NULL, retry_cb);
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_event, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_event, NULL));

    wifi_config_t cfg = {
        .sta = {
            .threshold.authmode = WIFI_AUTH_WPA2_PSK,
            // Scan every channel and join the strongest access point. The default fast scan
            // takes the first match, which can be a distant mesh node or extender.
            .scan_method = WIFI_ALL_CHANNEL_SCAN,
            .sort_method = WIFI_CONNECT_AP_BY_SIGNAL,
            .pmf_cfg = { .capable = true, .required = false },
        },
    };
    strlcpy((char *)cfg.sta.ssid, CONFIG_WIFI_SSID, sizeof(cfg.sta.ssid));
    strlcpy((char *)cfg.sta.password, CONFIG_WIFI_PASSWORD, sizeof(cfg.sta.password));

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &cfg));
    ESP_ERROR_CHECK(esp_wifi_start());
#if !CONFIG_WIFI_POWER_SAVE
    // Keep the radio awake so ARP, mDNS and HTTP requests get answered right away.
    ESP_ERROR_CHECK(esp_wifi_set_ps(WIFI_PS_NONE));
#endif

    start_mdns();
    ESP_LOGI(TAG, "Connecting to the configured Wi-Fi network");
}

bool wifi_is_connected(void)
{
    return s_connected;
}

const char *wifi_ip_str(void)
{
    return s_ip;
}
