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

static void draw_stroke(int from_x, int from_y, int x, int y, uint16_t color);

typedef struct {
    int64_t us;
    uint32_t windows;
} draw_timing_t;

static draw_timing_t start_timing(void)
{
    return (draw_timing_t){ esp_timer_get_time(), lcd_window_count() };
}

static bool flush_display(void)
{
    esp_err_t err = lcd_flush();
    if (err == ESP_OK) return true;
    ESP_LOGE(TAG, "Display update failed: %s", esp_err_to_name(err));
    return false;
}

static void log_draw_time(const char *label, draw_timing_t start, int samples)
{
    ESP_LOGI(TAG, "%s: %" PRId64 " us/sample, %" PRIu32 " windows / %d samples",
             label, (esp_timer_get_time() - start.us) / samples, lcd_window_count() - start.windows, samples);
}

// Present each sample so both modes draw the same number of visible updates.
static bool benchmark(const char *mode)
{
    ESP_LOGI(TAG, "Benchmark mode: %s", mode);
    static const uint16_t colors[] = { LCD_RED, LCD_GREEN, LCD_BLUE, LCD_BLACK };
    const int n = sizeof(colors) / sizeof(colors[0]);
    draw_timing_t start = start_timing();
    for (int i = 0; i < n; i++) {
        lcd_fill(colors[i]);
        if (!flush_display()) return false;
    }
    log_draw_time("Benchmark full fill", start, n);

    start = start_timing();
    for (int i = 0; i < 100; i++) {
        lcd_rect(150, 110, 12, 12, colors[i % n]);
        if (!flush_display()) return false;
    }
    log_draw_time("Benchmark 12x12 rect", start, 100);

    start = start_timing();
    for (int i = 0; i < 10; i++) {
        lcd_text(4, 20, "ABCDEFGHIJKLMNOPQRSTUVWXYZ", 2, LCD_WHITE, LCD_BLACK);
        if (!flush_display()) return false;
    }
    log_draw_time("Benchmark 26 chars x2", start, 10);

    start = start_timing();
    for (int i = 0; i < 10; i++) {
        lcd_text(40, 60, "FNK0104B", 5, LCD_YELLOW, LCD_BLACK);
        if (!flush_display()) return false;
    }
    log_draw_time("Benchmark 8 chars x5", start, 10);

    static const struct { const char *label; int dx, dy; } strokes[] = {
        { "Benchmark horizontal stroke", 60, 0 },
        { "Benchmark vertical stroke", 0, 60 },
        { "Benchmark diagonal stroke", 60, 60 },
    };
    const int samples = 24;
    for (int i = 0; i < sizeof(strokes) / sizeof(strokes[0]); i++) {
        start = start_timing();
        for (int j = 0; j < samples; j++) {
            int x = 120 + j, y = 80 + j;
            draw_stroke(x, y, x + strokes[i].dx, y + strokes[i].dy, colors[j % n]);
            if (!flush_display()) return false;
        }
        log_draw_time(strokes[i].label, start, samples);
    }

    const int sprite_y = 190, sprite_size = 24, sprite_step = 6;
    int sprite_x = 20;
    lcd_rect(sprite_x, sprite_y, sprite_size, sprite_size, LCD_CYAN);
    if (!flush_display()) return false;
    start = start_timing();
    for (int i = 0; i < samples; i++) {
        lcd_rect(sprite_x, sprite_y, sprite_size, sprite_size, LCD_BLACK);
        sprite_x += sprite_step;
        lcd_rect(sprite_x, sprite_y, sprite_size, sprite_size, LCD_CYAN);
        if (!flush_display()) return false;
    }
    log_draw_time("Benchmark moving sprite", start, samples);
    return true;
}

