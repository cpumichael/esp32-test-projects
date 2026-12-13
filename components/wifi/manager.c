// Single lifetime owner of the station, setup AP, timeouts and persistent credentials.
#include "setup_internal.h"
#include "board.h"
#include "roam.h"
#include "esp_check.h"
#include "esp_event.h"
#include "esp_pm.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "mdns.h"
#include "nvs_flash.h"
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#define VALIDATE_MS 30000
#define INACTIVITY_MS (CONFIG_WIFI_SETUP_TIMEOUT_S * 1000)
#define SUCCESS_MS 6000
#define START_MS 10000
#define HAS_IP BIT0
static const char *TAG = "wifi_mgr";

// The default event loop consumes a marker before each radio configuration.
// Older events retain the previous epoch even when queued during a restart.
ESP_EVENT_DEFINE_BASE(WIFI_SETUP_MARK);
static uint32_t epoch; // manager only

static esp_err_t mark_attempt(void)
{
    ++epoch;
    return esp_event_post(WIFI_SETUP_MARK, 0, &epoch, sizeof(epoch), pdMS_TO_TICKS(250));
}

typedef enum { START_STA, START_AP, ASSOCIATED, DROPPED, GOT_IP, LOST_IP } signal_t;
typedef struct {
    signal_t type;
    uint32_t epoch;
    uint8_t reason, bssid[6], ssid[32], len;
    esp_ip4_addr_t ip;
} signal_msg_t;

static esp_netif_t *sta, *ap;
static TaskHandle_t worker;
static QueueHandle_t events;
static EventGroupHandle_t status;
static atomic_bool overflow, power_save;
static void (*notify_ui)(void);
static esp_err_t (*services)(bool);

// Only shared data. The command mailbox is separate from driver events so
// a disconnect storm cannot lose a cancel or retain copies of the password.
static portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;
static wifi_setup_info_t view = { .message = "Starting Wi-Fi..." };
static credentials_t incoming;
static enum { NONE, ENTER, FORGET, CANCEL, SUBMIT } command;
static bool occupied;

// Private to worker.
static wifi_setup_info_t state;
static credentials_t saved, candidate;
static bool setup, started, station_ready, associated, serving, mdns, retry_services;
static uint8_t bssid[6];
static int64_t deadline, expiry, service_deadline;
static int retry_ms = 1000;
static roam_t roaming;
#if CONFIG_PM_ENABLE
static esp_pm_lock_handle_t awake;
static bool held;
#endif

static int64_t now_ms(void) { return esp_timer_get_time() / 1000; }

void wifi_setup_get(wifi_setup_info_t *out)
{
    portENTER_CRITICAL(&lock);
    *out = view;
    portEXIT_CRITICAL(&lock);
}

wifi_phase_t setup_status(const char **message)
{
    portENTER_CRITICAL(&lock);
    wifi_phase_t phase = view.phase;
    *message = view.message;
    portEXIT_CRITICAL(&lock);
    return phase;
}

void wifi_set_services(esp_err_t (*fn)(bool)) { services = fn; }
void wifi_set_change_callback(void (*fn)(void)) { notify_ui = fn; }
void wifi_wait_connected(void) { xEventGroupWaitBits(status, HAS_IP, pdFALSE, pdTRUE, portMAX_DELAY); }

bool wifi_ip_copy(char out[WIFI_IP_STR_SIZE])
{
    portENTER_CRITICAL(&lock);
    memcpy(out, view.ip, WIFI_IP_STR_SIZE);
    portEXIT_CRITICAL(&lock);
    return out[0] != 0;
}

bool wifi_is_connected(void)
{
    char ip[WIFI_IP_STR_SIZE];
    return wifi_ip_copy(ip);
}

esp_err_t wifi_set_power_save(bool on)
{
    power_save = on;
    if (worker) xTaskNotifyGive(worker);
    return ESP_OK;
}

esp_err_t wifi_request(wifi_action_t action)
{
    if (!worker) return ESP_ERR_INVALID_STATE;
    portENTER_CRITICAL(&lock);
    bool ok = setup_action_allowed(view.phase, view.configured, occupied, action);
    if (ok) {
        occupied = true;
        command = action == WIFI_CANCEL_SETUP ? CANCEL : action == WIFI_FORGET ? FORGET : ENTER;
    }
    portEXIT_CRITICAL(&lock);
    if (ok) xTaskNotifyGive(worker);
    return ok ? ESP_OK : ESP_ERR_INVALID_STATE;
}

