#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "jpeg_decoder.h"
#include "board.h"
#include "lcd.h"
#include "power.h"
#include "font_subpixel.h"
#include "touch.h"
#include "homeassistant.h"
#include "settings.h"
#include "sysstats.h"
#include "web.h"
#include "ui_stats.h"
#include "wifi.h"

static const char *TAG = "lcd_demo";
extern const uint8_t cosmic_cliffs_start[] asm("_binary_cosmic_cliffs_jpg_start");
extern const uint8_t cosmic_cliffs_end[] asm("_binary_cosmic_cliffs_jpg_end");

#define BOOT_BUTTON_GPIO 0   // the BOOT button doubles as a GPIO after boot; clears the screen
#define POLL_MS          20
#define DOT_R            6
#define SWIPE_MIN_PX     42
#define TAP_SLOP_PX      12
#define HOME_TAP_SLOP_PX 20   // Home rows are tall and far apart; light taps drift
#define GALLERY_BUTTON_W 60
#define GALLERY_BUTTON_H 25

static void delay_ms(int ms)
{
    vTaskDelay(pdMS_TO_TICKS(ms));
}

// After a read error, ignore further down samples until the controller confirms release.
// Every finger-down sample is user interaction for the power component.
static touch_state_t poll_gesture(int *x, int *y, int *raw_x, int *raw_y)
{
    static bool cancelled;
    ui_stage("touch");
    int64_t sample = esp_timer_get_time();
    const touch_state_t state = touch_poll(x, y, raw_x, raw_y);
    ui_sample(sample, state == TOUCH_DOWN, state == TOUCH_ERROR);
    ui_stage("dispatch");
    if (state == TOUCH_ERROR) cancelled = true;
    if (state == TOUCH_UP) cancelled = false;
    if (state == TOUCH_DOWN) power_activity();
    return cancelled ? TOUCH_ERROR : state;
}

// ---- Waiting for input without keeping the chip awake ----

#define IDLE_WAKE_MS      30000   // idle: longest block without an event (a safety net)
#define HOME_IDLE_WAKE_MS 5000    // idle on Home: also notice Wi-Fi changes that HA doesn't report
#define IDLE_POLL_MS      200     // idle without a touch interrupt: slow polling

// Given by the touch INT and BOOT ISRs and by Home Assistant state changes.
static SemaphoreHandle_t s_ui_event;
static bool s_boot_irq;

static void ui_event_from_isr(void *arg)
{
    BaseType_t woken = pdFALSE;
    xSemaphoreGiveFromISR(s_ui_event, &woken);
    if (woken) portYIELD_FROM_ISR();
}

static void ui_event(void *arg)
{
    xSemaphoreGive(s_ui_event);
}

static void boot_isr(void *arg)
{
    gpio_intr_disable(BOOT_BUTTON_GPIO);   // level interrupt: masked until wait_input arms it
    ui_event_from_isr(arg);
}

// Pause between input polls. Interactive: POLL_MS, as before. Idle: block until the touch
// interrupt (and BOOT, if asked), a Home Assistant change or idle_ms, so FreeRTOS can enter
// automatic light sleep. The caller then polls touch as usual, so the touch that ends the
// wait is processed normally rather than swallowed as a wakeup.
static void wait_input(int idle_ms, bool boot_button)
{
    if (!power_is_idle() || !s_ui_event) {
        delay_ms(POLL_MS);
        return;
    }
    if (!touch_irq_ready()) {
        delay_ms(IDLE_POLL_MS);
        return;
    }
    touch_irq_arm();   // fires at once if the finger is already down
    if (boot_button && s_boot_irq) gpio_intr_enable(BOOT_BUTTON_GPIO);
    ui_stage("idle_wait");
    xSemaphoreTake(s_ui_event, pdMS_TO_TICKS(idle_ms));
    if (boot_button && s_boot_irq) gpio_intr_disable(BOOT_BUTTON_GPIO);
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
    ui_stage("present");
    esp_err_t err = lcd_flush();
    if (err == ESP_OK) {
        ui_presented();
        ui_stage("dispatch");
        return true;
    }
    ui_stage("display_failed");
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

    start = start_timing();
    for (int i = 0; i < 10; i++) {
        lcd_text_font(4, 20, "The quick brown fox jumps", &font_atkinson16, LCD_WHITE, LCD_BLACK);
        if (!flush_display()) return false;
    }
    log_draw_time("Benchmark atkinson16 25 chars", start, 10);

    // The same string in the mono font and each subpixel font (RGB4 glyph data, per-channel blend).
    static const struct { const char *label; const font_t *font; } subpixel_fonts[] = {
        { "Benchmark atkinson16 mono 25 chars", &font_atkinson16_mono },
        { "Benchmark atkinson16 lcd_rgb 25 chars", &font_atkinson16_lcd_rgb },
        { "Benchmark atkinson16 lcd_bgr 25 chars", &font_atkinson16_lcd_bgr },
        { "Benchmark atkinson16 lcdv_rgb 25 chars", &font_atkinson16_lcdv_rgb },
        { "Benchmark atkinson16 lcdv_bgr 25 chars", &font_atkinson16_lcdv_bgr },
    };
    for (int f = 0; f < sizeof(subpixel_fonts) / sizeof(subpixel_fonts[0]); f++) {
        start = start_timing();
        for (int i = 0; i < 10; i++) {
            lcd_text_font(4, 20, "The quick brown fox jumps", subpixel_fonts[f].font, LCD_WHITE, LCD_BLACK);
            if (!flush_display()) return false;
        }
        log_draw_time(subpixel_fonts[f].label, start, 10);
    }

    start = start_timing();
    for (int i = 0; i < 10; i++) {
        lcd_text_font(40, 60, "100%", &font_atkinson_bold40, LCD_YELLOW, LCD_BLACK);
        if (!flush_display()) return false;
    }
    log_draw_time("Benchmark atkinson bold40 4 chars", start, 10);

    start = start_timing();
    for (int i = 0; i < 10; i++) {
        lcd_round_rect(100, 120, 92, 36, 18, colors[i % n], LCD_BLACK);
        if (!flush_display()) return false;
    }
    log_draw_time("Benchmark 92x36 pill", start, 10);

    start = start_timing();
    for (int i = 0; i < 10; i++) {
        lcd_round_box(100, 120, 92, 36, 8, 2, LCD_CYAN, colors[i % n], LCD_BLACK);
        if (!flush_display()) return false;
    }
    log_draw_time("Benchmark 92x36 bordered box", start, 10);

    start = start_timing();
    for (int i = 0; i < 10; i++) {
        const int kx = 40 + i * 24;
        const lcd_shape_t slider[] = {
            { 24, 196, 272, 8, 4, LCD_GREY },
            { 24, 196, kx - 24, 8, 4, LCD_CYAN },
            { kx - 11, 189, 22, 22, 11, LCD_WHITE },
        };
        lcd_round_layers(17, 188, 286, 24, LCD_BLACK, slider, 3);
        if (!flush_display()) return false;
    }
    log_draw_time("Benchmark slider strip 286x24", start, 10);
    return true;
}

// Intro: labelled color bars (checks color order and inversion), then a title card.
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

static esp_err_t show_photo(void)
{
    const int width = lcd_width(), height = lcd_height();
    const size_t frame_bytes = (size_t)width * height * sizeof(uint16_t);
    uint16_t *pixels = malloc(frame_bytes);
    if (!pixels) return ESP_ERR_NO_MEM;

    esp_jpeg_image_cfg_t image = {
        .indata = (uint8_t *)cosmic_cliffs_start,
        .indata_size = cosmic_cliffs_end - cosmic_cliffs_start,
        .outbuf = (uint8_t *)pixels,
        .outbuf_size = frame_bytes,
        .out_format = JPEG_IMAGE_FORMAT_RGB565,
        .out_scale = JPEG_IMAGE_SCALE_0,
        .flags.swap_color_bytes = 1,
    };
    esp_jpeg_image_output_t output;
    esp_err_t err = esp_jpeg_decode(&image, &output);
    if (err == ESP_OK) {
        if (output.width != width || output.height != height || output.output_len != frame_bytes) {
            err = ESP_ERR_INVALID_SIZE;
        } else {
            err = lcd_draw_rgb565_frame(pixels, frame_bytes);
        }
    }
    free(pixels);
    return err;
}

static esp_err_t show_gradients(void)
{
    const int width = lcd_width(), height = lcd_height();
    const size_t frame_bytes = (size_t)width * height * sizeof(uint16_t);
    uint16_t *pixels = malloc(frame_bytes);
    if (!pixels) return ESP_ERR_NO_MEM;

    for (int y = 0; y < height; y++) {
        for (int x = 0; x < width; x++) {
            int dx = x - width / 2, dy = y - height / 2;
            unsigned ring = ((dx * dx + dy * dy) >> 6) & 31;
            unsigned shade = ring < 16 ? ring + 16 : 47 - ring;
            uint16_t color = LCD_RGB((x * 255 / (width - 1)) * shade / 31,
                                    (y * 255 / (height - 1)) * shade / 31,
                                    (255 - x * 255 / (width - 1)) * shade / 31);
            pixels[y * width + x] = __builtin_bswap16(color);
        }
    }
    esp_err_t err = lcd_draw_rgb565_frame(pixels, frame_bytes);
    free(pixels);
    return err;
}


// ---- Themes: color sets shared by the Widgets, Fonts and Themes pages ----

typedef struct {
    const char *name;
    uint16_t bg;         // page background
    uint16_t surface;    // status bar, cards, neutral buttons
    uint16_t text;
    uint16_t dim;        // secondary text
    uint16_t accent;     // primary buttons, slider fill, toggles
    uint16_t on_accent;  // text on accent
    uint16_t track;      // slider track, separators, borders
} theme_t;

static const theme_t THEMES[] = {
    { "Midnight",  LCD_RGB(14, 18, 30),  LCD_RGB(32, 40, 64),    LCD_WHITE,              LCD_RGB(150, 156, 170),
                   LCD_RGB(0, 170, 255), LCD_BLACK,              LCD_RGB(60, 66, 84) },
    { "Light",     LCD_RGB(236, 239, 244), LCD_RGB(255, 255, 255), LCD_RGB(20, 24, 32),  LCD_RGB(96, 104, 118),
                   LCD_RGB(0, 110, 220), LCD_WHITE,              LCD_RGB(196, 202, 212) },
    { "Graphite",  LCD_RGB(22, 22, 22),  LCD_RGB(46, 46, 46),    LCD_RGB(235, 235, 235), LCD_RGB(150, 150, 150),
                   LCD_RGB(255, 140, 0), LCD_BLACK,              LCD_RGB(80, 80, 80) },
    { "Ocean",     LCD_RGB(0, 43, 54),   LCD_RGB(7, 54, 66),     LCD_RGB(238, 232, 213), LCD_RGB(147, 161, 161),
                   LCD_RGB(42, 161, 152), LCD_BLACK,             LCD_RGB(88, 110, 117) },
    { "Rose",      LCD_RGB(30, 20, 28),  LCD_RGB(58, 38, 54),    LCD_RGB(250, 235, 245), LCD_RGB(184, 152, 172),
                   LCD_RGB(255, 90, 140), LCD_BLACK,             LCD_RGB(92, 62, 82) },
    { "Terminal",  LCD_BLACK,            LCD_RGB(0, 36, 12),     LCD_RGB(60, 255, 120),  LCD_RGB(0, 160, 70),
                   LCD_RGB(0, 220, 90),  LCD_BLACK,              LCD_RGB(0, 72, 30) },
    { "Amber",     LCD_BLACK,            LCD_RGB(44, 28, 0),     LCD_RGB(255, 176, 0),   LCD_RGB(176, 112, 0),
                   LCD_RGB(255, 176, 0), LCD_BLACK,              LCD_RGB(84, 54, 0) },
    { "Contrast",  LCD_BLACK,            LCD_RGB(32, 32, 32),    LCD_WHITE,              LCD_RGB(210, 210, 210),
                   LCD_RGB(255, 214, 0), LCD_BLACK,              LCD_RGB(110, 110, 110) },
};
#define THEME_COUNT ((int)(sizeof(THEMES) / sizeof(THEMES[0])))
static int s_theme;
#define T (&THEMES[s_theme])

