#include <string.h>
#include "oled.h"
#include "board.h"
#include "driver/i2c_master.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_ssd1306.h"
#include "esp_log.h"
#include "esp_timer.h"

static const char *TAG = "oled";

#define I2C_TIMEOUT_MS  50
#define OLED_PAGE_HEIGHT 8
#define OLED_PAGE_COUNT (OLED_HEIGHT / OLED_PAGE_HEIGHT)
// Each write sends two 5-byte range transactions and a 2-byte data prefix
// (including I2C addresses). Use this to compare estimated wire costs.
#define OLED_WRITE_OVERHEAD_BYTES 12

extern const uint8_t oled_font5x7[][5];   // font5x7.c, ASCII 0x20..0x7E

// SSD1306 page layout: byte (x + W * (y / 8)), bit (y % 8); bit set = pixel lit.
static uint8_t s_fb[OLED_WIDTH * OLED_PAGE_COUNT];
static uint8_t s_prev_fb[sizeof(s_fb)];
static bool s_prev_valid;
static esp_lcd_panel_handle_t s_panel;
static esp_lcd_panel_io_handle_t s_io;

// SSD1306 "entire display on": 0xA5 lights every pixel regardless of RAM, 0xA4 shows RAM again.
#define SSD1306_CMD_ENTIRE_DISPLAY_RAM 0xA4
#define SSD1306_CMD_ENTIRE_DISPLAY_ON  0xA5

esp_err_t oled_init(void)
{
    i2c_master_bus_handle_t bus;
    const i2c_master_bus_config_t bus_cfg = {
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .i2c_port = -1,                       // pick any free port
        .sda_io_num = BOARD_I2C_SDA_GPIO,
        .scl_io_num = BOARD_I2C_SCL_GPIO,
        .flags.enable_internal_pullup = true, // most OLED modules also have their own
    };
    esp_err_t err = i2c_new_master_bus(&bus_cfg, &bus);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "I2C bus init failed: %s", esp_err_to_name(err));
        return err;
    }

    if (i2c_master_probe(bus, CONFIG_OLED_I2C_ADDR, I2C_TIMEOUT_MS) != ESP_OK) {
        ESP_LOGE(TAG, "OLED not found at 0x%02X (SDA GPIO%d, SCL GPIO%d). Check wiring and power "
                      "(VIN -> 3.3V), SDA/SCL not swapped, or try address 0x3D in menuconfig.",
                 CONFIG_OLED_I2C_ADDR, BOARD_I2C_SDA_GPIO, BOARD_I2C_SCL_GPIO);
        i2c_del_master_bus(bus);
        return ESP_ERR_NOT_FOUND;
    }

    const esp_lcd_panel_io_i2c_config_t io_cfg = {
        .dev_addr = CONFIG_OLED_I2C_ADDR,
        .scl_speed_hz = CONFIG_OLED_I2C_HZ,
        .control_phase_bytes = 1,  // values per the SSD1306 datasheet / IDF i2c_oled example
        .lcd_cmd_bits = 8,
        .lcd_param_bits = 8,
        .dc_bit_offset = 6,
    };
    err = esp_lcd_new_panel_io_i2c(bus, &io_cfg, &s_io);
    if (err != ESP_OK) {
        return err;
    }

    esp_lcd_panel_ssd1306_config_t ssd_cfg = { .height = OLED_HEIGHT };
    const esp_lcd_panel_dev_config_t panel_cfg = {
        .bits_per_pixel = 1,
        .reset_gpio_num = -1,      // these modules have no reset pin
        .vendor_config = &ssd_cfg,
    };
    err = esp_lcd_new_panel_ssd1306(s_io, &panel_cfg, &s_panel);
    if (err == ESP_OK) err = esp_lcd_panel_reset(s_panel);
    if (err == ESP_OK) err = esp_lcd_panel_init(s_panel);
    if (err == ESP_OK) err = esp_lcd_panel_disp_on_off(s_panel, true);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "SSD1306 init failed: %s", esp_err_to_name(err));
        return err;
    }

    // Clear the screen, timing one full-frame transfer so the bus speed is visible in the log.
    s_prev_valid = false;
    oled_clear();
    int64_t t0 = esp_timer_get_time();
    err = oled_show();
    int64_t frame_us = esp_timer_get_time() - t0;
    ESP_LOGI(TAG, "SSD1306 %dx%d ready at 0x%02X, I2C %d kHz, full frame: %d.%d ms",
             OLED_WIDTH, OLED_HEIGHT, CONFIG_OLED_I2C_ADDR, CONFIG_OLED_I2C_HZ / 1000,
             (int)(frame_us / 1000), (int)(frame_us % 1000 / 100));
    return err;
}

