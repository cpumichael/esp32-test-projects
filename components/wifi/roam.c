#include "roam.h"
#include "esp_check.h"
#include "esp_wifi.h"
#include "setup_core.h"
#include <string.h>

#define FAILS_BEFORE_ROTATE 3
#define MAX_SCAN 16
static const char *TAG = "wifi_roam";

static bool avoided(const avoid_list_t *avoid, const uint8_t *bssid)
{
    for (size_t i = 0; i < avoid->count; i++) {
        if (memcmp(avoid->bssid[i], bssid, sizeof(avoid->bssid[i])) == 0) return true;
    }
    return false;
}

esp_err_t pick_other_ap(const avoid_list_t *avoid, bool *any_ap)
{
    wifi_config_t cfg;
    ESP_RETURN_ON_ERROR(esp_wifi_get_config(WIFI_IF_STA, &cfg), TAG, "Read station configuration");

    // Station config permits a full-width SSID. The scan filter needs a C string.
    uint8_t ssid[sizeof(cfg.sta.ssid) + 1] = { 0 };
    memcpy(ssid, cfg.sta.ssid, sizeof(cfg.sta.ssid));
    const wifi_scan_config_t scan = { .ssid = ssid, .max_scan_ap_num = MAX_SCAN };
    // Do not retain the driver password across a blocking scan.
    wipe(&cfg, sizeof(cfg));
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
    ESP_RETURN_ON_ERROR(esp_wifi_get_config(WIFI_IF_STA, &cfg), TAG, "Read station configuration");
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

    esp_err_t result = esp_wifi_set_config(WIFI_IF_STA, &cfg);
    wipe(&cfg, sizeof(cfg));
    if (result != ESP_OK) return result;
    *any_ap = best == NULL;
    return ESP_OK;
}

// Repeated failures on one AP trigger a new scan.
void roam_failure(roam_t *r, const uint8_t *bssid)
{
    if (memcmp(bssid, r->last_fail, sizeof(r->last_fail)) == 0) {
        r->fail_streak++;
    } else {
        memcpy(r->last_fail, bssid, sizeof(r->last_fail));
        r->fail_streak = 1;
    }
    if (r->fail_streak >= FAILS_BEFORE_ROTATE) {
        if (!avoided(&r->avoid, bssid)) {
            if (r->avoid.count == MAX_AVOID) r->avoid.count = 0;
            memcpy(r->avoid.bssid[r->avoid.count++], bssid, sizeof(r->last_fail));
        }
        r->fail_streak = 0;
        r->rotate = true;
    }
}