bool setup_submit(const credentials_t *entry)
{
    portENTER_CRITICAL(&lock);
    bool ok = !occupied && view.phase == NET_WAITING;
    if (ok) {
        occupied = true;
        incoming = *entry;
        command = SUBMIT;
    }
    portEXIT_CRITICAL(&lock);
    if (ok) xTaskNotifyGive(worker);
    return ok;
}

static void publish(wifi_phase_t phase, const char *message)
{
    state.phase = phase;
    state.message = message;
    state.configured = saved.ssid[0] != 0;
    memcpy(state.ssid, saved.ssid, sizeof(state.ssid));
    portENTER_CRITICAL(&lock);
    view = state;
    portEXIT_CRITICAL(&lock);
    if (phase == NET_ONLINE) xEventGroupSetBits(status, HAS_IP);
    else xEventGroupClearBits(status, HAS_IP);
    ESP_LOGI(TAG, "state=%d %s", phase, message);
    if (notify_ui) notify_ui();
}

static void event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    static uint32_t dispatch_epoch; // default event loop only
    if (base == WIFI_SETUP_MARK) {
        memcpy(&dispatch_epoch, data, sizeof(dispatch_epoch));
        return;
    }
    signal_msg_t msg = { .epoch = dispatch_epoch };
    if (base == IP_EVENT) {
        const ip_event_got_ip_t *ip = data;
        if ((id != IP_EVENT_STA_GOT_IP && id != IP_EVENT_STA_LOST_IP) || !ip || ip->esp_netif != sta) return;
        msg.type = id == IP_EVENT_STA_GOT_IP ? GOT_IP : LOST_IP;
        msg.ip = ip->ip_info.ip;
    } else if (id == WIFI_EVENT_STA_START) msg.type = START_STA;
    else if (id == WIFI_EVENT_AP_START) msg.type = START_AP;
    else if (id == WIFI_EVENT_STA_CONNECTED) {
        const wifi_event_sta_connected_t *c = data;
        msg.type = ASSOCIATED;
        msg.len = c->ssid_len;
        memcpy(msg.ssid, c->ssid, sizeof(msg.ssid));
        memcpy(msg.bssid, c->bssid, sizeof(msg.bssid));
    } else if (id == WIFI_EVENT_STA_DISCONNECTED) {
        const wifi_event_sta_disconnected_t *d = data;
        msg.type = DROPPED;
        msg.reason = d->reason;
        memcpy(msg.bssid, d->bssid, sizeof(msg.bssid));
    } else return;
    if (xQueueSend(events, &msg, 0) != pdTRUE) overflow = true;
    xTaskNotifyGive(worker);
}

static void apply_power(void)
{
    if (!started) return;
    esp_err_t err = esp_wifi_set_ps(!setup && power_save ? WIFI_PS_MIN_MODEM : WIFI_PS_NONE);
    if (err != ESP_OK) ESP_LOGW(TAG, "Power save: %s", esp_err_to_name(err));
}

static esp_err_t offline(void)
{
    state.ip[0] = 0;
    state.rssi = 0;
    service_deadline = 0;
    retry_services = false;
    if (mdns) {
        mdns_free();
        mdns = false;
    }
    if (serving && services) {
        esp_err_t err = services(false);
        if (err != ESP_OK) return err;
    }
    serving = false;
    return ESP_OK;
}

static void online(void)
{
    if (!mdns && mdns_init() == ESP_OK) {
        mdns = true;
        if (mdns_hostname_set(CONFIG_WIFI_HOSTNAME) != ESP_OK ||
            mdns_service_add(NULL, "_http", "_tcp", 80, NULL, 0) != ESP_OK)
            ESP_LOGW(TAG, "mDNS registration failed");
    }
    serving = true;
    retry_services = services && services(true) != ESP_OK;
    service_deadline = retry_services ? now_ms() + 10000 : 0;
}

static void release_setup(void)
{
    wipe(&candidate, sizeof(candidate));
    wipe(state.key, sizeof(state.key));
    state.hotspot[0] = state.url[0] = 0;
    setup = false;
    expiry = 0;
#if CONFIG_PM_ENABLE
    if (held && esp_pm_lock_release(awake) == ESP_OK) held = false;
#endif
}

