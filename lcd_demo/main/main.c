#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "jpeg_decoder.h"
#include "board.h"
#include "lcd.h"
#include "touch.h"
#include "homeassistant.h"
#include "web.h"
#include "wifi.h"

static const char *TAG = "lcd_demo";
extern const uint8_t cosmic_cliffs_start[] asm("_binary_cosmic_cliffs_jpg_start");
extern const uint8_t cosmic_cliffs_end[] asm("_binary_cosmic_cliffs_jpg_end");

#define BOOT_BUTTON_GPIO 0   // the BOOT button doubles as a GPIO after boot; clears the screen
#define POLL_MS          20
#define DOT_R            6
#define SWIPE_MIN_PX     42
#define TAP_SLOP_PX      12
#define GALLERY_BUTTON_W 60
#define GALLERY_BUTTON_H 25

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

    start = start_timing();
    for (int i = 0; i < 10; i++) {
        lcd_text_font(4, 20, "The quick brown fox jumps", &font_atkinson16, LCD_WHITE, LCD_BLACK);
        if (!flush_display()) return false;
    }
    log_draw_time("Benchmark atkinson16 25 chars", start, 10);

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


// ---- Themes: colour sets shared by the Widgets, Fonts and Themes pages ----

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
// secondary and neutral get an accent tint. Neither depends on the text colour, which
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