#define BTN_R       8        // corner radius for buttons and cards
#define PRESS_DARKEN 128     // pressed primary: accent mixed this much (of 255) toward black (50 %)
#define PRESS_TINT   72      // pressed secondary/neutral: fill mixed this much toward the accent

#define SLIDER_X    28
#define SLIDER_W    264
#define SLIDER_Y    100      // track centre
#define SLIDER_MIN  1        // brightness percent at the left end
#define KNOB_R      11
#define VALUE_RIGHT 304      // right edge of the brightness readout
#define VALUE_Y     28

// Persistent settings (components/settings). Only the user's slider choice is saved: screen
// sleep and wake go through lcd_sleep/lcd_backlight, which leave the brightness level alone.
enum { SET_BRIGHTNESS, SET_PM_AUTO, SET_IDLE_S, SET_COUNT };
static const settings_def_t SETTINGS[SET_COUNT] = {
    [SET_BRIGHTNESS] = { "brightness", SLIDER_MIN, 100, LCD_DEFAULT_BRIGHTNESS },
    [SET_PM_AUTO]    = { "pm_auto", 0, 1, CONFIG_POWER_AUTO_DEFAULT },
    [SET_IDLE_S]     = { "idle_s", 5, 3600, CONFIG_POWER_IDLE_TIMEOUT_S },
};

typedef struct { int x, y, w, h; } box_t;
static const box_t BTN_DRAW   = { 16, 124, 92, 36 };
static const box_t BTN_OK     = { 116, 124, 88, 36 };
static const box_t BTN_CANCEL = { 212, 124, 92, 36 };
static const box_t TOGGLE     = { 252, 46, 48, 26 };

static const char *const ICON_SUN[16] = {
    "................", ".......##.......", "..#....##....#..", "...#........#...",
    "......####......", ".....######.....", "....########....", ".##.########.##.",
    ".##.########.##.", "....########....", ".....######.....", "......####......",
    "...#........#...", "..#....##....#..", ".......##.......", "................",
};
static const char *const ICON_BATTERY[16] = {
    "................", "................", "................", "................",
    ".############...", ".#..........#...", ".#.########.##..", ".#.########.##..",
    ".#.########.##..", ".#.########.##..", ".#..........#...", ".############...",
    "................", "................", "................", "................",
};
static const char *const ICON_GEAR[16] = {
    "................", "......####......", "..##..####..##..", "..############..",
    "...##########...", "..####....####..", "#####......#####", "####........####",
    "####........####", "#####......#####", "..####....####..", "...##########...",
    "..############..", "..##..####..##..", "......####......", "................",
};

static void draw_icon(int x, int y, const char *const rows[16], uint16_t fg, uint16_t bg)
{
    uint8_t bits[32] = {0};
    for (int r = 0; r < 16; r++) {
        for (int c = 0; c < 16; c++) {
            if (rows[r][c] == '#') bits[r * 2 + c / 8] |= 0x80 >> (c % 8);
        }
    }
    lcd_bitmap1(x, y, 16, 16, bits, fg, bg);
}

static bool in_box(box_t b, int x, int y)
{
    return x >= b.x && x < b.x + b.w && y >= b.y && y < b.y + b.h;
}

static void label_in_box(box_t b, const char *s, const font_t *f, uint16_t fg, uint16_t bg)
{
    lcd_text_font(b.x + (b.w - lcd_text_font_width(s, f)) / 2,
                  b.y + (b.h - lcd_font_height(f)) / 2, s, f, fg, bg);
}

static void status_bar(const char *title, const char *right)
{
    lcd_rect(0, 0, lcd_width(), 26, T->surface);
    lcd_text_font(8, 4, title, &font_atkinson16, T->text, T->surface);
    if (right) {
        lcd_text_font(lcd_width() - 8 - lcd_text_font_width(right, &font_atkinson14), 5, right,
                      &font_atkinson14, T->dim, T->surface);
    }
}

// Button styles. Pressed (shown while the finger is down): primary darkens its accent,
// secondary and neutral get an accent tint. Neither depends on the text color, which
// equals or nearly equals the accent in some themes (Amber, Terminal).
enum { BTN_PRIMARY, BTN_SECONDARY, BTN_NEUTRAL };

static void button_colors(int style, bool pressed, uint16_t *fill, uint16_t *border, uint16_t *text)
{
    switch (style) {
    case BTN_PRIMARY:
        *fill = pressed ? lcd_mix(T->accent, LCD_BLACK, PRESS_DARKEN) : T->accent;
        *border = *fill;
        // A black label is unreadable on the darkened accent, so it turns white while pressed.
        *text = pressed && T->on_accent == LCD_BLACK ? LCD_WHITE : T->on_accent;
        break;
    case BTN_SECONDARY:
        *fill = pressed ? lcd_mix(T->bg, T->accent, PRESS_TINT) : T->bg;
        *border = T->accent;
        *text = T->accent;
        break;
    default:
        *fill = pressed ? lcd_mix(T->surface, T->accent, PRESS_TINT) : T->surface;
        *border = T->track;
        *text = T->text;
        break;
    }
}

static void draw_button(box_t b, const char *label, int style, bool pressed)
{
    uint16_t fill, border, text;
    button_colors(style, pressed, &fill, &border, &text);
    lcd_round_box(b.x, b.y, b.w, b.h, BTN_R, border == fill ? 0 : 2, border, fill, T->bg);
    label_in_box(b, label, &font_atkinson_bold18, text, fill);
}

static void draw_buttons(int pressed)
{
    draw_button(BTN_DRAW, "Draw", BTN_PRIMARY, pressed == 0);
    draw_button(BTN_OK, "OK", BTN_SECONDARY, pressed == 1);
    draw_button(BTN_CANCEL, "Cancel", BTN_NEUTRAL, pressed == 2);
}

static void draw_toggle(box_t b, bool on)
{
    const int d = b.h - 6;
    const lcd_shape_t layers[] = {
        { b.x, b.y, b.w, b.h, b.h / 2, on ? T->accent : T->track },
        { on ? b.x + b.w - d - 3 : b.x + 3, b.y + 3, d, d, d / 2, on ? LCD_WHITE : T->dim },
    };
    lcd_round_layers(b.x, b.y, b.w, b.h, T->surface, layers, 2);
}

static int slider_knob_x(int percent)
{
    return SLIDER_X + (percent - SLIDER_MIN) * SLIDER_W / (100 - SLIDER_MIN);
}

static bool s_slider_value;   // the current page shows the large brightness readout

static void draw_slider(int percent, int old_percent)
{
    (void)old_percent;   // the whole strip is redrawn in one pass, so nothing needs erasing
    const int kx = slider_knob_x(percent);
    const lcd_shape_t layers[] = {
        { SLIDER_X - 4, SLIDER_Y - 4, SLIDER_W + 8, 8, 4, T->track },
        { SLIDER_X - 4, SLIDER_Y - 4, kx - SLIDER_X + 8, 8, 4, T->accent },
        { kx - KNOB_R, SLIDER_Y - KNOB_R, 2 * KNOB_R, 2 * KNOB_R, KNOB_R, T->text },
    };
    lcd_round_layers(SLIDER_X - KNOB_R - 1, SLIDER_Y - KNOB_R - 1, SLIDER_W + 2 * KNOB_R + 2, 2 * KNOB_R + 2,
                     T->bg, layers, 3);
    if (!s_slider_value) return;

    // Right-aligned readout; clear only the space to its left so the digits don't flicker.
    char value[8];
    snprintf(value, sizeof(value), "%d%%", percent);
    int w = lcd_text_font_width(value, &font_atkinson_bold40);
    const int box_left = VALUE_RIGHT - lcd_text_font_width("100%", &font_atkinson_bold40) - 4;
    lcd_rect(box_left, VALUE_Y, VALUE_RIGHT - w - box_left, lcd_font_height(&font_atkinson_bold40), T->bg);
    lcd_text_font(VALUE_RIGHT - w, VALUE_Y, value, &font_atkinson_bold40, T->text, T->bg);
}

static int slider_percent(void)
{
    return lcd_get_brightness() < SLIDER_MIN ? SLIDER_MIN : lcd_get_brightness();
}

// The board's address for the screenshot URL, or the connection state.
static const char *wifi_label(char ip[WIFI_IP_STR_SIZE])
{
    return wifi_ip_copy(ip) ? ip : "Wi-Fi offline";
}

static void show_widgets(void)
{
    lcd_fill(T->bg);
    status_bar("Widgets", NULL);
    char ip[WIFI_IP_STR_SIZE];
    const char *net = wifi_label(ip);
    lcd_text_font(lcd_width() - 72 - lcd_text_font_width(net, &font_atkinson14), 5, net,
                  &font_atkinson14, T->dim, T->surface);
    draw_icon(lcd_width() - 64, 5, ICON_SUN, LCD_YELLOW, T->surface);
    draw_icon(lcd_width() - 44, 5, ICON_BATTERY, LCD_GREEN, T->surface);
    draw_icon(lcd_width() - 24, 5, ICON_GEAR, T->dim, T->surface);

    lcd_text_font(16, 44, "Brightness", &font_atkinson16, T->dim, T->bg);
    s_slider_value = true;
    draw_slider(slider_percent(), -1);
    draw_buttons(-1);

    lcd_text_font(16, 168, "Atkinson 24 Abc", &font_atkinson24, T->text, T->bg);
    static uint16_t thumb[64 * 40];
    for (int y = 0; y < 40; y++) {
        for (int x = 0; x < 64; x++) {
            thumb[y * 64 + x] = LCD_RGB(x * 4, y * 6, 255 - x * 4);
        }
    }
    lcd_round_frame(238, 164, 68, 44, 4, 2, T->dim, T->bg);
    lcd_bitmap(240, 166, 64, 40, thumb);
    lcd_text_font(16, 202, "Atkinson 14: The quick brown fox", &font_atkinson14, T->dim, T->bg);
    lcd_text_font(16, 222, "Swipe for Fonts and Themes | Draw: canvas", &font_atkinson12, T->dim, T->bg);
}

// ---- Gamma test page: ramps, shadow/highlight steps and dither patches; tap for the next curve ----

static void hline_bitmap(int y, int h, uint16_t (*color_at)(int x))
{
    static uint16_t row[320];
    for (int x = 0; x < lcd_width(); x++) row[x] = color_at(x);
    for (int i = 0; i < h; i++) lcd_bitmap(0, y + i, lcd_width(), 1, row);
}

static uint16_t ramp_grey(int x)  { int v = x * 255 / 319; return LCD_RGB(v, v, v); }
static uint16_t ramp_red(int x)   { return LCD_RGB(x * 255 / 319, 0, 0); }
static uint16_t ramp_green(int x) { return LCD_RGB(0, x * 255 / 319, 0); }
static uint16_t ramp_blue(int x)  { return LCD_RGB(0, 0, x * 255 / 319); }

static void show_gamma(void)
{
    lcd_fill(LCD_BLACK);
    char title[48];
    snprintf(title, sizeof(title), "Gamma: %s  (tap: next curve)", lcd_gamma_name(lcd_get_gamma()));
    lcd_text_font(6, 2, title, &font_atkinson14, LCD_WHITE, LCD_BLACK);

    // 16 grey steps, then smooth ramps: grey, red, green, blue.
    for (int i = 0; i < 16; i++) {
        int v = i * 17;
        lcd_rect(i * 20, 22, 20, 26, LCD_RGB(v, v, v));
    }
    hline_bitmap(50, 16, ramp_grey);
    hline_bitmap(68, 10, ramp_red);
    hline_bitmap(80, 10, ramp_green);
    hline_bitmap(92, 10, ramp_blue);

    // Shadows 0..120 and highlights 135..255 in steps of 8 (one RGB565 red/blue step).
    // You should be able to tell the first few shadow steps and the last few highlights apart.
    for (int i = 0; i < 16; i++) {
        int v = i * 8;
        lcd_rect(i * 20, 106, 20, 26, LCD_RGB(v, v, v));
        v = 135 + i * 8;
        lcd_rect(i * 20, 134, 20, 26, LCD_RGB(v, v, v));
    }

    // Gamma match: top half alternates black and white rows (50% light), bottom half is a
    // solid grey. Squint: the patch whose halves look the same gives the display gamma.
    static const struct { int grey; const char *label; } patches[] = {
        { 128, "1.0" }, { 150, "1.3" }, { 170, "1.7" }, { 186, "2.2" }, { 200, "2.8" }, { 215, "4.1" },
    };
    static uint16_t dither[52 * 28];
    for (int y = 0; y < 28; y++) {
        for (int x = 0; x < 52; x++) dither[y * 52 + x] = (y & 1) ? LCD_WHITE : LCD_BLACK;
    }
    for (int i = 0; i < 6; i++) {
        int x = 2 + i * 53;
        lcd_bitmap(x, 164, 52, 28, dither);
        int g = patches[i].grey;
        lcd_rect(x, 192, 52, 28, LCD_RGB(g, g, g));
        lcd_text_font(x + (52 - lcd_text_font_width(patches[i].label, &font_atkinson12)) / 2, 223,
                      patches[i].label, &font_atkinson12, LCD_WHITE, LCD_BLACK);
    }
}

