#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "board.h"
#include "font5x7.h"
#include "oled.h"

static const char *TAG = "oled_demo";

#define INTRO_FRAMES   16
#define INTRO_FRAME_MS 50
#define FLASH_MS       1000

static void delay_ms(int ms)
{
    vTaskDelay(pdMS_TO_TICKS(ms));
}

// Boot intro: a rectangle zooms out from the centre to the screen border,
// then "ESP32 / OLED OK" appears inside the border.
static esp_err_t boot_intro(void)
{
    for (int i = 1; i <= INTRO_FRAMES; i++) {
        int w = OLED_WIDTH * i / INTRO_FRAMES;
        int h = OLED_HEIGHT * i / INTRO_FRAMES;
        oled_clear();
        oled_rect((OLED_WIDTH - w) / 2, (OLED_HEIGHT - h) / 2, w, h, false);
        if (i > 4) {  // a second, smaller trailing box for some depth
            int w2 = OLED_WIDTH * (i - 4) / INTRO_FRAMES;
            int h2 = OLED_HEIGHT * (i - 4) / INTRO_FRAMES;
            oled_rect((OLED_WIDTH - w2) / 2, (OLED_HEIGHT - h2) / 2, w2, h2, false);
        }
        esp_err_t err = oled_show();
        if (err != ESP_OK) return err;
        delay_ms(INTRO_FRAME_MS);
    }

    const char *title = "ESP32";
    const char *sub = "OLED OK";
    int scale = OLED_HEIGHT == 32 ? 2 : 3;
    while (scale > 1 && oled_text_width(title, scale) > OLED_WIDTH - 2) scale--;
    const int gap = OLED_HEIGHT == 32 ? 4 : 11;
    const int subtitle_offset = FONT5X7_H * scale + gap;
    const int top = (OLED_HEIGHT - subtitle_offset - FONT5X7_H) / 2;
    oled_clear();
    oled_rect(0, 0, OLED_WIDTH, OLED_HEIGHT, false);
    oled_text((OLED_WIDTH - oled_text_width(title, scale)) / 2, top, title, scale);
    oled_text((OLED_WIDTH - oled_text_width(sub, 1)) / 2, top + subtitle_offset, sub, 1);
    esp_err_t err = oled_show();
    if (err != ESP_OK) return err;
    delay_ms(2000);
    return ESP_OK;
}

static esp_err_t run_demo(void)
{
    esp_err_t err = oled_init();
    if (err != ESP_OK) return err;

    ESP_LOGI(TAG, "Boot intro");
    err = boot_intro();
    if (err != ESP_OK) return err;

    // Leave black in display RAM, then switch white/black with the SSD1306
    // "entire display on" command: instant, no frame transfer, no visible paint.
    oled_clear();
    err = oled_show();
    if (err != ESP_OK) return err;
    ESP_LOGI(TAG, "Flashing white/black every %d ms", FLASH_MS);
    for (bool white = true;; white = !white) {
        err = oled_all_on(white);
        if (err != ESP_OK) return err;
        board_leds_set(white);   // LED follows the screen as a cross-check
        ESP_LOGI(TAG, "%s", white ? "white" : "black");
        delay_ms(FLASH_MS);
    }
}

void app_main(void)
{
    ESP_LOGI(TAG, "OLED demo");
    board_log_chip_info();
    board_leds_init();

    const esp_err_t err = run_demo();
    ESP_LOGE(TAG, "OLED demo stopped: %s", esp_err_to_name(err));
    for (bool on = true;; on = !on) {
        board_leds_set(on);
        delay_ms(100);
    }
}
