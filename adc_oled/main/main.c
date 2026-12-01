#include <stdio.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_log.h"
#include "board.h"
#include "oled.h"

#define ADC_MAX_COUNT 4095
#define ADC_SAMPLES 16
#define UPDATE_MS 100
#define INVALID_READING (-1)

static const char *TAG = "adc_oled";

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

static void draw_meter(const char *heading, int reading)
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
    int filled_width = reading * (bar_width - 2) / ADC_MAX_COUNT;
    oled_rect(bar_x + 1, bar_y + 1, filled_width, bar_height - 2, true);
}

void app_main(void)
{
    board_log_chip_info();
    esp_err_t err = oled_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "OLED initialization failed: %s", esp_err_to_name(err));
        return;
    }

    char heading[sizeof("ADC GPIO39")];
    snprintf(heading, sizeof(heading), "ADC GPIO%d", BOARD_ADC_GPIO);
    adc_oneshot_unit_handle_t adc;
    adc_channel_t channel;
    err = init_adc(&adc, &channel);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "ADC initialization on GPIO%d failed: %s", BOARD_ADC_GPIO, esp_err_to_name(err));
        draw_meter(heading, INVALID_READING);
        oled_show();
        return;
    }
    ESP_LOGI(TAG, "Sampling GPIO%d (12-bit raw ADC counts)", BOARD_ADC_GPIO);

    int displayed = INVALID_READING;
    bool frame_valid = false;
    esp_err_t last_read_error = ESP_OK;
    esp_err_t last_write_error = ESP_OK;
    TickType_t wake = xTaskGetTickCount();
    while (true) {
        int reading = INVALID_READING;
        err = read_average(adc, channel, &reading);
        if (err != ESP_OK && err != last_read_error) {
            ESP_LOGW(TAG, "ADC read failed: %s", esp_err_to_name(err));
        }
        last_read_error = err;

        if (!frame_valid || reading != displayed) {
            draw_meter(heading, reading);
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