// ---- Line test page: 1 px lines cycling red, green, blue, white, black; tap toggles direction ----

#define TEST_RED    0xF800
#define TEST_GREEN  0x07E0
#define TEST_BLUE   0x001F
#define TEST_WHITE  0xFFFF
#define TEST_BLACK  0x0000

static const uint16_t LINE_PATTERN[] = { TEST_RED, TEST_GREEN, TEST_BLUE, TEST_WHITE, TEST_BLACK };
#define LINE_PATTERN_LEN ((int)(sizeof(LINE_PATTERN) / sizeof(LINE_PATTERN[0])))

static bool s_lines_vertical;

static void show_lines(void)
{
    // No text: the whole screen is the pattern.
    if (s_lines_vertical) {
        static uint16_t row[320];
        for (int x = 0; x < lcd_width(); x++) row[x] = LINE_PATTERN[x % LINE_PATTERN_LEN];
        for (int y = 0; y < lcd_height(); y++) lcd_bitmap(0, y, lcd_width(), 1, row);
    } else {
        for (int y = 0; y < lcd_height(); y++) lcd_rect(0, y, lcd_width(), 1, LINE_PATTERN[y % LINE_PATTERN_LEN]);
    }
}

// ---- Pixel grid page: one white pixel every 8 px on black ----

#define PIXEL_GRID_STEP 8

static void show_pixel_grid(void)
{
    lcd_fill(TEST_BLACK);
    static uint16_t row[320];
    for (int x = 0; x < lcd_width(); x++) row[x] = x % PIXEL_GRID_STEP == 0 ? TEST_WHITE : TEST_BLACK;
    for (int y = 0; y < lcd_height(); y += PIXEL_GRID_STEP) lcd_bitmap(0, y, lcd_width(), 1, row);
}

// ---- Subpixel page: the same text in each glyph rendering mode; tap or swipe up/down for the next ----

// Every mode draws the same strings, sizes, positions and colors; only the font's rasterization
// changes. Grayscale is the committed baseline fonts, 1-bit mono the sharpness reference (no
// antialiasing), and the others are FONT_FORMAT_RGB4 fonts for one panel stripe layout (components/font/include/font_subpixel.h).
static const struct {
    const char *name;
    const font_t *f12, *f14, *f16, *f24, *b16;
} SUBPIXEL_MODES[] = {
    { "Grayscale", &font_atkinson12, &font_atkinson14, &font_atkinson16, &font_atkinson24, &font_atkinson_bold16 },
    { "1-bit mono", &font_atkinson12_mono, &font_atkinson14_mono, &font_atkinson16_mono, &font_atkinson24_mono,
      &font_atkinson_bold16_mono },
    { "Horizontal RGB", &font_atkinson12_lcd_rgb, &font_atkinson14_lcd_rgb, &font_atkinson16_lcd_rgb,
      &font_atkinson24_lcd_rgb, &font_atkinson_bold16_lcd_rgb },
    { "Horizontal BGR", &font_atkinson12_lcd_bgr, &font_atkinson14_lcd_bgr, &font_atkinson16_lcd_bgr,
      &font_atkinson24_lcd_bgr, &font_atkinson_bold16_lcd_bgr },
    { "Vertical RGB", &font_atkinson12_lcdv_rgb, &font_atkinson14_lcdv_rgb, &font_atkinson16_lcdv_rgb,
      &font_atkinson24_lcdv_rgb, &font_atkinson_bold16_lcdv_rgb },
    { "Vertical BGR", &font_atkinson12_lcdv_bgr, &font_atkinson14_lcdv_bgr, &font_atkinson16_lcdv_bgr,
      &font_atkinson24_lcdv_bgr, &font_atkinson_bold16_lcdv_bgr },
};
#define SUBPIXEL_MODE_COUNT ((int)(sizeof(SUBPIXEL_MODES) / sizeof(SUBPIXEL_MODES[0])))

static int s_subpixel_mode;

static void show_subpixel(void)
{
    const uint16_t midnight = LCD_RGB(14, 18, 30), accent = LCD_RGB(0, 170, 255);
    const uint16_t red = LCD_RGB(200, 30, 40), yellow = LCD_RGB(255, 214, 0), blue = LCD_RGB(0, 90, 200);
    const typeof(SUBPIXEL_MODES[0]) *m = &SUBPIXEL_MODES[s_subpixel_mode];

    // Header: always the grayscale fonts, so only the test text changes between modes.
    lcd_rect(0, 0, lcd_width(), 26, midnight);
    char title[40];
    snprintf(title, sizeof(title), "%d/%d  %s", s_subpixel_mode + 1, SUBPIXEL_MODE_COUNT, m->name);
    lcd_text_font(6, 1, title, &font_atkinson_bold18, LCD_WHITE, midnight);
    const char *hint = "tap / swipe up";
    lcd_text_font(lcd_width() - 6 - lcd_text_font_width(hint, &font_atkinson12), 6, hint, &font_atkinson12,
                  LCD_RGB(150, 156, 170), midnight);

    static const char *const line12 = "Wi-Fi 192.168.1.42 | Brightness 64% | 2700 K";
    static const char *const line14 = "The quick brown fox jumps over the lazy dog.";
    static const char *const line16 = "0123456789 Il1| O0Q AVWXYZ vwxyz";
    const struct { int y, h; uint16_t bg; } bands[] = {
        { 26, 60, LCD_WHITE }, { 86, 60, LCD_BLACK }, { 146, 23, midnight }, { 169, 23, accent },
        { 192, 18, LCD_WHITE }, { 210, 30, blue },
    };
    for (int i = 0; i < 6; i++) lcd_rect(0, bands[i].y, lcd_width(), bands[i].h, bands[i].bg);

    const int64_t start = esp_timer_get_time();
    for (int i = 0; i < 2; i++) {   // black on white, then white on black
        const int y = 28 + 60 * i;
        const uint16_t fg = i ? LCD_WHITE : LCD_BLACK, bg = i ? LCD_BLACK : LCD_WHITE;
        lcd_text_font(4, y, line12, m->f12, fg, bg);
        lcd_text_font(4, y + 16, line14, m->f14, fg, bg);
        lcd_text_font(4, y + 35, line16, m->f16, fg, bg);
    }
    lcd_text_font(4, 147, "Living room lamp  On  Gamma: Adafruit", m->f16, accent, midnight);
    lcd_text_font(4, 170, "Screen off   Slow CPU   OK   Cancel", m->b16, LCD_BLACK, accent);
    lcd_text_font(4, 193, "()[]{}<>/\\;:'\"-_=+~^`,.!?@#$%&* sfteckg", m->f12, red, LCD_WHITE);
    lcd_text_font(4, 210, "Hamburgefonstiv 3.14", m->f24, yellow, blue);
    ESP_LOGI(TAG, "Subpixel %s: 10 text lines queued/rendered in %" PRId64 " us", m->name,
             esp_timer_get_time() - start);
}

// ---- Fonts page: every font in one color pair; tap for the next pair ----

static const struct { const char *name; uint16_t fg, bg; } PAIRS[] = {
    { "White on black",   LCD_WHITE,              LCD_BLACK },
    { "Black on white",   LCD_BLACK,              LCD_WHITE },
    { "White on navy",    LCD_WHITE,              LCD_RGB(14, 18, 30) },
    { "Grey on charcoal", LCD_RGB(200, 200, 200), LCD_RGB(40, 40, 40) },
    { "Cream on teal",    LCD_RGB(238, 232, 213), LCD_RGB(0, 43, 54) },
    { "Yellow on black",  LCD_RGB(255, 214, 0),   LCD_BLACK },
    { "Green on black",   LCD_RGB(60, 255, 120),  LCD_BLACK },
    { "Amber on black",   LCD_RGB(255, 176, 0),   LCD_BLACK },
    { "Black on yellow",  LCD_BLACK,              LCD_RGB(255, 214, 0) },
    { "White on blue",    LCD_WHITE,              LCD_RGB(0, 90, 200) },
    { "White on red",     LCD_WHITE,              LCD_RGB(200, 30, 40) },
    { "Navy on grey",     LCD_RGB(14, 18, 60),    LCD_RGB(196, 202, 212) },
};
#define PAIR_COUNT ((int)(sizeof(PAIRS) / sizeof(PAIRS[0])))
static int s_pair;

static void show_fonts(void)
{
    const uint16_t fg = PAIRS[s_pair].fg, bg = PAIRS[s_pair].bg, bar = lcd_mix(bg, fg, 40);
    char right[32];
    snprintf(right, sizeof(right), "%d/%d", s_pair + 1, PAIR_COUNT);
    lcd_fill(bg);
    lcd_rect(0, 0, lcd_width(), 26, bar);
    lcd_text_font(8, 2, "Atkinson Hyperlegible", &font_atkinson_bold16, fg, bar);
    lcd_text_font(lcd_width() - 8 - lcd_text_font_width(right, &font_atkinson14), 3, right,
                  &font_atkinson14, fg, bar);

    const struct { const char *label; const font_t *f; } rows[] = {
        { "12: The quick brown fox jumps over 0123", &font_atkinson12 },
        { "Bold 12: The quick brown fox jumps 0123", &font_atkinson_bold12 },
        { "14: The quick brown fox jumps 0123", &font_atkinson14 },
        { "16: The quick brown fox 0123", &font_atkinson16 },
        { "Bold 16: Settings  Wi-Fi  OK 0123", &font_atkinson_bold16 },
        { "24: Hello 23.5 C", &font_atkinson24 },
    };
    int y = 30;
    for (int i = 0; i < (int)(sizeof(rows) / sizeof(rows[0])); i++) {
        lcd_text_font(8, y, rows[i].label, rows[i].f, fg, bg);
        y += lcd_font_height(rows[i].f) + 3;
    }
    // Bold 24 and Bold 40 on one line, as a heading and a big readout.
    lcd_text_font(8, y + 14, "Bold 24", &font_atkinson_bold24, fg, bg);
    lcd_text_font(lcd_width() - 8 - lcd_text_font_width("87%", &font_atkinson_bold40), y, "87%",
                  &font_atkinson_bold40, fg, bg);
    const int footer_y = lcd_height() - lcd_font_height(&font_atkinson12) - 1;
    lcd_text_font(8, footer_y, PAIRS[s_pair].name, &font_atkinson12, lcd_mix(bg, fg, 150), bg);
    lcd_text_font(lcd_width() - 8 - lcd_text_font_width("Tap: next colors", &font_atkinson12), footer_y,
                  "Tap: next colors", &font_atkinson12, lcd_mix(bg, fg, 150), bg);
}

// ---- Themes page: the same widgets in each theme; tap a widget to try it, elsewhere for the next theme ----

static const box_t CARD = { 8, 32, 304, 54 };
static const box_t ROW1 = { 8, 168, 304, 22 };
static const box_t ROW2 = { 8, 192, 304, 22 };
static bool s_toggle = true;

