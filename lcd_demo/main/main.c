#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "board.h"
#include "lcd.h"
#include "touch.h"

static const char *TAG = "lcd_demo";

#define BOOT_BUTTON_GPIO 0   // the BOOT button doubles as a GPIO after boot; clears the screen
#define POLL_MS          20
#define DOT_R            6

static void delay_ms(int ms)
{
    vTaskDelay(pdMS_TO_TICKS(ms));
}

static void center_text(int y, const char *s, int scale, uint16_t fg, uint16_t bg)
{
    lcd_text((lcd_width() - lcd_text_width(s, scale)) / 2, y, s, scale, fg, bg);
}

// Time the drawing primitives (shows on screen as a few flashes before the intro).
static void benchmark(void)
{
    static const uint16_t colors[] = { LCD_RED, LCD_GREEN, LCD_BLUE, LCD_BLACK };
    const int n = sizeof(colors) / sizeof(colors[0]);
    int64_t t = esp_timer_get_time();
    for (int i = 0; i < n; i++) lcd_fill(colors[i]);
    lcd_flush();
    int64_t fill_us = (esp_timer_get_time() - t) / n;

    t = esp_timer_get_time();
    for (int i = 0; i < 100; i++) lcd_rect(150, 110, 12, 12, colors[i % n]);
    lcd_flush();
    int64_t dot_us = (esp_timer_get_time() - t) / 100;

    t = esp_timer_get_time();
    for (int i = 0; i < 10; i++) lcd_text(4, 20, "ABCDEFGHIJKLMNOPQRSTUVWXYZ", 2, LCD_WHITE, LCD_BLACK);
    lcd_flush();
    int64_t text2_us = (esp_timer_get_time() - t) / 10;

    t = esp_timer_get_time();
    for (int i = 0; i < 10; i++) lcd_text(40, 60, "FNK0104B", 5, LCD_YELLOW, LCD_BLACK);
    lcd_flush();
    int64_t text5_us = (esp_timer_get_time() - t) / 10;

    ESP_LOGI(TAG, "Benchmark: fill %" PRId64 " us (%.1f fps), 12x12 rect %" PRId64 " us, "
             "26 chars x2 %" PRId64 " us, 8 chars x5 %" PRId64 " us",
             fill_us, 1e6 / fill_us, dot_us, text2_us, text5_us);
}

// Intro: labelled colour bars (checks colour order and inversion), then a title card.
static void intro(void)
{
    static const struct { const char *name; uint16_t color, text; } bars[] = {
        { "RED",   LCD_RED,   LCD_WHITE },
        { "GREEN", LCD_GREEN, LCD_BLACK },
        { "BLUE",  LCD_BLUE,  LCD_WHITE },
        { "WHITE", LCD_WHITE, LCD_BLACK },
        { "BLACK", LCD_BLACK, LCD_WHITE },
    };
    const int n = sizeof(bars) / sizeof(bars[0]);
    const int w = lcd_width() / n;
    for (int i = 0; i < n; i++) {
        int x = i * w;
        lcd_rect(x, 0, w, lcd_height(), bars[i].color);
        lcd_text(x + (w - lcd_text_width(bars[i].name, 2)) / 2, lcd_height() / 2 - 7,
                 bars[i].name, 2, bars[i].text, bars[i].color);
    }
    // Top-left marker: if this "TOP LEFT" isn't at the top left, the rotation/mirror is off.
    lcd_text(4, 4, "TOP LEFT", 1, LCD_WHITE, LCD_RED);
    delay_ms(2500);

    lcd_fill(LCD_BLACK);
    lcd_frame(0, 0, lcd_width(), lcd_height(), 3, LCD_CYAN);
    center_text(60, "FNK0104B", 5, LCD_YELLOW, LCD_BLACK);
    center_text(120, "ILI9341 320x240", 2, LCD_WHITE, LCD_BLACK);
    center_text(150, "FT6336U touch", 2, LCD_WHITE, LCD_BLACK);
    center_text(200, "touch the screen", 2, LCD_GREEN, LCD_BLACK);
}