// Intro: labelled colour bars (checks colour order and inversion), then a title card.
static bool intro(void)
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
    if (!flush_display()) return false;
    delay_ms(2500);

    lcd_fill(LCD_BLACK);
    lcd_frame(0, 0, lcd_width(), lcd_height(), 3, LCD_CYAN);
    center_text(60, "FNK0104B", 5, LCD_YELLOW, LCD_BLACK);
    center_text(120, "ILI9341 320x240", 2, LCD_WHITE, LCD_BLACK);
    center_text(150, "FT6336U touch", 2, LCD_WHITE, LCD_BLACK);
    center_text(200, "touch the screen", 2, LCD_GREEN, LCD_BLACK);
    return flush_display();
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
    if (steps == 0) return;

    int left = from_x + dx / steps - DOT_R;
    int top = from_y + dy / steps - DOT_R;
    int width = 2 * DOT_R, height = 2 * DOT_R;
    for (int i = 2; i <= steps; i++) {
        int stamp_x = from_x + dx * i / steps - DOT_R;
        int stamp_y = from_y + dy * i / steps - DOT_R;

        // Same row or column: overlapping stamps have a rectangular union.
        if (top == stamp_y && height == 2 * DOT_R) {
            int right = stamp_x + 2 * DOT_R;
            if (right < left + width) right = left + width;
            if (stamp_x < left) left = stamp_x;
            width = right - left;
        } else if (left == stamp_x && width == 2 * DOT_R) {
            int bottom = stamp_y + 2 * DOT_R;
            if (bottom < top + height) bottom = top + height;
            if (stamp_y < top) top = stamp_y;
            height = bottom - top;
        } else {
            lcd_rect(left, top, width, height, color);
            left = stamp_x;
            top = stamp_y;
            width = height = 2 * DOT_R;
        }
    }
    lcd_rect(left, top, width, height, color);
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
    if (!benchmark("direct")) return;
#if LCD_DEMO_FRAMEBUFFER
    esp_err_t err = lcd_enable_framebuffer();
    if (err == ESP_ERR_NO_MEM) {
        ESP_LOGW(TAG, "PSRAM framebuffer unavailable; using direct drawing");
    } else if (err != ESP_OK) {
        ESP_LOGE(TAG, "Framebuffer initialization failed: %s", esp_err_to_name(err));
        return;
    } else if (!flush_display() || !benchmark("PSRAM framebuffer")) {
        return;
    }
#endif
    if (!intro()) return;

    gpio_reset_pin(BOOT_BUTTON_GPIO);
    gpio_set_direction(BOOT_BUTTON_GPIO, GPIO_MODE_INPUT);
    gpio_pullup_en(BOOT_BUTTON_GPIO);

    if (!have_touch) {
        center_text(200, "touch not found", 2, LCD_RED, LCD_BLACK);
        flush_display();
        ESP_LOGE(TAG, "Touch unavailable; showing the intro only");
        return;
    }

    // Wait for the first touch on the title card, then switch to the drawing screen.
    int x, y, rx, ry;
    while (!touch_read(&x, &y, &rx, &ry)) {
        delay_ms(POLL_MS);
    }
    draw_timing_t start = start_timing();
    touch_screen_ready();
    if (!flush_display()) return;
    log_draw_time("Canvas clear and frame", start, 1);

    static const uint16_t palette[] = { LCD_RED, LCD_GREEN, LCD_BLUE, LCD_YELLOW, LCD_CYAN, LCD_MAGENTA, LCD_WHITE };
    const int ncolors = sizeof(palette) / sizeof(palette[0]);
    int color = 0;
    bool down = false;
    bool first_update = true;
    int last_x = 0, last_y = 0;
    char label[32];

    while (true) {
        if (gpio_get_level(BOOT_BUTTON_GPIO) == 0) {
            ESP_LOGI(TAG, "BOOT pressed: clearing");
            touch_screen_ready();
            if (!flush_display()) return;
            down = false;
            board_leds_set(false);
            while (gpio_get_level(BOOT_BUTTON_GPIO) == 0) {
                delay_ms(POLL_MS);
            }
        }

        bool now = touch_read(&x, &y, &rx, &ry);
        if (now && (!down || x != last_x || y != last_y)) {
            if (first_update) start = start_timing();
            if (!down) {
                color = (color + 1) % ncolors;
                board_leds_set(true);
                ESP_LOGI(TAG, "Touch down at screen (%d, %d), raw (%d, %d)", x, y, rx, ry);
                lcd_rect(x - DOT_R, y - DOT_R, 2 * DOT_R, 2 * DOT_R, palette[color]);
            } else {
                draw_stroke(last_x, last_y, x, y, palette[color]);
            }
            snprintf(label, sizeof(label), "x=%3d y=%3d", x, y);
            lcd_text(6, 6, label, 2, LCD_WHITE, LCD_BLACK);
            if (!flush_display()) return;
            if (first_update) {
                log_draw_time("First touch update", start, 1);
                first_update = false;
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