static void list_row(box_t b, const char *label, const char *value, bool line)
{
    lcd_text_font(b.x + 8, b.y + 3, label, &font_atkinson14, T->text, T->bg);
    lcd_text_font(b.x + b.w - 8 - lcd_text_font_width(value, &font_atkinson14), b.y + 3, value,
                  &font_atkinson14, T->dim, T->bg);
    if (line) lcd_rect(b.x, b.y + b.h, b.w, 1, T->track);
}

static void show_themes(void)
{
    char right[24];
    snprintf(right, sizeof(right), "%d/%d", s_theme + 1, THEME_COUNT);
    char title[32];
    snprintf(title, sizeof(title), "Theme: %s", T->name);
    lcd_fill(T->bg);
    status_bar(title, right);

    lcd_round_box(CARD.x, CARD.y, CARD.w, CARD.h, BTN_R, 1, T->track, T->surface, T->bg);
    lcd_text_font(CARD.x + 12, CARD.y + 6, "Temperature", &font_atkinson12, T->dim, T->surface);
    lcd_text_font(CARD.x + 12, CARD.y + 22, "23.5 C", &font_atkinson24, T->text, T->surface);
    lcd_text_font(TOGGLE.x - 8 - lcd_text_font_width("Fan", &font_atkinson14), TOGGLE.y + 4, "Fan",
                  &font_atkinson14, T->dim, T->surface);
    draw_toggle(TOGGLE, s_toggle);

    s_slider_value = false;
    draw_slider(slider_percent(), -1);
    draw_button(BTN_DRAW, "Start", BTN_PRIMARY, false);
    draw_button(BTN_OK, "Edit", BTN_SECONDARY, false);
    draw_button(BTN_CANCEL, "Cancel", BTN_NEUTRAL, false);

    char ip[WIFI_IP_STR_SIZE];
    list_row(ROW1, "Wi-Fi", wifi_label(ip), true);
    list_row(ROW2, "Battery", "87%", false);
    lcd_text_font(16, 222, "Tap: next theme | title: redraw | hold slider: sweep", &font_atkinson12, T->dim, T->bg);
}

// Track a press on button `draw` whose touch area is `hit` (often the same box): pressed
// while the finger is in `hit`, normal when it slides off. Returns 1 if released inside,
// 0 if not, -1 on a display error.
static int track_press_hit(box_t draw, box_t hit, const char *label, int style, int x, int y)
{
    bool shown = true;
    draw_button(draw, label, style, true);
    if (!flush_display()) return -1;
    bool inside = true;
    touch_state_t touch;
    do {
        inside = in_box(hit, x, y);
        if (inside != shown) {
            shown = inside;
            draw_button(draw, label, style, shown);
            if (!flush_display()) return -1;
        }
        delay_ms(POLL_MS);
    } while ((touch = poll_gesture(&x, &y, NULL, NULL)) == TOUCH_DOWN);
    if (shown) {
        draw_button(draw, label, style, false);
        if (!flush_display()) return -1;
    }
    return touch == TOUCH_UP && inside ? 1 : 0;
}

static int track_press(box_t b, const char *label, int style, int x, int y)
{
    return track_press_hit(b, b, label, style, x, y);
}

// Visual check: sweep the knob 1 -> 100 -> 1 three times without touching the backlight.
static bool slider_sweep(void)
{
    ESP_LOGI(TAG, "Slider sweep");
    int shown = slider_percent();
    for (int pass = 0; pass < 6; pass++) {
        for (int i = 0; i < 99; i++) {
            int percent = pass % 2 ? 100 - i : SLIDER_MIN + i;
            if (percent == shown) continue;
            draw_slider(percent, shown);
            if (!flush_display()) return false;
            shown = percent;
            delay_ms(10);
        }
    }
    draw_slider(slider_percent(), shown);
    ESP_LOGI(TAG, "Slider sweep done");
    return flush_display();
}

#define LONG_PRESS_MS 800

static bool slider_set_brightness(int percent, int *shown)
{
    const esp_err_t err = lcd_set_brightness(percent);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Backlight brightness failed: %s", esp_err_to_name(err));
        return true;
    }
    settings_set(SET_BRIGHTNESS, percent);   // RAM only; the settings task writes flash later
    const int applied = slider_percent();
    if (applied == *shown) return true;
    draw_slider(applied, *shown);
    *shown = applied;
    return flush_display();
}

// Drag the slider while the finger stays down. Holding still for LONG_PRESS_MS runs the sweep.
static bool slider_drag(int x)
{
    int shown = slider_percent();
    int attempted = lcd_get_brightness();
    const int start_x = x;
    const int64_t start_us = esp_timer_get_time();
    bool moved = false;
    int y;
    touch_state_t touch;
    do {
        if (!moved && abs(x - start_x) > TAP_SLOP_PX) moved = true;
        if (!moved) {
            if (esp_timer_get_time() - start_us >= LONG_PRESS_MS * 1000) {
                do {
                    delay_ms(POLL_MS);
                    touch = poll_gesture(&x, &y, NULL, NULL);
                } while (touch == TOUCH_DOWN);
                return touch == TOUCH_ERROR || slider_sweep();
            }
            delay_ms(POLL_MS);
            continue;
        }
        int percent = SLIDER_MIN + (x - SLIDER_X) * (100 - SLIDER_MIN) / SLIDER_W;
        if (percent < SLIDER_MIN) percent = SLIDER_MIN;
        if (percent > 100) percent = 100;
        if (percent != attempted) {
            attempted = percent;
            if (!slider_set_brightness(percent, &shown)) return false;
        }
        delay_ms(POLL_MS);
    } while ((touch = poll_gesture(&x, &y, NULL, NULL)) == TOUCH_DOWN);
    if (touch == TOUCH_ERROR) return true;
    if (!moved) {
        // A short tap jumps the knob to the finger.
        int percent = SLIDER_MIN + (start_x - SLIDER_X) * (100 - SLIDER_MIN) / SLIDER_W;
        if (percent < SLIDER_MIN) percent = SLIDER_MIN;
        if (percent > 100) percent = 100;
        if (!slider_set_brightness(percent, &shown)) return false;
    }
    ESP_LOGI(TAG, "Brightness %d%%", lcd_get_brightness());
    return true;
}

// ---- Home page: Home Assistant entities from ha_entities.json, pushed over the WebSocket API.
#define HOME_ROW_Y  30
#define HOME_ROW_H  26
#define HOME_ROWS   7

static int s_home_page;
static ha_entity_t s_home_rows[HOME_ROWS];
static char s_home_footer[64];

static void draw_home_row(int row, const ha_entity_t *e)
{
    const int y = HOME_ROW_Y + row * HOME_ROW_H;
    lcd_rect(0, y, lcd_width(), HOME_ROW_H - 1, T->bg);
    // Bold while a toggle is pending, regular again once Home Assistant responds.
    const font_t *nf = e->pending ? &font_atkinson_bold16 : &font_atkinson16;
    lcd_text_font(12, y + 4, e->name, nf, T->text, T->bg);
    // Entities with light controls open a page when the row (not the pill) is tapped.
    if (e->controls) lcd_text_font(12 + lcd_text_font_width(e->name, nf) + 8, y + 4, ">", nf, T->accent, T->bg);
    if (ha_type_switchable(e->type)) {
        // A small pill shows on/off; the value (if any) sits to its left.
        const int pw = 36, ph = 18, px = lcd_width() - 12 - pw, py = y + 4;
        const lcd_shape_t pill[] = {
            { px, py, pw, ph, ph / 2, e->valid && e->on ? T->accent : T->track },
            { e->valid && e->on ? px + pw - ph + 2 : px + 2, py + 2, ph - 4, ph - 4, (ph - 4) / 2,
              e->valid && e->on ? LCD_WHITE : T->dim },
        };
        lcd_round_layers(px, py, pw, ph, T->bg, pill, 2);
        // While a toggle is pending the pill shows the expected state and the name is bold.
        if (!e->pending && e->has_value && e->on) {
            lcd_text_font(px - 8 - lcd_text_font_width(e->text, &font_atkinson14), y + 6, e->text,
                          &font_atkinson14, T->dim, T->bg);
        }
    } else {
        const uint16_t c = e->type == HA_BINARY_SENSOR && e->on ? T->accent : T->dim;
        lcd_text_font(lcd_width() - 12 - lcd_text_font_width(e->text, &font_atkinson16), y + 4, e->text,
                      &font_atkinson16, c, T->bg);
    }
    lcd_rect(8, y + HOME_ROW_H - 1, lcd_width() - 16, 1, T->track);
}

static bool update_home(bool full)
{
    const int count = ha_entity_count();
    const int first = s_home_page * HOME_ROWS;
    const int end = first + HOME_ROWS < count ? first + HOME_ROWS : count;
    if (full) {
        char right[40];
        if (count > HOME_ROWS) snprintf(right, sizeof(right), "%d-%d / %d", first + 1, end, count);
        else snprintf(right, sizeof(right), "%d entities", count);
        lcd_fill(T->bg);
        status_bar(count > HOME_ROWS ? "Home | Swipe up/down" : "Home", right);
        if (count == 0) lcd_text_font(12, 40, "No entities in ha_entities.json", &font_atkinson16, T->dim, T->bg);
    }

    bool changed = full;
    for (int i = first; i < end; i++) {
        const int row = i - first;
        ha_entity_t e;
        if (!ha_entity_get(i, &e)) continue;
        const ha_entity_t *prev = &s_home_rows[row];
        const bool switchable = ha_type_switchable(e.type);
        const bool show_value = !switchable || (!e.pending && e.has_value && e.on);
        const bool showed_value = !switchable || (!prev->pending && prev->has_value && prev->on);
        if (full || e.pending != prev->pending || (e.valid && e.on) != (prev->valid && prev->on) ||
            show_value != showed_value || (show_value && strcmp(e.text, prev->text) != 0)) {
            draw_home_row(row, &e);
            changed = true;
        }
        s_home_rows[row] = e;
    }

    char msg[sizeof(s_home_footer)];
    char ip[WIFI_IP_STR_SIZE];
    if (!ha_configured()) {
        snprintf(msg, sizeof(msg), "Set CONFIG_HA_URL and CONFIG_HA_TOKEN in secrets.defaults");
    } else if (!wifi_ip_copy(ip)) {
        snprintf(msg, sizeof(msg), "Wi-Fi offline");
    } else if (!ha_connected()) {
        snprintf(msg, sizeof(msg), "Home Assistant offline | %s", ip);
    } else {
        snprintf(msg, sizeof(msg), "Tap a switch or light to toggle | %s", ip);
    }
    if (full || strcmp(msg, s_home_footer) != 0) {
        strcpy(s_home_footer, msg);
        lcd_rect(0, 222, lcd_width(), 18, T->bg);
        lcd_text_font(12, 222, msg, &font_atkinson12, T->dim, T->bg);
        changed = true;
    }
    return changed;
}

static int home_row_at(int y)
{
    const int row = (y - HOME_ROW_Y) / HOME_ROW_H;
    const int i = s_home_page * HOME_ROWS + row;
    return y >= HOME_ROW_Y && row < HOME_ROWS && i < ha_entity_count() ? i : -1;
}

// ---- Light page: brightness, white temperature and color for entities with "controls".
//
// Color is picked with a hue slider, a saturation slider and a row of swatches rather than
// a color wheel: a wheel that fits the space left (~110 px) is too small for a finger,
// while each slider has ~240 px of travel and the swatches cover common colors in one tap.
// Values go to HA through ha_light_set, which coalesces them, so sliders send as they move.

#define LP_KNOB_R   11
#define LP_TRACK_H  10
#define LP_PILL_X   (320 - 12 - 36)
#define LP_DOT_X    (LP_PILL_X - 22)

typedef struct {
    int x, w, y;                 // track left, width, centre line
    int min, max;
    uint16_t (*grad)(int v);     // track color at value v, or NULL for a flat accent fill
} lp_slider_t;

typedef struct {
    int bri, kelvin;
    float hue, sat;
} lp_values_t;

typedef struct {
    int i;
    ha_entity_t e;
    lp_values_t value, confirmed;
    int tab;                     // 0 white, 1 color
    int64_t hold_until_us;
    uint8_t edits;               // locally displayed fields awaiting reconciliation
    bool busy;
    const char *message;
} lp_state_t;