static void touch_screen_ready(void)
{
    lcd_fill(LCD_BLACK);
    lcd_frame(0, 0, lcd_width(), lcd_height(), 1, LCD_GREY);
    lcd_text(6, lcd_height() - 12, "draw with your finger - BOOT button clears", 1, LCD_GREY, LCD_BLACK);
}

static void draw_stroke(int from_x, int from_y, int x, int y, uint16_t color)
{
    int dx = x - from_x;
    int dy = y - from_y;
    int distance = abs(dx) > abs(dy) ? abs(dx) : abs(dy);
    // Space stamps at most one brush radius apart so diagonal strokes overlap too.
    int steps = (distance + DOT_R - 1) / DOT_R;
    for (int i = 1; i <= steps; i++) {
        int stamp_x = from_x + dx * i / steps;
        int stamp_y = from_y + dy * i / steps;
        lcd_rect(stamp_x - DOT_R, stamp_y - DOT_R, 2 * DOT_R, 2 * DOT_R, color);
    }
}

void app_main(void)
{
    ESP_LOGI(TAG, "Built-in LCD + touch demo");
    board_log_chip_info();
    board_leds_init();

    if (lcd_init() != ESP_OK) {
        // No built-in LCD on this board (or init failed): fast-blink the LEDs.
        for (bool on = true;; on = !on) {
            board_leds_set(on);
            delay_ms(100);
        }
    }

    bool have_touch = touch_init() == ESP_OK;
    benchmark();
    intro();

    gpio_reset_pin(BOOT_BUTTON_GPIO);
    gpio_set_direction(BOOT_BUTTON_GPIO, GPIO_MODE_INPUT);
    gpio_pullup_en(BOOT_BUTTON_GPIO);

    if (!have_touch) {
        center_text(200, "touch not found", 2, LCD_RED, LCD_BLACK);
        ESP_LOGE(TAG, "Touch unavailable; showing the intro only");
        return;
    }

    // Wait for the first touch on the title card, then switch to the drawing screen.
    int x, y, rx, ry;
    while (!touch_read(&x, &y, &rx, &ry)) {
        delay_ms(POLL_MS);
    }
    int64_t start_us = esp_timer_get_time();
    touch_screen_ready();
    ESP_LOGI(TAG, "Canvas clear and frame: %" PRId64 " us", esp_timer_get_time() - start_us);

    static const uint16_t palette[] = { LCD_RED, LCD_GREEN, LCD_BLUE, LCD_YELLOW, LCD_CYAN, LCD_MAGENTA, LCD_WHITE };
    const int ncolors = sizeof(palette) / sizeof(palette[0]);
    int color = 0;
    bool down = false;
    bool label_timed = false;
    int last_x = 0, last_y = 0;
    char label[32];

    while (true) {
        if (gpio_get_level(BOOT_BUTTON_GPIO) == 0) {
            ESP_LOGI(TAG, "BOOT pressed: clearing");
            touch_screen_ready();
            down = false;
            board_leds_set(false);
            while (gpio_get_level(BOOT_BUTTON_GPIO) == 0) {
                delay_ms(POLL_MS);
            }
        }

        bool now = touch_read(&x, &y, &rx, &ry);
        if (now && (!down || x != last_x || y != last_y)) {
            if (!down) {
                color = (color + 1) % ncolors;
                board_leds_set(true);
                ESP_LOGI(TAG, "Touch down at screen (%d, %d), raw (%d, %d)", x, y, rx, ry);
                lcd_rect(x - DOT_R, y - DOT_R, 2 * DOT_R, 2 * DOT_R, palette[color]);
            } else {
                draw_stroke(last_x, last_y, x, y, palette[color]);
            }
            snprintf(label, sizeof(label), "x=%3d y=%3d", x, y);
            if (!label_timed) start_us = esp_timer_get_time();
            lcd_text(6, 6, label, 2, LCD_WHITE, LCD_BLACK);
            if (!label_timed) {
                ESP_LOGI(TAG, "Coordinate label: %" PRId64 " us", esp_timer_get_time() - start_us);
                label_timed = true;
            }
            last_x = x;
            last_y = y;
        } else if (!now && down) {
            board_leds_set(false);
            ESP_LOGI(TAG, "Touch up at screen (%d, %d)", last_x, last_y);
        }
        down = now;
        delay_ms(POLL_MS);
    }
}