static void trouble(const char *reason)
{
    ESP_LOGE(TAG, "%s", reason);
    state.ip[0] = 0;
    service_deadline = expiry = 0;
    wipe(&candidate, sizeof(candidate));
    publish(NET_ERROR, reason);
    deadline = now_ms() + 10000;
}

// A station restart separates configurations. Only accept a new association
// after STA_START, and only accept an IP matching the live netif and BSSID.
static esp_err_t station_config(const credentials_t *c)
{
    wifi_config_t cfg = { .sta = {
        .threshold = {.rssi = -127, .authmode = WIFI_AUTH_WPA2_PSK},
        .scan_method = WIFI_ALL_CHANNEL_SCAN, .sort_method = WIFI_CONNECT_AP_BY_SIGNAL,
        .pmf_cfg = {.capable = true}
    }};
    memcpy(cfg.sta.ssid, c->ssid, strlen(c->ssid));
    memcpy(cfg.sta.password, c->password, strlen(c->password));
    esp_err_t err = esp_wifi_set_config(WIFI_IF_STA, &cfg);
    wipe(&cfg, sizeof(cfg));
    return err;
}

static esp_err_t stop_radio(void)
{
    station_ready = associated = false;
    if (!started) return ESP_OK;
    esp_err_t err = esp_wifi_stop();
    if (err == ESP_OK) started = false;
    return err;
}

static void normal(const char *message)
{
    if (portal_stop() != ESP_OK || stop_radio() != ESP_OK) {
        trouble("Could not stop setup");
        return;
    }
    release_setup();
    roaming = (roam_t){0};
    publish(NET_CONNECTING, message);
    deadline = now_ms() + VALIDATE_MS;
    if (mark_attempt() != ESP_OK || esp_wifi_set_mode(WIFI_MODE_STA) != ESP_OK || station_config(&saved) != ESP_OK ||
        esp_wifi_start() != ESP_OK) {
        trouble("Station start failed");
        return;
    }
    started = true;
    apply_power();
}

static void hotspot(void)
{
    state.ip[0] = 0;
    publish(NET_STARTING_SETUP, "Preparing setup...");
    if (offline() != ESP_OK || portal_stop() != ESP_OK) {
        trouble("Services could not stop");
        return;
    }
    setup = true;
    expiry = saved.ssid[0] ? now_ms() + INACTIVITY_MS : 0;
    publish(NET_STARTING_SETUP, "Starting hotspot...");
#if CONFIG_PM_ENABLE
    if (!held) {
        if (esp_pm_lock_acquire(awake) != ESP_OK) {
            trouble("Cannot keep radio awake");
            return;
        }
        held = true;
    }
#endif
    // Start an unassociated station first so the hardware RNG has RF entropy.
    // Set AP credentials while stopped, before the first beacon.
    if (!started) {
        if (esp_wifi_set_mode(WIFI_MODE_STA) != ESP_OK || esp_wifi_start() != ESP_OK) {
            trouble("Radio start failed");
            return;
        }
        started = true;
    }
    uint8_t mac[6], random[16];
    esp_fill_random(random, sizeof(random));
    for (int i = 0; i < sizeof(random); i++)
        state.key[i] = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789"[random[i] & 31];
    wipe(random, sizeof(random));
    if (esp_wifi_get_mac(WIFI_IF_AP, mac) != ESP_OK || stop_radio() != ESP_OK ||
        mark_attempt() != ESP_OK || esp_wifi_set_mode(WIFI_MODE_AP) != ESP_OK) {
        trouble("Hotspot mode failed");
        return;
    }
    snprintf(state.hotspot, sizeof(state.hotspot), "LCD-Setup-%02X%02X%02X", mac[3], mac[4], mac[5]);
    wifi_config_t cfg = { .ap = {.authmode = WIFI_AUTH_WPA2_PSK, .channel = 1, .max_connection = 3} };
    cfg.ap.ssid_len = strlen(state.hotspot);
    memcpy(cfg.ap.ssid, state.hotspot, cfg.ap.ssid_len);
    memcpy(cfg.ap.password, state.key, strlen(state.key));
    esp_err_t err = esp_wifi_set_config(WIFI_IF_AP, &cfg);
    wipe(&cfg, sizeof(cfg));
    if (err != ESP_OK || esp_wifi_start() != ESP_OK) {
        trouble("Hotspot start failed");
        return;
    }
    started = true;
    deadline = now_ms() + START_MS;
}