#define LP_HOLD_US (3 * 1000 * 1000)

static lp_state_t s_lp;

static uint16_t hsv565(float h, float s, float v)
{
    h = h - 360.0f * (int)(h / 360.0f);
    const float c = v * s, x = c * (1 - fabsf(fmodf(h / 60.0f, 2) - 1)), m = v - c;
    float r = 0, g = 0, b = 0;
    switch ((int)(h / 60.0f)) {
    case 0: r = c; g = x; break;
    case 1: r = x; g = c; break;
    case 2: g = c; b = x; break;
    case 3: g = x; b = c; break;
    case 4: r = x; b = c; break;
    default: r = c; b = x; break;
    }
    return LCD_RGB((int)((r + m) * 255), (int)((g + m) * 255), (int)((b + m) * 255));
}

// Color of a black body at k Kelvin (Tanner Helland's fit), for the white track and dot.
static uint16_t kelvin565(int k)
{
    const float t = k / 100.0f;
    float r, g, b;
    if (t <= 66) {
        r = 255;
        g = 99.4708025861f * logf(t) - 161.1195681661f;
        b = t <= 19 ? 0 : 138.5177312231f * logf(t - 10) - 305.0447927307f;
    } else {
        r = 329.698727446f * powf(t - 60, -0.1332047592f);
        g = 288.1221695283f * powf(t - 60, -0.0755148492f);
        b = 255;
    }
#define CLAMP255(v) ((v) < 0 ? 0 : (v) > 255 ? 255 : (int)(v))
    return LCD_RGB(CLAMP255(r), CLAMP255(g), CLAMP255(b));
#undef CLAMP255
}

static uint16_t grad_kelvin(int v) { return kelvin565(v); }
static uint16_t grad_hue(int v)    { return hsv565((float)v, 1, 1); }
static uint16_t grad_sat(int v)    { return hsv565(s_lp.value.hue, v / 100.0f, 1); }

static bool lp_has(int ctl) { return (s_lp.e.controls & ctl) != 0; }

// Which tabs exist: white needs color_temp, color needs color.
static bool lp_tabs(void) { return lp_has(HA_CTL_COLOR_TEMP) && lp_has(HA_CTL_COLOR); }

static lp_slider_t lp_bri(void) { return (lp_slider_t){ 24, 272, 112, 1, 100, NULL }; }
static lp_slider_t lp_kel(void)
{
    return (lp_slider_t){ 24, 272, 160, s_lp.e.light.min_kelvin, s_lp.e.light.max_kelvin, grad_kelvin };
}
static lp_slider_t lp_hue(void) { return (lp_slider_t){ 60, 236, 148, 0, 359, grad_hue }; }
static lp_slider_t lp_sat(void) { return (lp_slider_t){ 60, 236, 184, 0, 100, grad_sat }; }

// The tabs sit 20 px below the title bar, centered as a pair. Each one's touch area is its
// half of the band LP_TAB_TOP..LP_TAB_BOTTOM (the whole button and the space around it).
static const box_t LP_TAB_WHITE  = { 12, 46, 144, 32 };
static const box_t LP_TAB_COLOR  = { 164, 46, 144, 32 };
#define LP_TAB_TOP    38
#define LP_TAB_BOTTOM 82
static const box_t LP_TAB_HIT[2] = { { 0, LP_TAB_TOP, 160, LP_TAB_BOTTOM - LP_TAB_TOP },
                                     { 160, LP_TAB_TOP, 160, LP_TAB_BOTTOM - LP_TAB_TOP } };
static const box_t LP_PRESETS[3] = { { 12, 184, 92, 30 }, { 114, 184, 92, 30 }, { 216, 184, 92, 30 } };
static const char *const LP_PRESET_NAMES[3] = { "Warm", "Neutral", "Day" };
static const int LP_PRESET_K[3] = { 2700, 4000, 6500 };
#define LP_SWATCH_Y 222
#define LP_SWATCH_R 13
// Swatches set only the hue; saturation stays where it is, like brightness.
static const int LP_SWATCH_HUES[8] = { 0, 30, 55, 120, 180, 230, 275, 320 };
static int lp_swatch_x(int k) { return 26 + k * 38; }

