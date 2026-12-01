#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "board.h"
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
static void boot_intro(void)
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
        oled_show();
        delay_ms(INTRO_FRAME_MS);
    }

    const char *title = "ESP32";
    const char *sub = "OLED OK";
    oled_clear();
    oled_rect(0, 0, OLED_WIDTH, OLED_HEIGHT, false);
    oled_text((OLED_WIDTH - oled_text_width(title, 3)) / 2, 12, title, 3);  // 21 px tall
    oled_text((OLED_WIDTH - oled_text_width(sub, 1)) / 2, 44, sub, 1);
    oled_show();
    delay_ms(2000);
}

void app_main(void)
{
    ESP_LOGI(TAG, "OLED demo");
    board_log_chip_info();
    board_leds_init();

    if (oled_init() != ESP_OK) {
        // Visible error: fast-blink the LEDs forever (details are in the log above).
        for (bool on = true;; on = !on) {
            board_leds_set(on);
            delay_ms(100);
        }
    }

    ESP_LOGI(TAG, "Boot intro");
    boot_intro();

    // Leave black in display RAM, then switch white/black with the SSD1306
    // "entire display on" command: instant, no frame transfer, no visible paint.
    oled_clear();
    oled_show();
    ESP_LOGI(TAG, "Flashing white/black every %d ms", FLASH_MS);
    for (bool white = true;; white = !white) {
        oled_all_on(white);
        board_leds_set(white);   // LED follows the screen as a cross-check
        ESP_LOGI(TAG, "%s", white ? "white" : "black");
        delay_ms(FLASH_MS);
    }
}
