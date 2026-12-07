#include <stdatomic.h>
#include "board.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_zigbee.h"
#include "ezbee/zcl/cluster/basic_desc.h"
#include "ezbee/zcl/cluster/identify_desc.h"
#include "ezbee/zcl/cluster/occupancy_sensing_desc.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs_flash.h"
#include "pir_zigbee.h"

#define STORAGE "zb_storage"
#define ENDPOINT 1
#define SIMPLE_SENSOR_DEVICE_ID 0x000c
#define ALL_ZIGBEE_CHANNELS 0x07fff800U
#define RETRY_US 5000000

static const char *TAG = "pir_zigbee";
static atomic_bool s_motion;
// Accessed only with the Zigbee lock held or from a Zigbee signal callback.
static uint8_t s_pending_mode;
static int64_t s_retry_at;

void pir_zigbee_set_motion(bool motion)
{
    atomic_store(&s_motion, motion);
}

static esp_err_t register_sensor(void)
{
    const ezb_af_ep_config_t endpoint_config = {
        .ep_id = ENDPOINT, .app_profile_id = EZB_AF_HA_PROFILE_ID,
        .app_device_id = SIMPLE_SENSOR_DEVICE_ID,
    };
    const ezb_zcl_occupancy_sensing_cluster_server_config_t occupancy_config = {
        .occupancy = EZB_ZCL_OCCUPANCY_SENSING_OCCUPANCY_UNOCCUPIED,
        .occupancy_sensor_type = EZB_ZCL_OCCUPANCY_SENSING_OCCUPANCY_SENSOR_TYPE_PIR,
        .occupancy_sensor_type_bitmap = EZB_ZCL_OCCUPANCY_SENSING_OCCUPANCY_SENSOR_TYPE_BITMAP_PIR,
    };
    ezb_af_device_desc_t device = ezb_af_create_device_desc();
    ezb_af_ep_desc_t endpoint = ezb_af_create_endpoint_desc(&endpoint_config);
    ezb_zcl_cluster_desc_t basic = ezb_zcl_basic_create_cluster_desc(NULL, EZB_ZCL_CLUSTER_SERVER);
    ezb_zcl_cluster_desc_t identify = ezb_zcl_identify_create_cluster_desc(NULL, EZB_ZCL_CLUSTER_SERVER);
    ezb_zcl_cluster_desc_t occupancy = ezb_zcl_occupancy_sensing_create_cluster_desc(&occupancy_config, EZB_ZCL_CLUSTER_SERVER);
    if (!device || !endpoint || !basic || !identify || !occupancy) return ESP_ERR_NO_MEM;

    static const char manufacturer[] = "\x0a" "ESP32 Test";
    static const char model[] = "\x03" "PIR";
    ezb_err_t err = ezb_zcl_basic_cluster_desc_add_attr(basic, EZB_ZCL_ATTR_BASIC_MANUFACTURER_NAME_ID, manufacturer);
    if (err == EZB_ERR_NONE) err = ezb_zcl_basic_cluster_desc_add_attr(basic, EZB_ZCL_ATTR_BASIC_MODEL_IDENTIFIER_ID, model);
    if (err == EZB_ERR_NONE) err = ezb_af_endpoint_add_cluster_desc(endpoint, basic);
    if (err == EZB_ERR_NONE) err = ezb_af_endpoint_add_cluster_desc(endpoint, identify);
    if (err == EZB_ERR_NONE) err = ezb_af_endpoint_add_cluster_desc(endpoint, occupancy);
    if (err == EZB_ERR_NONE) err = ezb_af_device_add_endpoint_desc(device, endpoint);
    if (err == EZB_ERR_NONE) err = ezb_af_device_desc_register(device);
    return esp_zigbee_err_to_esp(err);
}

static void schedule_commissioning(uint8_t mode, int64_t delay_us)
{
    s_pending_mode = mode;
    s_retry_at = esp_timer_get_time() + delay_us;
}

