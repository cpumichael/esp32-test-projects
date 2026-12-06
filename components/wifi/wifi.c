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
#define RETRY_MAX_MS 30000

static volatile bool s_connected;
static char s_ip[16];   // dotted IPv4 while connected, "" otherwise
static uint32_t s_retry_ms = RETRY_MIN_MS;
static TimerHandle_t s_retry_timer;

static void retry_cb(TimerHandle_t t)
{
    esp_wifi_connect();
}

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        const wifi_event_sta_disconnected_t *d = data;
        s_connected = false;
        s_ip[0] = '\0';
        ESP_LOGW(TAG, "Disconnected (reason %d), retrying in %" PRIu32 " ms", d->reason, s_retry_ms);
        // Retry with exponential backoff, from a timer so the event loop isn't blocked.
        xTimerChangePeriod(s_retry_timer, pdMS_TO_TICKS(s_retry_ms), 0);
        s_retry_ms = s_retry_ms * 2 > RETRY_MAX_MS ? RETRY_MAX_MS : s_retry_ms * 2;
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        const ip_event_got_ip_t *e = data;
        snprintf(s_ip, sizeof(s_ip), IPSTR, IP2STR(&e->ip_info.ip));
        s_connected = true;
        s_retry_ms = RETRY_MIN_MS;
        wifi_ap_record_t ap;
        const int rssi = esp_wifi_sta_get_ap_info(&ap) == ESP_OK ? ap.rssi : 0;
        ESP_LOGI(TAG, "Connected: IP %s, RSSI %d dBm, http://%s.local/", s_ip, rssi, CONFIG_WIFI_HOSTNAME);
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

    s_retry_timer = xTimerCreate("wifi_retry", pdMS_TO_TICKS(RETRY_MIN_MS), pdFALSE, NULL, retry_cb);
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_event, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_event, NULL));

    wifi_config_t cfg = {
        .sta = {
            .threshold.authmode = WIFI_AUTH_WPA2_PSK,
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