void oled_clear(void)
{
    memset(s_fb, 0, sizeof(s_fb));
}

void oled_fill(bool on)
{
    memset(s_fb, on ? 0xFF : 0x00, sizeof(s_fb));
}

void oled_pixel(int x, int y, bool on)
{
    if (x < 0 || x >= OLED_WIDTH || y < 0 || y >= OLED_HEIGHT) {
        return;
    }
    uint8_t *b = &s_fb[x + OLED_WIDTH * (y / 8)];
    if (on) {
        *b |= 1 << (y % 8);
    } else {
        *b &= ~(1 << (y % 8));
    }
}

// Light a clipped region using one mask per SSD1306 page.
static void oled_fill_rect(int64_t left, int64_t top, int64_t right, int64_t bottom)
{
    if (left < 0) left = 0;
    if (top < 0) top = 0;
    if (right > OLED_WIDTH) right = OLED_WIDTH;
    if (bottom > OLED_HEIGHT) bottom = OLED_HEIGHT;
    if (left >= right || top >= bottom) return;

    int first_row = (int)top;
    int last_row = (int)bottom - 1;
    int first_page = first_row / OLED_PAGE_HEIGHT;
    int last_page = last_row / OLED_PAGE_HEIGHT;
    size_t width = (size_t)(right - left);
    for (int page = first_page; page <= last_page; page++) {
        uint8_t mask = UINT8_MAX;
        if (page == first_page) mask &= UINT8_MAX << (first_row % OLED_PAGE_HEIGHT);
        if (page == last_page) mask &= UINT8_MAX >> (OLED_PAGE_HEIGHT - 1 - last_row % OLED_PAGE_HEIGHT);
        uint8_t *dst = &s_fb[page * OLED_WIDTH + (int)left];
        if (mask == UINT8_MAX) {
            memset(dst, UINT8_MAX, width);
        } else {
            for (size_t col = 0; col < width; col++) {
                dst[col] |= mask;
            }
        }
    }
}

void oled_rect(int x, int y, int w, int h, bool filled)
{
    if (w <= 0 || h <= 0) return;

    int64_t right = (int64_t)x + w;
    int64_t bottom = (int64_t)y + h;
    if (filled || w <= 2 || h <= 2) {
        oled_fill_rect(x, y, right, bottom);
        return;
    }

    int64_t next_x = (int64_t)x + 1;
    int64_t next_y = (int64_t)y + 1;
    oled_fill_rect(x, y, right, next_y);
    oled_fill_rect(x, bottom - 1, right, bottom);
    oled_fill_rect(x, next_y, next_x, bottom - 1);
    oled_fill_rect(right - 1, next_y, right, bottom - 1);
}

