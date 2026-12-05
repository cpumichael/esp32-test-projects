#include <stdio.h>
#include <string.h>
#include "driver/gpio.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_log.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "board.h"
#include "oled.h"

#define ADC_RAW_MAX 4095
#define CALIBRATED_MAX 4096
#define ADC_SAMPLES 16
#define CALIBRATION_SAMPLES 100
#define CALIBRATION_SAMPLE_DELAY_MS 10
#define BUTTON_DEBOUNCE_MS 30
#define UPDATE_MS 100
#define INVALID_READING (-1)
#define CALIBRATION_VERSION 1
#define NVS_NAMESPACE "adc_oled"
#define NVS_KEY "calibration"

static const char *TAG = "adc_oled";

typedef struct {
    uint32_t version;
    int32_t low;
    int32_t high;
} calibration_record_t;

typedef struct {
    int low;
    int high;
} calibration_t;

static calibration_t s_calibration;
static bool s_calibrated;
static bool s_nvs_ready;

static esp_err_t init_adc(adc_oneshot_unit_handle_t *adc, adc_channel_t *channel)
{
    adc_unit_t unit;
    esp_err_t err = adc_oneshot_io_to_channel(BOARD_ADC_GPIO, &unit, channel);
    if (err != ESP_OK) return err;

    const adc_oneshot_unit_init_cfg_t unit_config = { .unit_id = unit };
    err = adc_oneshot_new_unit(&unit_config, adc);
    if (err != ESP_OK) return err;

    const adc_oneshot_chan_cfg_t channel_config = {
        .atten = ADC_ATTEN_DB_12,
        .bitwidth = ADC_BITWIDTH_12,
    };
    err = adc_oneshot_config_channel(*adc, *channel, &channel_config);
    if (err != ESP_OK) adc_oneshot_del_unit(*adc);
    return err;
}

static esp_err_t read_average(adc_oneshot_unit_handle_t adc, adc_channel_t channel, int *reading)
{
    int sum = 0;
    for (int i = 0; i < ADC_SAMPLES; i++) {
        int sample;
        esp_err_t err = adc_oneshot_read(adc, channel, &sample);
        if (err != ESP_OK) return err;
        sum += sample;
    }
    *reading = (sum + ADC_SAMPLES / 2) / ADC_SAMPLES;
    return ESP_OK;
}

static void load_calibration(void)
{
    esp_err_t err = nvs_flash_init();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "NVS initialization failed: %s", esp_err_to_name(err));
        return;
    }
    s_nvs_ready = true;

    nvs_handle_t handle;
    err = nvs_open(NVS_NAMESPACE, NVS_READONLY, &handle);
    if (err == ESP_ERR_NVS_NOT_FOUND) return;
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Could not open calibration storage: %s", esp_err_to_name(err));
        return;
    }

    calibration_record_t record;
    size_t size = sizeof(record);
    err = nvs_get_blob(handle, NVS_KEY, &record, &size);
    nvs_close(handle);
    if (err == ESP_ERR_NVS_NOT_FOUND) return;
    if (err != ESP_OK || size != sizeof(record) ||
        record.version != CALIBRATION_VERSION ||
        record.low < 0 || record.high > ADC_RAW_MAX || record.low >= record.high) {
        ESP_LOGW(TAG, "Saved calibration is missing, unreadable, or invalid");
        return;
    }

    s_calibration = (calibration_t){ .low = record.low, .high = record.high };
    s_calibrated = true;
    ESP_LOGI(TAG, "Loaded ADC calibration low=%d high=%d", record.low, record.high);
}

static esp_err_t save_calibration(calibration_t calibration)
{
    if (!s_nvs_ready) return ESP_ERR_INVALID_STATE;

    const calibration_record_t record = {
        .version = CALIBRATION_VERSION,
        .low = calibration.low,
        .high = calibration.high,
    };
    nvs_handle_t handle;
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle);
    if (err != ESP_OK) return err;
    err = nvs_set_blob(handle, NVS_KEY, &record, sizeof(record));
    if (err == ESP_OK) err = nvs_commit(handle);
    nvs_close(handle);
    return err;
}

static int calibrated_reading(int raw)
{
    if (!s_calibrated) return raw;
    if (raw <= s_calibration.low) return 0;
    if (raw >= s_calibration.high) return CALIBRATED_MAX;

    const int span = s_calibration.high - s_calibration.low;
    const int position = raw - s_calibration.low;
    return (position * CALIBRATED_MAX + span / 2) / span;
}