static void failed(const char *reason)
{
    associated = false;
    if (setup) {
        station_ready = false;
        wipe(&candidate, sizeof(candidate));
        if (esp_wifi_set_mode(WIFI_MODE_AP) != ESP_OK) {
            trouble("Cannot reset station");
            return;
        }
        deadline = 0;
        expiry = saved.ssid[0] ? now_ms() + INACTIVITY_MS : 0;
        publish(NET_WAITING, reason);
    } else {
        state.ip[0] = 0;
        publish(NET_RETRY, "Offline - reconnecting");
        if (offline() != ESP_OK) {
            trouble("Services could not stop");
            return;
        }
        ESP_LOGI(TAG, "Retry in %d ms", retry_ms);
        deadline = now_ms() + retry_ms;
        if (retry_ms < 60000) retry_ms = retry_ms > 30000 ? 60000 : retry_ms * 2;
    }
}

static const char *failure_reason(uint8_t code)
{
    switch (code) {
    case WIFI_REASON_NO_AP_FOUND: return "Network not found. Retry.";
    case WIFI_REASON_AUTH_FAIL:
    case WIFI_REASON_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT: return "Check password and retry.";
    case WIFI_REASON_ASSOC_FAIL: return "Association failed. Retry.";
    default: return "Connection lost. Retry.";
    }
}

static void success(const signal_msg_t *msg, const wifi_ap_record_t *live, uint32_t ip)
{
    // Linearize cancel against persistence. A cancel accepted first wins.
    portENTER_CRITICAL(&lock);
    bool commit = setup_can_save(state.phase, command == CANCEL, msg->epoch, epoch,
                                 msg->ip.addr, ip, bssid, live->bssid);
    if (commit) occupied = true;
    portEXIT_CRITICAL(&lock);
    if (!commit) return;
    publish(NET_SAVING, "Saving network...");
    if (memcmp(&candidate, &saved, sizeof(saved)) && credentials_save(&candidate) != ESP_OK) {
        failed("Storage failed. Retry.");
    } else {
        saved = candidate;
        wipe(&candidate, sizeof(candidate));
        expiry = 0;
        deadline = now_ms() + SUCCESS_MS;
        publish(NET_SUCCESS, "Connected and saved!");
    }
    portENTER_CRITICAL(&lock);
    occupied = false;
    portEXIT_CRITICAL(&lock);
}

static void process(signal_msg_t *msg)
{
    if (msg->epoch != epoch) return;
    const credentials_t *target = setup ? &candidate : &saved;
    bool joining = state.phase == NET_JOINING || state.phase == NET_CONNECTING;
    switch (msg->type) {
    case START_AP: {
        if (state.phase != NET_STARTING_SETUP) break;
        esp_netif_ip_info_t info;
        esp_netif_dhcp_status_t dhcp;
        if (esp_netif_get_ip_info(ap, &info) != ESP_OK || !info.ip.addr ||
            esp_netif_dhcps_get_status(ap, &dhcp) != ESP_OK || dhcp != ESP_NETIF_DHCP_STARTED) {
            trouble("Hotspot DHCP failed");
            break;
        }
        snprintf(state.url, sizeof(state.url), "http://" IPSTR, IP2STR(&info.ip));
        if (portal_start(ap, state.url) != ESP_OK) {
            trouble("Setup server failed");
            break;
        }
        deadline = 0;
        publish(NET_WAITING, "Waiting for details...");
        break;
    }
    case START_STA:
        if (!joining || station_ready) break;
        station_ready = true;
        if ((setup && station_config(target) != ESP_OK) || esp_wifi_connect() != ESP_OK)
            failed("Cannot connect. Retry.");
        break;
    case ASSOCIATED:
        if (!station_ready || !joining || msg->len != strlen(target->ssid) ||
            memcmp(msg->ssid, target->ssid, msg->len)) break;
        memcpy(bssid, msg->bssid, sizeof(bssid));
        associated = true;
        if (setup) publish(NET_DHCP, "Getting IP address...");
        break;
    case GOT_IP: {
        if (!station_ready || !associated || !msg->ip.addr ||
            (state.phase != NET_DHCP && state.phase != NET_CONNECTING && state.phase != NET_ONLINE)) break;
        wifi_ap_record_t live;
        esp_netif_ip_info_t info;
        if (esp_wifi_sta_get_ap_info(&live) != ESP_OK || memcmp(live.bssid, bssid, 6) ||
            esp_netif_get_ip_info(sta, &info) != ESP_OK || info.ip.addr != msg->ip.addr) break;
        if (setup) {
            success(msg, &live, info.ip.addr);
        } else {
            deadline = 0;
            retry_ms = 1000;
            roaming = (roam_t){0};
            state.rssi = live.rssi;
            snprintf(state.ip, sizeof(state.ip), IPSTR, IP2STR(&info.ip));
            publish(NET_ONLINE, "Connected");
            if (!serving) online();
        }
        break;
    }
    case LOST_IP:
    case DROPPED:
        if (!station_ready || (!joining && state.phase != NET_DHCP && state.phase != NET_ONLINE)) break;
        if (msg->type == LOST_IP && state.phase != NET_ONLINE) break;
        ESP_LOGW(TAG, "Station unavailable, reason=%u", msg->reason);
        if (msg->type == LOST_IP) {
            station_ready = false;
            esp_wifi_disconnect();
        } else if (!setup) roam_failure(&roaming, msg->bssid);
        failed(failure_reason(msg->reason));
        break;
    }
}