static void oled_draw_glyph(int x, int y, const uint8_t *glyph)
{
    if (x <= -5 || x >= OLED_WIDTH || y <= -7 || y >= OLED_HEIGHT) return;

    int page = y < 0 ? 0 : y / OLED_PAGE_HEIGHT;
    int first = x < 0 ? -x : 0;
    int end = OLED_WIDTH - x;
    if (end > 5) end = 5;

    uint8_t *dst = &s_fb[page * OLED_WIDTH + x + first];
    for (int col = first; col < end; col++, dst++) {
        if (y < 0) {
            *dst |= glyph[col] >> -y;
        } else {
            uint16_t bits = (uint16_t)glyph[col] << (y % OLED_PAGE_HEIGHT);
            *dst |= (uint8_t)bits;
            if (page + 1 < OLED_PAGE_COUNT) {
                dst[OLED_WIDTH] |= (uint8_t)(bits >> OLED_PAGE_HEIGHT);
            }
        }
    }
}

int oled_text(int x, int y, const char *s, int scale)
{
    if (scale < 1) scale = 1;
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (c < 0x20 || c > 0x7E) c = '?';
        const uint8_t *glyph = oled_font5x7[c - 0x20];
        if (scale == 1) {
            oled_draw_glyph(x, y, glyph);
            x += 6;
            continue;
        }
        for (int col = 0; col < 5; col++) {
            for (int row = 0; row < 7; row++) {
                if (glyph[col] & (1 << row)) {
                    for (int dx = 0; dx < scale; dx++) {
                        for (int dy = 0; dy < scale; dy++) {
                            oled_pixel(x + col * scale + dx, y + row * scale + dy, true);
                        }
                    }
                }
            }
        }
        x += 6 * scale;
    }
    return x;
}

int oled_text_width(const char *s, int scale)
{
    int n = (int)strlen(s);
    return n ? n * 6 * scale - scale : 0;   // no trailing spacing column
}

esp_err_t oled_show(void)
{
    struct {
        int start;
        int end;
    } spans[OLED_PAGE_COUNT];
    size_t partial_cost = 0;
    if (s_prev_valid) {
        for (int page = 0; page < OLED_PAGE_COUNT; page++) {
            const uint8_t *cur = &s_fb[page * OLED_WIDTH];
            const uint8_t *prev = &s_prev_fb[page * OLED_WIDTH];
            int start = 0;
            int end = OLED_WIDTH;
            if (memcmp(cur, prev, OLED_WIDTH) == 0) {
                spans[page].start = spans[page].end = 0;
                continue;
            }
            while (cur[start] == prev[start]) start++;
            while (cur[end - 1] == prev[end - 1]) end--;
            spans[page].start = start;
            spans[page].end = end;
            partial_cost += end - start + OLED_WRITE_OVERHEAD_BYTES;
        }
        if (partial_cost == 0) return ESP_OK;
    }

    // A failed write may have reached display RAM in part. Send a full frame on retry.
    bool full_frame = !s_prev_valid || partial_cost >= sizeof(s_fb) + OLED_WRITE_OVERHEAD_BYTES;
    s_prev_valid = false;
    if (full_frame) {
        esp_err_t err = esp_lcd_panel_draw_bitmap(s_panel, 0, 0, OLED_WIDTH, OLED_HEIGHT, s_fb);
        if (err != ESP_OK) return err;
    } else {
        for (int page = 0; page < OLED_PAGE_COUNT; page++) {
            int start = spans[page].start;
            int end = spans[page].end;
            if (start == end) continue;
            int y = page * OLED_PAGE_HEIGHT;
            esp_err_t err = esp_lcd_panel_draw_bitmap(s_panel, start, y, end, y + OLED_PAGE_HEIGHT,
                                                     &s_fb[page * OLED_WIDTH + start]);
            if (err != ESP_OK) return err;
        }
    }
    memcpy(s_prev_fb, s_fb, sizeof(s_fb));
    s_prev_valid = true;
    return ESP_OK;
}

esp_err_t oled_all_on(bool on)
{
    return esp_lcd_panel_io_tx_param(s_io, on ? SSD1306_CMD_ENTIRE_DISPLAY_ON : SSD1306_CMD_ENTIRE_DISPLAY_RAM, NULL, 0);
}

esp_err_t oled_power(bool on)
{
    return esp_lcd_panel_disp_on_off(s_panel, on);
}