static void draw_toggle(bool on)
{
    const box_t b = TOGGLE;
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
static const char *wifi_label(void)
{
    return wifi_is_connected() ? wifi_ip_str() : "Wi-Fi offline";
}

static void show_widgets(void)
{
    lcd_fill(T->bg);
    status_bar("Widgets", NULL);
    const char *net = wifi_label();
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

// ---- Fonts page: every font in one colour pair; tap for the next pair ----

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
    lcd_text_font(lcd_width() - 8 - lcd_text_font_width("Tap: next colours", &font_atkinson12), footer_y,
                  "Tap: next colours", &font_atkinson12, lcd_mix(bg, fg, 150), bg);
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
    draw_toggle(s_toggle);

    s_slider_value = false;
    draw_slider(slider_percent(), -1);
    draw_button(BTN_DRAW, "Start", BTN_PRIMARY, false);
    draw_button(BTN_OK, "Edit", BTN_SECONDARY, false);
    draw_button(BTN_CANCEL, "Cancel", BTN_NEUTRAL, false);

    list_row(ROW1, "Wi-Fi", wifi_label(), true);
    list_row(ROW2, "Battery", "87%", false);
    lcd_text_font(16, 222, "Tap: next theme | title: redraw | hold slider: sweep", &font_atkinson12, T->dim, T->bg);
}

// Track a press that started inside button b: pressed while the finger is on the button,
// normal when it slides off. Returns 1 if released on the button, 0 if not, -1 on a
// display error.
static int track_press(box_t b, const char *label, int style, int x, int y)
{
    bool shown = true;
    draw_button(b, label, style, true);
    if (!flush_display()) return -1;
    bool inside = true;
    do {
        inside = in_box(b, x, y);
        if (inside != shown) {
            shown = inside;
            draw_button(b, label, style, shown);
            if (!flush_display()) return -1;
        }
        delay_ms(POLL_MS);
    } while (touch_read(&x, &y, NULL, NULL));
    if (shown) {
        draw_button(b, label, style, false);
        if (!flush_display()) return -1;
    }
    return inside ? 1 : 0;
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

// Drag the slider while the finger stays down. Holding still for LONG_PRESS_MS runs the sweep.
static bool slider_drag(int x)
{
    int shown = lcd_get_brightness();
    const int start_x = x;
    const int64_t start_us = esp_timer_get_time();
    bool moved = false;
    int y;
    do {
        if (!moved && abs(x - start_x) > TAP_SLOP_PX) moved = true;
        if (!moved) {
            if (esp_timer_get_time() - start_us >= LONG_PRESS_MS * 1000) {
                while (touch_read(&x, &y, NULL, NULL)) delay_ms(POLL_MS);
                return slider_sweep();
            }
            delay_ms(POLL_MS);
            continue;
        }
        int percent = SLIDER_MIN + (x - SLIDER_X) * (100 - SLIDER_MIN) / SLIDER_W;
        if (percent < SLIDER_MIN) percent = SLIDER_MIN;
        if (percent > 100) percent = 100;
        if (percent != shown) {
            lcd_set_brightness(percent);
            draw_slider(percent, shown < SLIDER_MIN ? SLIDER_MIN : shown);
            if (!flush_display()) return false;
            shown = percent;
        }
        delay_ms(POLL_MS);
    } while (touch_read(&x, &y, NULL, NULL));
    if (!moved) {
        // A short tap jumps the knob to the finger.
        int percent = SLIDER_MIN + (start_x - SLIDER_X) * (100 - SLIDER_MIN) / SLIDER_W;
        if (percent < SLIDER_MIN) percent = SLIDER_MIN;
        if (percent > 100) percent = 100;
        lcd_set_brightness(percent);
        draw_slider(percent, shown < SLIDER_MIN ? SLIDER_MIN : shown);
        if (!flush_display()) return false;
        shown = percent;
    }
    ESP_LOGI(TAG, "Brightness %d%%", shown);
    return true;
}

// ---- Home page: Home Assistant entities from ha_entities.json, refreshed by polling.
#define HOME_ROW_Y  30
#define HOME_ROW_H  26
#define HOME_ROWS   7

static void draw_home_row(int i)
{
    ha_entity_t e;
    if (!ha_entity_get(i, &e)) return;
    const int y = HOME_ROW_Y + i * HOME_ROW_H;
    lcd_rect(0, y, lcd_width(), HOME_ROW_H - 1, T->bg);
    lcd_text_font(12, y + 4, e.name, &font_atkinson16, T->text, T->bg);
    if (ha_type_switchable(e.type)) {
        // A small pill shows on/off; the value (if any) sits to its left.
        const int pw = 36, ph = 18, px = lcd_width() - 12 - pw, py = y + 4;
        const lcd_shape_t pill[] = {
            { px, py, pw, ph, ph / 2, e.valid && e.on ? T->accent : T->track },
            { e.valid && e.on ? px + pw - ph + 2 : px + 2, py + 2, ph - 4, ph - 4, (ph - 4) / 2,
              e.valid && e.on ? LCD_WHITE : T->dim },
        };
        lcd_round_layers(px, py, pw, ph, T->bg, pill, 2);
        if (e.has_value && e.on) {
            lcd_text_font(px - 8 - lcd_text_font_width(e.text, &font_atkinson14), y + 6, e.text,
                          &font_atkinson14, T->dim, T->bg);
        }
    } else {
        const uint16_t c = e.type == HA_BINARY_SENSOR && e.on ? T->accent : T->dim;
        lcd_text_font(lcd_width() - 12 - lcd_text_font_width(e.text, &font_atkinson16), y + 4, e.text,
                      &font_atkinson16, c, T->bg);
    }
    lcd_rect(8, y + HOME_ROW_H - 1, lcd_width() - 16, 1, T->track);
}

static void draw_home_footer(void)
{
    char msg[64];
    if (!ha_configured()) {
        snprintf(msg, sizeof(msg), "Set CONFIG_HA_URL and CONFIG_HA_TOKEN in secrets.defaults");
    } else if (!wifi_is_connected()) {
        snprintf(msg, sizeof(msg), "Wi-Fi offline");
    } else {
        snprintf(msg, sizeof(msg), "Tap a switch or light to toggle | %s", wifi_ip_str());
    }
    lcd_rect(0, 222, lcd_width(), 18, T->bg);
    lcd_text_font(12, 222, msg, &font_atkinson12, T->dim, T->bg);
}

static void show_home(void)
{
    char right[16];
    snprintf(right, sizeof(right), "%d entities", ha_entity_count());
    lcd_fill(T->bg);
    status_bar("Home", right);
    const int n = ha_entity_count() < HOME_ROWS ? ha_entity_count() : HOME_ROWS;
    for (int i = 0; i < n; i++) draw_home_row(i);
    if (n == 0) lcd_text_font(12, 40, "No entities in ha_entities.json", &font_atkinson16, T->dim, T->bg);
    draw_home_footer();
}

static int home_row_at(int y)
{
    const int i = (y - HOME_ROW_Y) / HOME_ROW_H;
    return y >= HOME_ROW_Y && i < HOME_ROWS && i < ha_entity_count() ? i : -1;
}

static bool gallery(void)
{
    enum { PAGE_PHOTO, PAGE_RINGS, PAGE_GAMMA, PAGE_WIDGETS, PAGE_FONTS, PAGE_THEMES, PAGE_HOME, PAGE_COUNT };
    static const char *const names[] = { "Cosmic Cliffs", "RGB rings", "Gamma", "Widgets", "Fonts", "Themes", "Home" };
    static int page = PAGE_PHOTO;
    int x, y;
    while (true) {
        esp_err_t err = ESP_OK;
        switch (page) {
        case PAGE_WIDGETS: show_widgets(); break;
        case PAGE_FONTS:   show_fonts(); break;
        case PAGE_GAMMA:   show_gamma(); break;
        case PAGE_THEMES:  show_themes(); break;
        case PAGE_HOME:    show_home(); break;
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
        ESP_LOGI(TAG, "Gallery: %s", names[page]);

        bool redraw = false;
        uint32_t home_gen = ha_generation();
        bool home_wifi = wifi_is_connected();
        while (!redraw) {
            while (!touch_read(&x, &y, NULL, NULL)) {
                delay_ms(POLL_MS);
                // The Home page follows polled states and the Wi-Fi state without a touch.
                if (page == PAGE_HOME && (ha_generation() != home_gen || wifi_is_connected() != home_wifi)) {
                    home_gen = ha_generation();
                    home_wifi = wifi_is_connected();
                    for (int i = 0; i < ha_entity_count() && i < HOME_ROWS; i++) draw_home_row(i);
                    draw_home_footer();
                    if (!flush_display()) return false;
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
            if ((page == PAGE_WIDGETS || page == PAGE_THEMES) && y >= SLIDER_Y - 16 && y <= SLIDER_Y + 16) {
                if (!slider_drag(x)) return false;
                continue;
            }
            int dx = 0, dy = 0, max_motion = 0;
            do {
                dx = x - start_x;
                dy = y - start_y;
                int motion = abs(dx) + abs(dy);
                if (motion > max_motion) max_motion = motion;
                delay_ms(POLL_MS);
            } while (touch_read(&x, &y, NULL, NULL));

            if (max_motion <= TAP_SLOP_PX) {
                if (page == PAGE_WIDGETS) {
                    // Buttons are handled on touch-down above; other taps do nothing here.
                } else if (page == PAGE_GAMMA) {
                    esp_err_t gerr = lcd_set_gamma((lcd_get_gamma() + 1) % lcd_gamma_count());
                    ESP_LOGI(TAG, "Gamma: %s (%s)", lcd_gamma_name(lcd_get_gamma()), esp_err_to_name(gerr));
                    redraw = true;
                } else if (page == PAGE_FONTS) {
                    s_pair = (s_pair + 1) % PAIR_COUNT;
                    redraw = true;
                } else if (page == PAGE_HOME) {
                    const int i = home_row_at(start_y);
                    ha_entity_t e;
                    if (i >= 0 && ha_entity_get(i, &e) && ha_type_switchable(e.type)) {
                        esp_err_t herr = ha_toggle(i);   // blocking, up to the HTTP timeout
                        if (herr != ESP_OK) ESP_LOGW(TAG, "Toggle %s: %s", e.id, esp_err_to_name(herr));
                        draw_home_row(i);
                        if (!flush_display()) return false;
                    }
                } else if (page == PAGE_THEMES) {
                    bool ok = true;
                    if (start_y < 26) {
                        redraw = true;   // the title redraws the page in the same theme
                    } else if (in_box((box_t){ TOGGLE.x - 40, TOGGLE.y - 10, TOGGLE.w + 50, TOGGLE.h + 20 }, start_x, start_y)) {
                        s_toggle = !s_toggle;
                        draw_toggle(s_toggle);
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
            if (abs(dx) >= SWIPE_MIN_PX && abs(dx) >= 2 * abs(dy)) {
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
            ESP_LOGI(TAG, "BOOT pressed: clearing");
            touch_screen_ready();
            if (!flush_display()) return false;
            down = false;
            board_leds_set(false);
            while (gpio_get_level(BOOT_BUTTON_GPIO) == 0) {
                delay_ms(POLL_MS);
            }
        }

        bool now = touch_read(&x, &y, &rx, &ry);
        if (now && !down && x >= lcd_width() - GALLERY_BUTTON_W && y < GALLERY_BUTTON_H) {
            do {
                delay_ms(POLL_MS);
            } while (touch_read(&x, &y, NULL, NULL));
            return true;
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
        delay_ms(POLL_MS);
    }
}

void app_main(void)
{
    ESP_LOGI(TAG, "Built-in LCD + touch demo");
    board_log_chip_info();
    board_leds_init();
    // Non-blocking: the demo runs the same without Wi-Fi. Screenshots need the framebuffer.
    wifi_start();
    web_start();
    if (ha_init() == ESP_OK) ha_start_polling();

    if (lcd_init() != ESP_OK) {
        // No built-in LCD on this board (or init failed): fast-blink the LEDs.
        for (bool on = true;; on = !on) {
            board_leds_set(on);
            delay_ms(100);
        }
    }

    bool have_touch = touch_init() == ESP_OK;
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

    if (!have_touch) {
        center_text(200, "touch not found", 2, LCD_RED, LCD_BLACK);
        flush_display();
        ESP_LOGE(TAG, "Touch unavailable; showing the intro only");
        return;
    }

    delay_ms(1500);
    while (gallery() && draw_canvas()) {}
}