static int lp_clamp(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

static int lp_value_at(const lp_slider_t *s, int x)
{
    const int offset = lp_clamp(x - s->x, 0, s->w);
    return s->max > s->min ? s->min + (int)((int64_t)offset * (s->max - s->min) / s->w) : s->min;
}

typedef struct {
    uint16_t colors[320];
    int min, max, width, knob_x;
    float hue;
    bool painted;
} lp_gradient_t;

static lp_gradient_t s_lp_gradients[3];

static void lp_invalidate_tracks(void)
{
    for (int i = 0; i < 3; i++) s_lp_gradients[i].painted = false;
}

static void lp_draw_slider(const lp_slider_t *s, int v)
{
    v = lp_clamp(v, s->min, s->max);
    const int range = s->max - s->min;
    const int kx = s->x + (range > 0 ? (int)((int64_t)(v - s->min) * s->w / range) : 0);
    const int top = s->y - LP_KNOB_R - 1, h = 2 * LP_KNOB_R + 2;
    if (!s->grad) {
        const lcd_shape_t layers[] = {
            { s->x - 4, s->y - 4, s->w + 8, 8, 4, T->track },
            { s->x - 4, s->y - 4, kx - s->x + 8, 8, 4, T->accent },
            { kx - LP_KNOB_R, s->y - LP_KNOB_R, 2 * LP_KNOB_R, 2 * LP_KNOB_R, LP_KNOB_R, T->text },
        };
        lcd_round_layers(s->x - LP_KNOB_R - 1, top, s->w + 2 * LP_KNOB_R + 2, h, T->bg, layers, 3);
        return;
    }
    lp_gradient_t *track = &s_lp_gradients[s->grad == grad_kelvin ? 0 : s->grad == grad_hue ? 1 : 2];
    const float hue = s->grad == grad_sat ? s_lp.value.hue : 0;
    const bool recalc = track->min != s->min || track->max != s->max || track->width != s->w ||
                        track->hue != hue;
    if (recalc) {
        for (int x = 0; x < s->w; x++) track->colors[x] = s->grad(lp_value_at(s, s->x + x));
        track->min = s->min;
        track->max = s->max;
        track->width = s->w;
        track->hue = hue;
    }

    int left = s->x - LP_KNOB_R - 1, right = s->x + s->w + LP_KNOB_R + 1;
    if (track->painted && !recalc) {
        // Erase only the old knob and restore the gradient underneath it.
        left = track->knob_x - LP_KNOB_R;
        right = track->knob_x + LP_KNOB_R;
    }
    lcd_rect(left, top, right - left, h, T->bg);
    const int from = left > s->x ? left : s->x;
    const int to = right < s->x + s->w ? right : s->x + s->w;
    const int width = to - from;
    static uint16_t strip[320 * LP_TRACK_H];
    for (int y = 0; y < LP_TRACK_H; y++) {
        memcpy(&strip[y * width], &track->colors[from - s->x], width * sizeof(*strip));
    }
    lcd_bitmap(from, s->y - LP_TRACK_H / 2, width, LP_TRACK_H, strip);
    lcd_round_box(kx - LP_KNOB_R, s->y - LP_KNOB_R, 2 * LP_KNOB_R, 2 * LP_KNOB_R, LP_KNOB_R, 3,
                  T->text, s->grad(v), T->bg);
    track->knob_x = kx;
    track->painted = true;
}

// Label on the left and value on the right of a row.
static void lp_label(int y, const char *label, const char *value)
{
    lcd_rect(0, y, lcd_width(), 18, T->bg);
    lcd_text_font(12, y, label, &font_atkinson14, T->dim, T->bg);
    if (value) {
        lcd_text_font(lcd_width() - 12 - lcd_text_font_width(value, &font_atkinson_bold16), y, value,
                      &font_atkinson_bold16, T->text, T->bg);
    }
}

static uint16_t lp_color(void)
{
    if (!s_lp.e.on) return T->track;
    return s_lp.tab == 0 ? kelvin565(s_lp.value.kelvin) : hsv565(s_lp.value.hue, s_lp.value.sat / 100.0f, 1);
}

// Status bar: back arrow, name (bold while a command is outstanding), color dot, pill.
static void lp_draw_title(void)
{
    const bool busy = s_lp.busy || s_lp.e.pending;
    lcd_rect(0, 0, lcd_width(), 26, T->surface);
    const font_t *f = busy ? &font_atkinson_bold16 : &font_atkinson16;
    lcd_text_font(8, 4, "<", f, T->accent, T->surface);
    lcd_text_font(24, 4, s_lp.e.name, f, T->text, T->surface);
    const lcd_shape_t dot[] = { { LP_DOT_X, 5, 16, 16, 8, lp_color() } };
    lcd_round_layers(LP_DOT_X, 5, 16, 16, T->surface, dot, 1);
    const int pw = 36, ph = 18, px = LP_PILL_X, py = 4;
    const bool on = s_lp.e.valid && s_lp.e.on;
    const lcd_shape_t pill[] = {
        { px, py, pw, ph, ph / 2, on ? T->accent : T->track },
        { on ? px + pw - ph + 2 : px + 2, py + 2, ph - 4, ph - 4, (ph - 4) / 2, on ? LCD_WHITE : T->dim },
    };
    lcd_round_layers(px, py, pw, ph, T->surface, pill, 2);
}

static void lp_draw_bri(void)
{
    if (!lp_has(HA_CTL_BRIGHTNESS)) return;
    char v[8];
    snprintf(v, sizeof(v), "%d %%", s_lp.value.bri);
    lp_label(82, "Brightness", v);   // ends above the slider strip (y 100)
    const lp_slider_t s = lp_bri();
    lp_draw_slider(&s, s_lp.value.bri);
}

static void lp_draw_swatch(int k, bool pressed);

static void lp_draw_tab_content(void)
{
    lp_invalidate_tracks();
    lcd_rect(0, 126, lcd_width(), lcd_height() - 126, T->bg);
    if (s_lp.tab == 0 && lp_has(HA_CTL_COLOR_TEMP)) {
        char v[16];
        snprintf(v, sizeof(v), "%d K", s_lp.value.kelvin);
        lp_label(128, "White", v);
        const lp_slider_t s = lp_kel();
        lp_draw_slider(&s, s_lp.value.kelvin);
        for (int k = 0; k < 3; k++) draw_button(LP_PRESETS[k], LP_PRESET_NAMES[k], BTN_NEUTRAL, false);
    } else if (s_lp.tab == 1 && lp_has(HA_CTL_COLOR)) {
        lcd_text_font(12, 140, "Hue", &font_atkinson14, T->dim, T->bg);
        lcd_text_font(12, 176, "Sat", &font_atkinson14, T->dim, T->bg);
        const lp_slider_t h = lp_hue(), s = lp_sat();
        lp_draw_slider(&h, (int)s_lp.value.hue);
        lp_draw_slider(&s, (int)s_lp.value.sat);
        for (int k = 0; k < 8; k++) lp_draw_swatch(k, false);
    }
}

static void lp_draw_swatch(int k, bool pressed)
{
    const int x = lp_swatch_x(k) - LP_SWATCH_R, y = LP_SWATCH_Y - LP_SWATCH_R, d = 2 * LP_SWATCH_R;
    // Drawn at the current saturation (what a tap gives), but at least 30 % so the hues stay
    // distinguishable when the light is nearly white.
    const float sat = s_lp.value.sat < 30 ? 30 : s_lp.value.sat;
    const uint16_t c = hsv565(LP_SWATCH_HUES[k], sat / 100.0f, 1);
    lcd_rect(x, y, d, d, T->bg);
    if (pressed) lcd_round_box(x, y, d, d, LP_SWATCH_R, 3, T->text, c, T->bg);   // ring while pressed
    else lcd_round_rect(x, y, d, d, LP_SWATCH_R, c, T->bg);
}

static void lp_draw_tabs(void)
{
    if (!lp_tabs()) return;
    draw_button(LP_TAB_WHITE, "White", s_lp.tab == 0 ? BTN_PRIMARY : BTN_NEUTRAL, false);
    draw_button(LP_TAB_COLOR, "Color", s_lp.tab == 1 ? BTN_PRIMARY : BTN_NEUTRAL, false);
}

static void lp_draw_message(void)
{
    lcd_rect(0, 26, lcd_width(), 18, T->bg);
    if (s_lp.message) lcd_text_font(12, 27, s_lp.message, &font_atkinson12, T->text, T->bg);
}

static void lp_draw_all(void)
{
    lcd_fill(T->bg);
    lp_draw_title();
    lp_draw_message();
    lp_draw_tabs();
    lp_draw_bri();
    lp_draw_tab_content();
}

static void lp_read_confirmed(void)
{
    const ha_light_t *l = &s_lp.e.light;
    if (l->has_brightness) s_lp.confirmed.bri = lp_clamp(l->brightness_pct, 1, 100);
    if (l->has_kelvin) s_lp.confirmed.kelvin = l->kelvin;
    s_lp.confirmed.kelvin = lp_clamp(s_lp.confirmed.kelvin, l->min_kelvin, l->max_kelvin);
    if (l->has_hs) {
        s_lp.confirmed.hue = l->hue;
        s_lp.confirmed.sat = l->sat;
    }
}

static void lp_draw_kelvin(void)
{
    char v[16];
    snprintf(v, sizeof(v), "%d K", s_lp.value.kelvin);
    lp_label(128, "White", v);
    const lp_slider_t s = lp_kel();
    lp_draw_slider(&s, s_lp.value.kelvin);
}

static bool lp_draw_changes(lp_values_t previous, bool range_changed)
{
    bool changed = false;
    if (lp_has(HA_CTL_BRIGHTNESS) && s_lp.value.bri != previous.bri) {
        lp_draw_bri();
        changed = true;
    }
    if (s_lp.tab == 0 && lp_has(HA_CTL_COLOR_TEMP) &&
        (range_changed || s_lp.value.kelvin != previous.kelvin)) {
        lp_draw_kelvin();
        changed = true;
    }
    if (s_lp.tab == 1 && lp_has(HA_CTL_COLOR)) {
        const bool hue_changed = s_lp.value.hue != previous.hue;
        const bool sat_changed = s_lp.value.sat != previous.sat;
        if ((int)s_lp.value.hue != (int)previous.hue) {
            const lp_slider_t h = lp_hue();
            lp_draw_slider(&h, (int)s_lp.value.hue);
        }
        if (hue_changed || sat_changed) {
            const lp_slider_t s = lp_sat();
            lp_draw_slider(&s, (int)s_lp.value.sat);
            changed = true;
        }
        if (sat_changed && (previous.sat > 30 || s_lp.value.sat > 30)) {
            for (int k = 0; k < 8; k++) lp_draw_swatch(k, false);
        }
    }
    return changed;
}

static bool lp_update(void)
{
    const lp_values_t previous = s_lp.value;
    const int min_kelvin = s_lp.e.light.min_kelvin, max_kelvin = s_lp.e.light.max_kelvin;
    const bool bold = s_lp.busy || s_lp.e.pending;
    const bool on = s_lp.e.valid && s_lp.e.on;
    const uint16_t color = lp_color();
    const char *message = s_lp.message;

    ha_entity_get(s_lp.i, &s_lp.e);
    lp_read_confirmed();
    const ha_light_status_t status = ha_light_status(s_lp.i);
    s_lp.busy = status.busy;
    if (!s_lp.busy) {
        const uint8_t failed = s_lp.edits & status.failed;
        if (failed & HA_LIGHT_SET_BRIGHTNESS) s_lp.value.bri = s_lp.confirmed.bri;
        if (failed & HA_LIGHT_SET_KELVIN) s_lp.value.kelvin = s_lp.confirmed.kelvin;
        if (failed & HA_LIGHT_SET_HS) {
            s_lp.value.hue = s_lp.confirmed.hue;
            s_lp.value.sat = s_lp.confirmed.sat;
        }
        if (failed) {
            s_lp.message = "Home Assistant did not apply the light change";
            s_lp.edits &= ~failed;
        }
        if (esp_timer_get_time() >= s_lp.hold_until_us) {
            s_lp.value = s_lp.confirmed;
            s_lp.hold_until_us = 0;
            s_lp.edits = 0;
        }
    } else if (esp_timer_get_time() >= s_lp.hold_until_us) {
        s_lp.hold_until_us = 0;   // the worker bumps the generation when it goes idle
    }
    s_lp.value.kelvin = lp_clamp(s_lp.value.kelvin, s_lp.e.light.min_kelvin, s_lp.e.light.max_kelvin);

    bool changed = lp_draw_changes(previous, min_kelvin != s_lp.e.light.min_kelvin ||
                                            max_kelvin != s_lp.e.light.max_kelvin);
    if (bold != (s_lp.busy || s_lp.e.pending) || on != (s_lp.e.valid && s_lp.e.on) || color != lp_color()) {
        lp_draw_title();
        changed = true;
    }
    if (message != s_lp.message) {
        lp_draw_message();
        changed = true;
    }
    return changed;
}

typedef enum { LP_BRIGHTNESS, LP_KELVIN, LP_HUE, LP_SATURATION } lp_control_t;

static void lp_edit(lp_control_t control, int value)
{
    const lp_values_t previous = s_lp.value;
    lp_values_t next = previous;
    const char *message = s_lp.message;
    uint8_t set = HA_LIGHT_SET_HS;
    switch (control) {
    case LP_BRIGHTNESS: next.bri = value; set = HA_LIGHT_SET_BRIGHTNESS; break;
    case LP_KELVIN:     next.kelvin = value; set = HA_LIGHT_SET_KELVIN; break;
    case LP_HUE:        next.hue = value; break;
    case LP_SATURATION: next.sat = value; break;
    }
    const ha_light_cmd_t cmd = {
        .set = set, .brightness_pct = next.bri, .kelvin = next.kelvin, .hue = next.hue, .sat = next.sat,
    };
    const esp_err_t err = ha_light_set(s_lp.i, &cmd);
    if (err == ESP_OK) {
        s_lp.value = next;
        if (set == HA_LIGHT_SET_KELVIN) s_lp.edits &= ~HA_LIGHT_SET_HS;
        if (set == HA_LIGHT_SET_HS) s_lp.edits &= ~HA_LIGHT_SET_KELVIN;
        s_lp.edits |= set;
        s_lp.hold_until_us = esp_timer_get_time() + LP_HOLD_US;
        s_lp.busy = true;
        s_lp.message = NULL;
        lp_draw_changes(previous, false);
        lp_draw_title();
    } else {
        s_lp.message = err == ESP_ERR_INVALID_STATE ? "Home Assistant offline" : "Could not queue light change";
        ESP_LOGW(TAG, "Light %s: %s", s_lp.e.id, esp_err_to_name(err));
    }
    if (message != s_lp.message) lp_draw_message();
}

// Send while dragging, and cancel further samples if the touch controller reports an error.
static bool lp_drag(const lp_slider_t *s, lp_control_t control, int shown, int x)
{
    int y;
    do {
        const int v = lp_value_at(s, x);
        if (v != shown) {
            shown = v;
            lp_edit(control, v);
            if (!flush_display()) return false;
        }
        delay_ms(POLL_MS);
    } while (poll_gesture(&x, &y, NULL, NULL) == TOUCH_DOWN);
    return true;
}

static bool lp_near(const lp_slider_t *s, int x, int y)
{
    return abs(y - s->y) <= 16 && x >= s->x - 16 && x <= s->x + s->w + 16;
}

// Wait for the finger to lift; returns the total motion and the last point.
static int lp_release(int sx, int sy, int *ex, int *ey)
{
    int x = sx, y = sy, dx = 0, dy = 0;
    touch_state_t touch;
    do {
        dx = x - sx;
        dy = y - sy;
        delay_ms(POLL_MS);
    } while ((touch = poll_gesture(&x, &y, NULL, NULL)) == TOUCH_DOWN);
    if (touch == TOUCH_ERROR) return -1;
    *ex = sx + dx;
    *ey = sy + dy;
    return abs(dx) + abs(dy);
}

// Modal light page for entity i. Returns false on a display error.
static bool light_page(int i)
{
    uint32_t gen = ha_generation();
    memset(&s_lp, 0, sizeof(s_lp));
    s_lp.i = i;
    if (!ha_entity_get(i, &s_lp.e)) return true;
    const ha_light_t *l = &s_lp.e.light;
    s_lp.confirmed = (lp_values_t){ 100, l->min_kelvin + (l->max_kelvin - l->min_kelvin) / 2, 30, 100 };
    lp_read_confirmed();
    s_lp.value = s_lp.confirmed;
    s_lp.tab = !lp_has(HA_CTL_COLOR_TEMP) || (lp_tabs() && l->mode == HA_LIGHT_MODE_COLOR);
    s_lp.busy = ha_light_busy(i);
    ESP_LOGI(TAG, "Light page: %s", s_lp.e.id);
    lp_draw_all();
    if (!flush_display()) return false;
    for (;;) {
        int x, y;
        while (poll_gesture(&x, &y, NULL, NULL) != TOUCH_DOWN) {
            int wait_ms = IDLE_WAKE_MS;
            if (s_lp.hold_until_us) {
                const int64_t left = (s_lp.hold_until_us - esp_timer_get_time()) / 1000 + 1;
                wait_ms = left < 1 ? 1 : left < wait_ms ? (int)left : wait_ms;
            }
            wait_input(wait_ms, false);
            const uint32_t current_gen = ha_generation();
            const bool expired = s_lp.hold_until_us && esp_timer_get_time() >= s_lp.hold_until_us;
            if (current_gen != gen || expired) {
                gen = current_gen;
                if (lp_update() && !flush_display()) return false;
            }
        }
        const int sx = x, sy = y;
        lp_slider_t s;
        if (lp_has(HA_CTL_BRIGHTNESS) && lp_near((s = lp_bri(), &s), x, y)) {
            if (!lp_drag(&s, LP_BRIGHTNESS, s_lp.value.bri, x)) return false;
            continue;
        }
        if (s_lp.tab == 0 && lp_has(HA_CTL_COLOR_TEMP) && lp_near((s = lp_kel(), &s), x, y)) {
            if (!lp_drag(&s, LP_KELVIN, s_lp.value.kelvin, x)) return false;
            continue;
        }
        if (s_lp.tab == 1 && lp_has(HA_CTL_COLOR) && lp_near((s = lp_hue(), &s), x, y)) {
            if (!lp_drag(&s, LP_HUE, (int)s_lp.value.hue, x)) return false;
            continue;
        }
        if (s_lp.tab == 1 && lp_has(HA_CTL_COLOR) && lp_near((s = lp_sat(), &s), x, y)) {
            if (!lp_drag(&s, LP_SATURATION, (int)s_lp.value.sat, x)) return false;
            continue;
        }

        if (lp_tabs() && sy >= LP_TAB_TOP && sy < LP_TAB_BOTTOM) {
            // Tabs are views: switching sends nothing to the light. Pressed while the finger
            // is on the tab's half of the band, switched on release there.
            const int tab = sx < lcd_width() / 2 ? 0 : 1;
            const int r = track_press_hit(tab == 0 ? LP_TAB_WHITE : LP_TAB_COLOR, LP_TAB_HIT[tab],
                                          tab == 0 ? "White" : "Color",
                                          tab == s_lp.tab ? BTN_PRIMARY : BTN_NEUTRAL, x, y);
            if (r < 0) return false;
            if (r == 1 && tab != s_lp.tab) {
                s_lp.tab = tab;
                ESP_LOGI(TAG, "Light tab: %s", tab == 0 ? "White" : "Color");
                lp_draw_tabs();
                lp_draw_tab_content();
                lp_draw_title();
                if (!flush_display()) return false;
            }
            continue;
        }

        // Presets: pressed look while down, applied on release over the button.
        if (s_lp.tab == 0 && lp_has(HA_CTL_COLOR_TEMP)) {
            int hit = -1;
            for (int k = 0; k < 3; k++) if (in_box(LP_PRESETS[k], sx, sy)) hit = k;
            if (hit >= 0) {
                const int r = track_press(LP_PRESETS[hit], LP_PRESET_NAMES[hit], BTN_NEUTRAL, x, y);
                if (r < 0) return false;
                if (r == 1) {
                    lp_edit(LP_KELVIN, lp_clamp(LP_PRESET_K[hit], l->min_kelvin, l->max_kelvin));
                    if (!flush_display()) return false;
                }
                continue;
            }
        }

        // Swatches: a ring while pressed, applied on release over the swatch.
        if (s_lp.tab == 1 && lp_has(HA_CTL_COLOR) && abs(sy - LP_SWATCH_Y) <= LP_SWATCH_R + 6) {
            int hit = -1;
            for (int k = 0; k < 8; k++) if (abs(sx - lp_swatch_x(k)) <= 19) hit = k;
            if (hit >= 0) {
                bool shown = true, inside = true;
                touch_state_t touch;
                lp_draw_swatch(hit, true);
                if (!flush_display()) return false;
                do {
                    inside = abs(x - lp_swatch_x(hit)) <= 19 && abs(y - LP_SWATCH_Y) <= LP_SWATCH_R + 6;
                    if (inside != shown) {
                        shown = inside;
                        lp_draw_swatch(hit, shown);
                        if (!flush_display()) return false;
                    }
                    delay_ms(POLL_MS);
                } while ((touch = poll_gesture(&x, &y, NULL, NULL)) == TOUCH_DOWN);
                lp_draw_swatch(hit, false);
                if (touch == TOUCH_UP && inside) {
                    lp_edit(LP_HUE, LP_SWATCH_HUES[hit]);
                }
                if (!flush_display()) return false;
                continue;
            }
        }

        int ex, ey;
        const int motion = lp_release(sx, sy, &ex, &ey);
        if (motion < 0) continue;
        const int dx = ex - sx, dy = ey - sy;
        if (motion > TAP_SLOP_PX + 8) {
            if (dx >= SWIPE_MIN_PX && abs(dx) >= 2 * abs(dy)) return true;   // swipe right: back
            continue;
        }
        if (sy < 26) {
            if (sx < 160) return true;   // back
            if (sx >= LP_PILL_X - 16) {
                esp_err_t err = ha_toggle(i);
                if (err != ESP_OK) ESP_LOGW(TAG, "Toggle %s: %s", s_lp.e.id, esp_err_to_name(err));
                ha_entity_get(i, &s_lp.e);
                lp_draw_title();
                if (!flush_display()) return false;
            }
            continue;
        }
    }
}

// ---- Power page: turn the screen off; a touch anywhere turns it back on ----

#define SCREEN_OFF_POLL_MS 100   // touch polling while the screen is off (auto power off)
#define SCREEN_OFF_CPU_MHZ 80     // reduced CPU clock while the screen is off

static bool s_slow_cpu_on_screen_off = true;

// Called from the power component on every state change (its lock held; keep it short).
// Idle needs modem power save: with WIFI_PS_NONE the radio keeps the chip out of light sleep.
static bool s_wifi_started;
static void on_power_state(power_state_t state, void *arg)
{
    if (!s_wifi_started) return;   // wifi_start sets WIFI_PS_NONE (CONFIG_WIFI_POWER_SAVE=n)
    const esp_err_t err = wifi_set_power_save(state == POWER_IDLE);
    if (err != ESP_OK) ESP_LOGW(TAG, "Wi-Fi power save: %s", esp_err_to_name(err));
}

// Change and save the power settings (from the Power page or POST /api/power).
// auto_on or timeout_s < 0 keeps that setting.
esp_err_t app_power_configure(int auto_on, int timeout_s)
{
    esp_err_t err = ESP_OK;
    if (timeout_s >= 0) {
        if (timeout_s < SETTINGS[SET_IDLE_S].min || timeout_s > SETTINGS[SET_IDLE_S].max) return ESP_ERR_INVALID_ARG;
        power_set_timeout_s(timeout_s);
        settings_set(SET_IDLE_S, timeout_s);
    }
    if (auto_on >= 0) {
        err = power_set_auto(auto_on != 0);
        if (err == ESP_OK) settings_set(SET_PM_AUTO, auto_on != 0);
    }
    return err;
}

static const box_t BTN_SCREEN_OFF = { 60, 112, 200, 48 };
static const box_t AUTO_POWER_ROW = { 16, 40, 288, 44 };

static void draw_auto_power_option(void)
{
    const box_t b = AUTO_POWER_ROW;
    const bool on = power_auto();
    lcd_round_box(b.x, b.y, b.w, b.h, BTN_R, 1, T->track, T->surface, T->bg);
    lcd_text_font(b.x + 12, b.y + 3, "Auto power saving", &font_atkinson16, T->text, T->surface);
    char line[48];
    if (on) snprintf(line, sizeof(line), "Idle after %d s: %d-%d MHz, light sleep", power_timeout_s(),
                     CONFIG_POWER_IDLE_MIN_MHZ, CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ);
    else snprintf(line, sizeof(line), "Off: %d MHz, no sleep, Wi-Fi always on", CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ);
    lcd_text_font(b.x + 12, b.y + 25, line, &font_atkinson12, T->dim, T->surface);
    draw_toggle((box_t){ b.x + b.w - 60, b.y + 9, 48, 26 }, on);
}

#if CONFIG_PM_ENABLE
static const box_t CPU_SLEEP_ROW = { 16, 168, 288, 44 };

static void draw_cpu_sleep_option(void)
{
    const box_t b = CPU_SLEEP_ROW;
    lcd_round_box(b.x, b.y, b.w, b.h, BTN_R, 1, T->track, T->surface, T->bg);
    lcd_text_font(b.x + 12, b.y + 3, "Slow CPU when screen is off", &font_atkinson16, T->text, T->surface);
    char clock[16];
    snprintf(clock, sizeof(clock), "%d MHz",
             s_slow_cpu_on_screen_off ? SCREEN_OFF_CPU_MHZ : CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ);
    lcd_text_font(b.x + 12, b.y + 25, clock, &font_atkinson12, T->dim, T->surface);
    draw_toggle((box_t){ b.x + b.w - 60, b.y + 9, 48, 26 }, s_slow_cpu_on_screen_off);
}
#endif

static void show_power(void)
{
    char ip[WIFI_IP_STR_SIZE];
    lcd_fill(T->bg);
    status_bar("Power", wifi_label(ip));
    draw_auto_power_option();
    char line[48];
    snprintf(line, sizeof(line), "Backlight %d%%. Wi-Fi and HA stay connected.", lcd_get_brightness());
    lcd_text_font(16, 90, line, &font_atkinson12, T->dim, T->bg);
    draw_button(BTN_SCREEN_OFF, "Screen off", BTN_PRIMARY, false);
#if CONFIG_PM_ENABLE
    draw_cpu_sleep_option();
#endif
    lcd_text_font(16, 222, "Touch anywhere to wake | Swipe right: Home", &font_atkinson12, T->dim, T->bg);
}

// Backlight off and panel asleep until the next touch. The panel keeps its image, so
// nothing is redrawn on wake. The waking touch is swallowed until the finger lifts.
static void screen_off(void)
{
    esp_err_t err = lcd_sleep(true);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Screen off failed: %s", esp_err_to_name(err));
        return;
    }
    const bool slow_cpu = s_slow_cpu_on_screen_off;
    if (slow_cpu) {
        const esp_err_t cap_err = power_set_cpu_cap(SCREEN_OFF_CPU_MHZ);
        if (cap_err != ESP_OK) ESP_LOGW(TAG, "Could not cap the CPU: %s", esp_err_to_name(cap_err));
    }
    power_idle_now();   // nothing to interact with until the next touch
    ESP_LOGI(TAG, "Screen off, CPU at most %d MHz", slow_cpu ? SCREEN_OFF_CPU_MHZ : CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ);
    int x, y;
    while (poll_gesture(&x, &y, NULL, NULL) != TOUCH_DOWN) {
        if (power_is_idle()) wait_input(IDLE_WAKE_MS, false);
        else delay_ms(SCREEN_OFF_POLL_MS);   // auto power saving off: poll as before
    }
    if (slow_cpu) power_set_cpu_cap(0);
    err = lcd_sleep(false);
    if (err != ESP_OK) ESP_LOGW(TAG, "Screen on failed: %s", esp_err_to_name(err));
    else ESP_LOGI(TAG, "Screen on");
    while (poll_gesture(&x, &y, NULL, NULL) == TOUCH_DOWN) {
        delay_ms(POLL_MS);
    }
}