static void handle_command(void)
{
    portENTER_CRITICAL(&lock);
    int request = command;
    command = NONE;
    if (request == SUBMIT) {
        candidate = incoming;
        wipe(&incoming, sizeof(incoming));
    }
    portEXIT_CRITICAL(&lock);
    if (request == NONE) return;
    switch (request) {
    case FORGET: {
        esp_err_t err = credentials_erase();
        ESP_LOGI(TAG, "Forget: %s", esp_err_to_name(err));
        if (err != ESP_OK) {
            publish(state.phase, "Could not forget network");
            break;
        }
        wipe(&saved, sizeof(saved));
        hotspot();
        break;
    }
    case ENTER: hotspot(); break;
    case CANCEL:
        if (setup && saved.ssid[0] && state.phase != NET_SUCCESS)
            normal("Restoring network...");
        break;
    case SUBMIT:
        if (state.phase != NET_WAITING) {
            wipe(&candidate, sizeof(candidate));
            break;
        }
        expiry = 0;
        deadline = now_ms() + VALIDATE_MS;
        station_ready = associated = false;
        publish(NET_JOINING, "Checking network...");
        if (mark_attempt() != ESP_OK || esp_wifi_set_mode(WIFI_MODE_APSTA) != ESP_OK)
            failed("Radio busy. Retry.");
        else apply_power();
        break;
    }
    portENTER_CRITICAL(&lock);
    occupied = false;
    portEXIT_CRITICAL(&lock);
}

static void timeout(void)
{
    switch (state.phase) {
    case NET_STARTING_SETUP: trouble("Hotspot timed out"); break;
    case NET_JOINING: failed("Connection timed out"); break;
    case NET_DHCP: failed("DHCP timed out. Retry."); break;
    case NET_CONNECTING:
        station_ready = false;
        esp_wifi_disconnect();
        failed("Connection timed out");
        break;
    case NET_RETRY:
        if (!station_ready || associated) normal("Reconnecting...");
        else {
            if (roaming.rotate) {
                bool any = false;
                roaming.rotate = pick_other_ap(&roaming.avoid, &any) != ESP_OK;
                if (any) roaming.avoid.count = 0;
            }
            publish(NET_CONNECTING, "Reconnecting...");
            deadline = now_ms() + VALIDATE_MS;
            if (esp_wifi_connect() != ESP_OK) failed("Station busy");
        }
        break;
    case NET_SUCCESS: normal("Joining saved network..."); break;
    case NET_ERROR:
        if (offline() != ESP_OK) trouble("Services could not stop");
        else if (saved.ssid[0]) normal("Restoring network...");
        else hotspot();
        break;
    default: deadline = 0; break;
    }
}