static void draw_meter(const char *heading, int reading, int maximum)
{
    const bool tall = OLED_HEIGHT >= 64;
    const int bar_x = 4;
    const int bar_width = OLED_WIDTH - 2 * bar_x;
    const int bar_height = tall ? 12 : 6;
    const int bar_y = OLED_HEIGHT - bar_height - (tall ? 5 : 1);

    oled_clear();
    oled_text((OLED_WIDTH - oled_text_width(heading, 1)) / 2, tall ? 4 : 0, heading, 1);
    oled_rect(bar_x, bar_y, bar_width, bar_height, false);

    if (reading == INVALID_READING) {
        const char *message = "ADC ERROR";
        oled_text((OLED_WIDTH - oled_text_width(message, 1)) / 2, tall ? 25 : 12, message, 1);
        return;
    }

    char text[12];
    snprintf(text, sizeof(text), "%d", reading);
    const int scale = tall ? 3 : 2;
    oled_text((OLED_WIDTH - oled_text_width(text, scale)) / 2, tall ? 18 : 9, text, scale);
    const int filled_width = reading * (bar_width - 2) / maximum;
    oled_rect(bar_x + 1, bar_y + 1, filled_width, bar_height - 2, true);
}

static void draw_message(const char *first, const char *second, const char *third)
{
    const char *lines[] = { first, second, third };
    const int line_height = 8;
    const int top = (OLED_HEIGHT - 3 * line_height) / 2;
    oled_clear();
    for (int i = 0; i < 3; i++) {
        const int x = (OLED_WIDTH - oled_text_width(lines[i], 1)) / 2;
        oled_text(x, top + i * line_height, lines[i], 1);
    }
    oled_show();
}

static bool wait_for_button_press(void)
{
    while (gpio_get_level(BOARD_ADC_CAL_BUTTON_GPIO) != 0) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    vTaskDelay(pdMS_TO_TICKS(BUTTON_DEBOUNCE_MS));
    return gpio_get_level(BOARD_ADC_CAL_BUTTON_GPIO) == 0;
}

static void wait_for_button_release(void)
{
    while (true) {
        while (gpio_get_level(BOARD_ADC_CAL_BUTTON_GPIO) == 0) {
            vTaskDelay(pdMS_TO_TICKS(10));
        }
        vTaskDelay(pdMS_TO_TICKS(BUTTON_DEBOUNCE_MS));
        if (gpio_get_level(BOARD_ADC_CAL_BUTTON_GPIO) != 0) return;
    }
}

static esp_err_t sample_endpoint(adc_oneshot_unit_handle_t adc, adc_channel_t channel,
                                 bool find_highest, int *endpoint)
{
    int selected = find_highest ? 0 : ADC_RAW_MAX;
    for (int i = 0; i < CALIBRATION_SAMPLES; i++) {
        int sample;
        esp_err_t err = adc_oneshot_read(adc, channel, &sample);
        if (err != ESP_OK) return err;
        if ((find_highest && sample > selected) || (!find_highest && sample < selected)) {
            selected = sample;
        }
        vTaskDelay(pdMS_TO_TICKS(CALIBRATION_SAMPLE_DELAY_MS));
    }
    *endpoint = selected;
    return ESP_OK;
}