static bool gallery(void)
{
    enum { PAGE_PHOTO, PAGE_RINGS, PAGE_GAMMA, PAGE_LINES, PAGE_PIXELS, PAGE_WIDGETS, PAGE_FONTS, PAGE_SUBPIXEL, PAGE_THEMES, PAGE_HOME, PAGE_POWER, PAGE_COUNT };
    static const char *const names[] = { "Cosmic Cliffs", "RGB rings", "Gamma", "Lines", "Pixel grid", "Widgets", "Fonts", "Subpixel", "Themes", "Home",
                                         "Power" };
    static int page = PAGE_PHOTO;
    int x, y;
    while (true) {
        uint32_t home_gen = page == PAGE_HOME ? ha_generation() : 0;
        bool home_wifi = page == PAGE_HOME && wifi_is_connected();
        esp_err_t err = ESP_OK;
        switch (page) {
        case PAGE_WIDGETS: show_widgets(); break;
        case PAGE_FONTS:   show_fonts(); break;
        case PAGE_SUBPIXEL: show_subpixel(); break;
        case PAGE_GAMMA:   show_gamma(); break;
        case PAGE_LINES:   show_lines(); break;
        case PAGE_PIXELS:  show_pixel_grid(); break;
        case PAGE_THEMES:  show_themes(); break;
        case PAGE_HOME:    update_home(true); break;
        case PAGE_POWER:   show_power(); break;
        default:
            err = page == PAGE_PHOTO ? show_photo() : show_gradients();
            if (err == ESP_OK) {
                center_text(lcd_height() - 11,
                            page == PAGE_PHOTO ? "Cosmic Cliffs | Swipe left | Tap to draw"
                                               : "RGB rings | Swipe left/right | Tap to draw",
                            1, LCD_WHITE, LCD_BLACK);
            } else {
                ESP_LOGW(TAG, "Could not show gallery page: %s", esp_err_to_name(err));
                lcd_fill(LCD_BLACK);
                center_text(110, "Tap to draw | Swipe for more", 2, LCD_WHITE, LCD_BLACK);
            }
        }
        if (!flush_display()) return false;
        ESP_LOGI(TAG, "Gallery: %s%s", names[page],
                 page == PAGE_LINES ? (s_lines_vertical ? " (vertical)" : " (horizontal)") : "");

        bool redraw = false;
        while (!redraw) {
            while (poll_gesture(&x, &y, NULL, NULL) != TOUCH_DOWN) {
                wait_input(page == PAGE_HOME ? HOME_IDLE_WAKE_MS : IDLE_WAKE_MS, false);
                // The Home page follows pushed states, the HA connection (both bump the
                // generation) and the Wi-Fi state without a touch.
                if (page == PAGE_HOME) {
                    const uint32_t gen = ha_generation();
                    const bool wifi = wifi_is_connected();
                    if (gen != home_gen || wifi != home_wifi) {
                        home_gen = gen;
                        home_wifi = wifi;
                        if (update_home(false) && !flush_display()) return false;
                    }
                }
            }
            const int start_x = x, start_y = y;
            if (page == PAGE_WIDGETS || page == PAGE_THEMES) {
                static const box_t boxes[] = { BTN_DRAW, BTN_OK, BTN_CANCEL };
                static const int styles[] = { BTN_PRIMARY, BTN_SECONDARY, BTN_NEUTRAL };
                const char *const widget_labels[] = { "Draw", "OK", "Cancel" };
                const char *const theme_labels[] = { "Start", "Edit", "Cancel" };
                int hit = -1;
                for (int i = 0; i < 3; i++) if (in_box(boxes[i], x, y)) hit = i;
                if (hit >= 0) {
                    const char *label = (page == PAGE_WIDGETS ? widget_labels : theme_labels)[hit];
                    int released = track_press(boxes[hit], label, styles[hit], x, y);
                    if (released < 0) return false;
                    if (released) {
                        ESP_LOGI(TAG, "Button: %s", label);
                        if (page == PAGE_WIDGETS && hit == 0) return true;   // Draw opens the canvas
                    }
                    continue;
                }
            }
            if (page == PAGE_POWER && in_box(BTN_SCREEN_OFF, x, y)) {
                const int released = track_press(BTN_SCREEN_OFF, "Screen off", BTN_PRIMARY, x, y);
                if (released < 0) return false;
                if (released) screen_off();
                continue;
            }
            if ((page == PAGE_WIDGETS || page == PAGE_THEMES) && y >= SLIDER_Y - 16 && y <= SLIDER_Y + 16) {
                if (!slider_drag(x)) return false;
                continue;
            }
            int dx = 0, dy = 0, max_motion = 0;
            touch_state_t touch;
            do {
                dx = x - start_x;
                dy = y - start_y;
                int motion = abs(dx) + abs(dy);
                if (motion > max_motion) max_motion = motion;
                delay_ms(POLL_MS);
            } while ((touch = poll_gesture(&x, &y, NULL, NULL)) == TOUCH_DOWN);
            if (touch == TOUCH_ERROR) continue;

            if (max_motion <= (page == PAGE_HOME ? HOME_TAP_SLOP_PX : TAP_SLOP_PX)) {
                if (page == PAGE_POWER) {
                    if (in_box(AUTO_POWER_ROW, start_x, start_y) && in_box(AUTO_POWER_ROW, x, y)) {
                        const esp_err_t perr = app_power_configure(!power_auto(), -1);
                        if (perr != ESP_OK) ESP_LOGW(TAG, "Auto power saving: %s", esp_err_to_name(perr));
                        draw_auto_power_option();
                        if (!flush_display()) return false;
                    }
#if CONFIG_PM_ENABLE
                    if (in_box(CPU_SLEEP_ROW, start_x, start_y) && in_box(CPU_SLEEP_ROW, x, y)) {
                        s_slow_cpu_on_screen_off = !s_slow_cpu_on_screen_off;
                        draw_cpu_sleep_option();
                        if (!flush_display()) return false;
                    }
#endif
                } else if (page == PAGE_WIDGETS) {
                    // Widget buttons are handled on touch-down above.
                } else if (page == PAGE_GAMMA) {
                    esp_err_t gerr = lcd_set_gamma((lcd_get_gamma() + 1) % lcd_gamma_count());
                    ESP_LOGI(TAG, "Gamma: %s (%s)", lcd_gamma_name(lcd_get_gamma()), esp_err_to_name(gerr));
                    redraw = true;
                } else if (page == PAGE_PIXELS) {
                    // A tap does nothing here, so the test pattern stays up.
                } else if (page == PAGE_LINES) {
                    s_lines_vertical = !s_lines_vertical;
                    redraw = true;
                } else if (page == PAGE_SUBPIXEL) {
                    s_subpixel_mode = (s_subpixel_mode + 1) % SUBPIXEL_MODE_COUNT;
                    redraw = true;
                } else if (page == PAGE_FONTS) {
                    s_pair = (s_pair + 1) % PAIR_COUNT;
                    redraw = true;
                } else if (page == PAGE_HOME) {
                    const int i = home_row_at(start_y);
                    ha_entity_t e;
                    if (i < 0 || !ha_entity_get(i, &e)) continue;
                    if (e.controls && start_x < LP_PILL_X - 16) {
                        if (!light_page(i)) return false;
                        redraw = true;   // back to Home
                    } else if (ha_type_switchable(e.type)) {
                        esp_err_t herr = ha_toggle(i);   // returns at once; the row shows the expected state
                        if (herr != ESP_OK) ESP_LOGW(TAG, "Toggle %s: %s", e.id, esp_err_to_name(herr));
                        if (update_home(false) && !flush_display()) return false;
                    }
                } else if (page == PAGE_THEMES) {
                    bool ok = true;
                    if (start_y < 26) {
                        redraw = true;   // the title redraws the page in the same theme
                    } else if (in_box((box_t){ TOGGLE.x - 40, TOGGLE.y - 10, TOGGLE.w + 50, TOGGLE.h + 20 }, start_x, start_y)) {
                        s_toggle = !s_toggle;
                        draw_toggle(TOGGLE, s_toggle);
                        ok = flush_display();
                    } else {
                        s_theme = (s_theme + 1) % THEME_COUNT;
                        ESP_LOGI(TAG, "Theme: %s", T->name);
                        redraw = true;
                    }
                    if (!ok) return false;
                } else {
                    return true;
                }
                continue;
            }
            if (page == PAGE_SUBPIXEL && abs(dy) >= SWIPE_MIN_PX && abs(dy) >= 2 * abs(dx)) {
                // Up: next mode, down: previous (left/right still change pages).
                s_subpixel_mode = (s_subpixel_mode + (dy < 0 ? 1 : SUBPIXEL_MODE_COUNT - 1)) % SUBPIXEL_MODE_COUNT;
                redraw = true;
            } else if (page == PAGE_HOME && abs(dy) >= SWIPE_MIN_PX && abs(dy) >= 2 * abs(dx)) {
                const int next = s_home_page + (dy < 0 ? 1 : -1);
                if (next >= 0 && next * HOME_ROWS < ha_entity_count()) {
                    s_home_page = next;
                    redraw = true;
                }
            } else if (abs(dx) >= SWIPE_MIN_PX && abs(dx) >= 2 * abs(dy)) {
                int next = page + (dx < 0 ? 1 : -1);
                if (next >= 0 && next < PAGE_COUNT) {
                    page = next;
                    redraw = true;
                }
            }
        }
    }
}