static esp_err_t init_radio(void)
{
    esp_err_t err = esp_netif_init();
    if (err != ESP_OK) return err;
    err = esp_event_loop_create_default();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) return err;
    ESP_RETURN_ON_ERROR(board_radio_init(), TAG, "Antenna");
    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    init.nvs_enable = 0;
    esp_log_level_set("wifi", ESP_LOG_NONE);
    ESP_RETURN_ON_ERROR(esp_wifi_init(&init), TAG, "Driver");
    ESP_RETURN_ON_ERROR(esp_wifi_set_storage(WIFI_STORAGE_RAM), TAG, "RAM storage");
    const esp_netif_config_t sc = ESP_NETIF_DEFAULT_WIFI_STA();
    const esp_netif_config_t ac = ESP_NETIF_DEFAULT_WIFI_AP();
    sta = esp_netif_new(&sc);
    ap = esp_netif_new(&ac);
    if (!sta || !ap) return ESP_ERR_NO_MEM;
    ESP_RETURN_ON_ERROR(esp_netif_attach_wifi_station(sta), TAG, "Station interface");
    ESP_RETURN_ON_ERROR(esp_netif_attach_wifi_ap(ap), TAG, "AP interface");
    ESP_RETURN_ON_ERROR(esp_wifi_set_default_wifi_sta_handlers(), TAG, "Station handlers");
    ESP_RETURN_ON_ERROR(esp_wifi_set_default_wifi_ap_handlers(), TAG, "AP handlers");
    ESP_RETURN_ON_ERROR(esp_netif_set_hostname(sta, CONFIG_WIFI_HOSTNAME), TAG, "Hostname");
#if CONFIG_PM_ENABLE
    ESP_RETURN_ON_ERROR(esp_pm_lock_create(ESP_PM_NO_LIGHT_SLEEP, 0, "wifi_setup", &awake), TAG, "PM lock");
#endif
    ESP_RETURN_ON_ERROR(esp_event_handler_register(WIFI_SETUP_MARK, 0, event, NULL), TAG, "Attempt boundary");
    ESP_RETURN_ON_ERROR(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, event, NULL), TAG, "Wi-Fi events");
    return esp_event_handler_register(IP_EVENT, ESP_EVENT_ANY_ID, event, NULL);
}

static void manager(void *arg)
{
    // wifi_start publishes the task handle before any callbacks can run.
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    esp_err_t err = nvs_flash_init();
    if (err == ESP_OK) err = credentials_load(&saved);
    ESP_LOGI(TAG, "Credential load: %s", esp_err_to_name(err));
    if (err != ESP_OK && err != ESP_ERR_NVS_NOT_FOUND && err != ESP_ERR_NVS_INVALID_LENGTH &&
        err != ESP_ERR_NVS_TYPE_MISMATCH && err != ESP_ERR_INVALID_RESPONSE) {
        publish(NET_BOOT, "NVS unavailable. Restart.");
        vTaskSuspend(NULL);
    }
    if (init_radio() != ESP_OK) {
        publish(NET_BOOT, "Wi-Fi init failed. Restart.");
        vTaskSuspend(NULL);
    }
    bool last_save = power_save;
    if (saved.ssid[0]) normal("Connecting...");
    else hotspot();
    for (;;) {
        handle_command();
        if (atomic_exchange(&overflow, false)) trouble("Event overflow. Retrying.");
        int64_t now = now_ms();
        if (expiry && now >= expiry) {
            portENTER_CRITICAL(&lock);
            bool expire = !occupied;
            if (expire) occupied = true;
            portEXIT_CRITICAL(&lock);
            if (expire) {
                normal("Setup expired. Restoring...");
                portENTER_CRITICAL(&lock);
                occupied = false;
                portEXIT_CRITICAL(&lock);
            }
        }
        else if (deadline && now >= deadline) timeout();
        else if (service_deadline && now >= service_deadline) online();
        if (last_save != power_save) {
            last_save = power_save;
            apply_power();
        }
        signal_msg_t msg;
        if (xQueueReceive(events, &msg, 0) == pdTRUE) {
            process(&msg);
            continue;
        }
        int64_t due = deadline;
        if (expiry && (!due || expiry < due)) due = expiry;
        if (service_deadline && (!due || service_deadline < due)) due = service_deadline;
        int64_t left = due - now_ms();
        if (due && left <= 0) continue;
        ulTaskNotifyTake(pdTRUE, due ? pdMS_TO_TICKS(left) + 1 : portMAX_DELAY);
    }
}

esp_err_t wifi_start(void)
{
    if (worker) return ESP_OK;
#if CONFIG_WIFI_POWER_SAVE
    power_save = true;
#endif
    events = xQueueCreate(16, sizeof(signal_msg_t));
    status = xEventGroupCreate();
    if (events && status && xTaskCreate(manager, "wifi_manager", 7168, NULL, 5, &worker) == pdPASS) {
        xTaskNotifyGive(worker);
        return ESP_OK;
    }
    if (events) vQueueDelete(events);
    if (status) vEventGroupDelete(status);
    return ESP_ERR_NO_MEM;
}