static bool on_signal(const ezb_app_signal_t *signal)
{
    switch (ezb_app_signal_get_type(signal)) {
    case EZB_ZDO_SIGNAL_SKIP_STARTUP:
        schedule_commissioning(EZB_BDB_MODE_INITIALIZATION, 0);
        break;
    case EZB_BDB_SIGNAL_DEVICE_FIRST_START:
    case EZB_BDB_SIGNAL_DEVICE_REBOOT:
        if (*(const ezb_bdb_comm_status_t *)ezb_app_signal_get_params(signal) != EZB_BDB_STATUS_SUCCESS) {
            schedule_commissioning(EZB_BDB_MODE_INITIALIZATION, RETRY_US);
        } else if (ezb_bdb_is_factory_new()) {
            ESP_LOGI(TAG, "Waiting to join a coordinator with pairing enabled");
            schedule_commissioning(EZB_BDB_MODE_NETWORK_STEERING, 0);
        } else {
            ESP_LOGI(TAG, "Restored Zigbee network settings");
        }
        break;
    case EZB_BDB_SIGNAL_STEERING:
        if (*(const ezb_bdb_comm_status_t *)ezb_app_signal_get_params(signal) == EZB_BDB_STATUS_SUCCESS) {
            ESP_LOGI(TAG, "Joined Zigbee network on channel %u", (unsigned)ezb_nwk_get_current_channel());
        } else {
            schedule_commissioning(EZB_BDB_MODE_NETWORK_STEERING, RETRY_US);
        }
        break;
    default:
        break;
    }
    return true;
}

static void update_sensor(void *arg)
{
    static int last_occupancy = -1;
    if (!esp_zigbee_lock_acquire(0)) return;

    if (s_pending_mode && esp_timer_get_time() >= s_retry_at) {
        uint8_t mode = s_pending_mode;
        s_pending_mode = 0;
        if (ezb_bdb_start_top_level_commissioning(mode) != EZB_ERR_NONE) {
            schedule_commissioning(mode, RETRY_US);
        }
    }

    uint8_t occupied = atomic_load(&s_motion) ? EZB_ZCL_OCCUPANCY_SENSING_OCCUPANCY_OCCUPIED
                                              : EZB_ZCL_OCCUPANCY_SENSING_OCCUPANCY_UNOCCUPIED;
    if (!ezb_bdb_dev_joined()) {
        last_occupancy = -1;
    } else if (occupied != last_occupancy) {
        // The coordinator can bind this cluster and configure attribute reporting.
        ezb_zcl_status_t status = ezb_zcl_set_attr_value(ENDPOINT, EZB_ZCL_CLUSTER_ID_OCCUPANCY_SENSING,
                                                         EZB_ZCL_CLUSTER_SERVER, EZB_ZCL_ATTR_OCCUPANCY_SENSING_OCCUPANCY_ID,
                                                         EZB_ZCL_STD_MANUF_CODE, &occupied, false);
        if (status == EZB_ZCL_STATUS_SUCCESS) last_occupancy = occupied;
    }
    esp_zigbee_lock_release();
}

static void zigbee_task(void *arg)
{
    const esp_zigbee_config_t config = {
        .device_config = {
            .device_type = EZB_NWK_DEVICE_TYPE_END_DEVICE,
            .zed_config = { .ed_timeout = EZB_NWK_ED_TIMEOUT_64MIN, .keep_alive = 4000 },
        },
        .platform_config = {
            .storage_partition_name = STORAGE,
            .radio_config = { .radio_mode = ESP_ZIGBEE_RADIO_MODE_NATIVE },
        },
    };
    esp_err_t err = esp_zigbee_init(&config);
    if (err == ESP_OK) {
        err = register_sensor();
        if (err == ESP_OK) err = esp_zigbee_err_to_esp(ezb_bdb_set_primary_channel_set(ALL_ZIGBEE_CHANNELS));
        if (err == ESP_OK) err = esp_zigbee_err_to_esp(ezb_app_signal_add_handler(on_signal));
        if (err == ESP_OK) err = esp_zigbee_start(false);
        if (err == ESP_OK) {
            const esp_timer_create_args_t timer_config = {
                .callback = update_sensor, .name = "occupancy", .skip_unhandled_events = true,
            };
            esp_timer_handle_t timer = NULL;
            err = esp_timer_create(&timer_config, &timer);
            if (err == ESP_OK) err = esp_timer_start_periodic(timer, 100000);
            if (err == ESP_OK) {
                ESP_LOGI(TAG, "Zigbee PIR endpoint %d ready", ENDPOINT);
                err = esp_zigbee_launch_mainloop();
                esp_timer_stop_blocking(timer, portMAX_DELAY);
            }
            if (timer) esp_timer_delete(timer);
        }
        esp_zigbee_deinit();
    }
    if (err != ESP_OK) ESP_LOGE(TAG, "Zigbee stopped: %s", esp_err_to_name(err));
    vTaskDelete(NULL);
}

void pir_zigbee_start(void)
{
    esp_err_t err = nvs_flash_init_partition(STORAGE);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Cannot open Zigbee storage: %s", esp_err_to_name(err));
        return;
    }
    err = board_radio_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Cannot configure board antenna: %s", esp_err_to_name(err));
        return;
    }
    if (xTaskCreate(zigbee_task, "pir_zigbee", 4096, NULL, 5, NULL) != pdPASS) {
        ESP_LOGE(TAG, "Could not start Zigbee task");
    }
}