static void touch_screen_ready(void)
{
    lcd_fill(LCD_BLACK);
    lcd_frame(0, 0, lcd_width(), lcd_height(), 1, LCD_GREY);
    lcd_text(lcd_width() - 53, 8, "Gallery", 1, LCD_CYAN, LCD_BLACK);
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

static bool draw_canvas(void)
{
    int x, y, rx, ry;
    draw_timing_t start = start_timing();
    touch_screen_ready();
    if (!flush_display()) return false;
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
            power_activity();
            ESP_LOGI(TAG, "BOOT pressed: clearing");
            touch_screen_ready();
            if (!flush_display()) return false;
            down = false;
            board_leds_set(false);
            while (gpio_get_level(BOOT_BUTTON_GPIO) == 0) {
                delay_ms(POLL_MS);
            }
        }

        const bool now = poll_gesture(&x, &y, &rx, &ry) == TOUCH_DOWN;
        if (now && !down && x >= lcd_width() - GALLERY_BUTTON_W && y < GALLERY_BUTTON_H) {
            touch_state_t touch;
            do {
                delay_ms(POLL_MS);
                touch = poll_gesture(&x, &y, NULL, NULL);
            } while (touch == TOUCH_DOWN);
            if (touch == TOUCH_UP) return true;
            continue;
        }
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
            if (!flush_display()) return false;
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
        if (down) delay_ms(POLL_MS);
        else wait_input(IDLE_WAKE_MS, true);   // idle: sleep until touch or BOOT
    }
}

static void run_display(void)
{
    if (lcd_init() != ESP_OK) {
        // No built-in LCD on this board (or init failed): fast-blink the LEDs.
        for (bool on = true;; on = !on) {
            board_leds_set(on);
            delay_ms(100);
        }
    }
    // The screen is still black here: restore the saved brightness before any UI is drawn.
    const int brightness = settings_get(SET_BRIGHTNESS);
    if (brightness != lcd_get_brightness()) {
        const esp_err_t bl_err = lcd_set_brightness(brightness);
        if (bl_err == ESP_OK) ESP_LOGI(TAG, "Brightness %d%% (saved)", brightness);
        else ESP_LOGW(TAG, "Could not restore brightness: %s", esp_err_to_name(bl_err));
    }

    const esp_err_t gamma_err = lcd_set_gamma(2); // Adafruit
    if (gamma_err == ESP_OK) {
        ESP_LOGI(TAG, "Startup gamma: %s", lcd_gamma_name(lcd_get_gamma()));
    } else {
        ESP_LOGW(TAG, "Could not set startup gamma: %s", esp_err_to_name(gamma_err));
    }

    bool have_touch = touch_init() == ESP_OK;
    if (have_touch) {
        const esp_err_t irq_err = touch_irq_init(ui_event_from_isr, NULL);
        if (irq_err != ESP_OK) ESP_LOGW(TAG, "Touch interrupt unavailable (%s): idle polls every %d ms",
                                        esp_err_to_name(irq_err), IDLE_POLL_MS);
    }
    if (!benchmark("direct")) return;
#if CONFIG_SPIRAM
    // The framebuffer keeps a copy of the screen for GET /screenshot.bmp.
    esp_err_t err = lcd_enable_framebuffer();
    if (err == ESP_ERR_NO_MEM) {
        ESP_LOGW(TAG, "PSRAM framebuffer unavailable; using direct drawing (no screenshots)");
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
    // BOOT clears the canvas: in idle it is a wakeup source too (low level, like touch INT).
    if (touch_irq_ready() && gpio_wakeup_enable(BOOT_BUTTON_GPIO, GPIO_INTR_LOW_LEVEL) == ESP_OK &&
        gpio_isr_handler_add(BOOT_BUTTON_GPIO, boot_isr, NULL) == ESP_OK) {
        gpio_intr_disable(BOOT_BUTTON_GPIO);
        s_boot_irq = true;
    }

    if (!have_touch) {
        center_text(200, "touch not found", 2, LCD_RED, LCD_BLACK);
        flush_display();
        ESP_LOGE(TAG, "Touch unavailable; showing the intro only");
        return;
    }

    delay_ms(1500);
    while (gallery() && draw_canvas()) {}
    ui_stage("stopped");
}

static void ui_task(void *arg)
{
    run_display();
    ui_stage("stopped");
    vTaskDelete(NULL);
}

void app_main(void)
{
    ESP_LOGI(TAG, "Built-in LCD + touch demo");
    lcd_set_observer(ui_observe);
    board_log_chip_info();
    board_leds_init();
    // Before wifi_start: settings_init does the NVS init that Wi-Fi then reuses (it's idempotent).
    const esp_err_t settings_err = settings_init(SETTINGS, SET_COUNT);
    if (settings_err != ESP_OK) ESP_LOGW(TAG, "Settings: %s (using defaults)", esp_err_to_name(settings_err));
    s_ui_event = xSemaphoreCreateBinary();
    // Starts INTERACTIVE (CPU at its maximum, no light sleep) until the inactivity timeout.
    const esp_err_t power_err = power_init(settings_get(SET_PM_AUTO), settings_get(SET_IDLE_S), on_power_state, NULL);
    if (power_err != ESP_OK) ESP_LOGW(TAG, "Power management: %s", esp_err_to_name(power_err));
    const esp_err_t stats_err = sysstats_start();
    if (stats_err != ESP_OK) ESP_LOGW(TAG, "System stats: %s", esp_err_to_name(stats_err));
    // Non-blocking: the demo runs the same without Wi-Fi. Screenshots need the framebuffer.
    const esp_err_t wifi_err = wifi_start();
    if (wifi_err == ESP_OK) {
        s_wifi_started = true;
        web_start();
    } else if (wifi_err != ESP_ERR_NOT_FOUND) {
        ESP_LOGW(TAG, "Running offline: %s", esp_err_to_name(wifi_err));
    }
    ha_set_change_callback(ui_event, NULL);
    esp_err_t ha_err = ha_init();
    if (ha_err == ESP_OK && wifi_err == ESP_OK) ha_err = ha_start();
    if (ha_err != ESP_OK) ESP_LOGE(TAG, "Home Assistant init: %s", esp_err_to_name(ha_err));

    // Keep the original priority while isolating UI work from Wi-Fi on core 0.
    if (xTaskCreatePinnedToCore(ui_task, "ui", 6144, NULL, 1, NULL,
                                CONFIG_FREERTOS_NUMBER_OF_CORES - 1) != pdPASS) {
        ui_stage("task_failed");
        ESP_LOGE(TAG, "Could not start UI");
    }
}