static void run_calibration(adc_oneshot_unit_handle_t adc, adc_channel_t channel)
{
    wait_for_button_release();
    if (!s_nvs_ready) {
        draw_message("Calibration storage", "is unavailable", "Check NVS");
        vTaskDelay(pdMS_TO_TICKS(1500));
        return;
    }

    draw_message("Move POT fully open", "100% then press", "button to set");
    if (!wait_for_button_press()) return;
    wait_for_button_release();
    draw_message("Sampling 100%...", "", "");
    int high;
    esp_err_t err = sample_endpoint(adc, channel, true, &high);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "ADC sampling failed at 100%%: %s", esp_err_to_name(err));
        draw_message("ADC read error", "Calibration", "cancelled");
        vTaskDelay(pdMS_TO_TICKS(1500));
        return;
    }

    draw_message("Move POT fully", "closed - 0% then", "press button to set");
    if (!wait_for_button_press()) return;
    wait_for_button_release();
    draw_message("Sampling 0%...", "", "");
    int low;
    err = sample_endpoint(adc, channel, false, &low);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "ADC sampling failed at 0%%: %s", esp_err_to_name(err));
        draw_message("ADC read error", "Calibration", "cancelled");
        vTaskDelay(pdMS_TO_TICKS(1500));
        return;
    }
    if (low >= high) {
        ESP_LOGW(TAG, "Calibration endpoints invalid: low=%d high=%d", low, high);
        draw_message("Calibration range", "invalid", "Previous saved");
        vTaskDelay(pdMS_TO_TICKS(1500));
        return;
    }

    const calibration_t calibration = { .low = low, .high = high };
    err = save_calibration(calibration);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Could not save calibration: %s", esp_err_to_name(err));
        draw_message("Could not save", "calibration", "Previous saved");
        vTaskDelay(pdMS_TO_TICKS(1500));
        return;
    }

    s_calibration = calibration;
    s_calibrated = true;
    ESP_LOGI(TAG, "Saved ADC calibration low=%d high=%d", low, high);
    draw_message("Calibration saved", "0 to 4096", "Ready");
    vTaskDelay(pdMS_TO_TICKS(1000));
}

void app_main(void)
{
    board_log_chip_info();
    esp_err_t err = oled_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "OLED initialization failed: %s", esp_err_to_name(err));
        return;
    }

    char heading[sizeof("ADC GPIO39 CAL")];
    snprintf(heading, sizeof(heading), "ADC GPIO%d%s", BOARD_ADC_GPIO,
             BOARD_ADC_CAL_BUTTON_GPIO >= 0 ? " CAL" : "");
    adc_oneshot_unit_handle_t adc;
    adc_channel_t channel;
    err = init_adc(&adc, &channel);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "ADC initialization on GPIO%d failed: %s", BOARD_ADC_GPIO, esp_err_to_name(err));
        draw_meter(heading, INVALID_READING, ADC_RAW_MAX);
        oled_show();
        return;
    }

    if (BOARD_ADC_CAL_BUTTON_GPIO >= 0) {
        gpio_reset_pin(BOARD_ADC_CAL_BUTTON_GPIO);
        gpio_set_direction(BOARD_ADC_CAL_BUTTON_GPIO, GPIO_MODE_INPUT);
        gpio_pullup_en(BOARD_ADC_CAL_BUTTON_GPIO);
    }
    load_calibration();
    ESP_LOGI(TAG, "Sampling GPIO%d (12-bit raw ADC counts)", BOARD_ADC_GPIO);

    int displayed = INVALID_READING;
    bool frame_valid = false;
    esp_err_t last_read_error = ESP_OK;
    esp_err_t last_write_error = ESP_OK;
    TickType_t wake = xTaskGetTickCount();
    while (true) {
        if (BOARD_ADC_CAL_BUTTON_GPIO >= 0 && gpio_get_level(BOARD_ADC_CAL_BUTTON_GPIO) == 0) {
            vTaskDelay(pdMS_TO_TICKS(BUTTON_DEBOUNCE_MS));
            if (gpio_get_level(BOARD_ADC_CAL_BUTTON_GPIO) == 0) {
                ESP_LOGI(TAG, "Entering ADC calibration");
                run_calibration(adc, channel);
                displayed = INVALID_READING;
                frame_valid = false;
                wake = xTaskGetTickCount();
                continue;
            }
        }

        int raw = INVALID_READING;
        err = read_average(adc, channel, &raw);
        if (err != ESP_OK && err != last_read_error) {
            ESP_LOGW(TAG, "ADC read failed: %s", esp_err_to_name(err));
        }
        last_read_error = err;
        int reading = err == ESP_OK ? calibrated_reading(raw) : INVALID_READING;
        int maximum = s_calibrated ? CALIBRATED_MAX : ADC_RAW_MAX;

        if (!frame_valid || reading != displayed) {
            draw_meter(heading, reading, maximum);
            err = oled_show();
            if (err != ESP_OK && err != last_write_error) {
                ESP_LOGW(TAG, "OLED update failed: %s", esp_err_to_name(err));
            }
            last_write_error = err;
            frame_valid = err == ESP_OK;
            displayed = reading;
        }

        vTaskDelayUntil(&wake, pdMS_TO_TICKS(UPDATE_MS));
    }
}
