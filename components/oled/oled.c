#include <limits.h>
#include <string.h>
#include "oled.h"
#include "font5x7.h"
#include "board.h"
#include "driver/i2c_master.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_ssd1306.h"
#include "esp_log.h"
#include "esp_timer.h"

static const char *TAG = "oled";

#define I2C_PROBE_TIMEOUT_MS 50
// A full 128x64 upload needs about 93 ms on the wire at the minimum 100 kHz.
#define I2C_TRANSFER_TIMEOUT_MS 200
#define OLED_PAGE_HEIGHT 8
#define OLED_PAGE_COUNT (OLED_HEIGHT / OLED_PAGE_HEIGHT)
// Each write sends two 5-byte range transactions and a 2-byte data prefix
// (including I2C addresses). Use this to compare estimated wire costs.
#define OLED_WRITE_OVERHEAD_BYTES 12

_Static_assert(OLED_WIDTH >= 1 && OLED_WIDTH <= 128, "SSD1306 width must be 1–128 pixels");
_Static_assert(OLED_HEIGHT == 32 || OLED_HEIGHT == 64, "SSD1306 height must be 32 or 64 pixels");

// SSD1306 page layout: byte (x + W * (y / 8)), bit (y % 8); bit set = pixel lit.
static uint8_t s_fb[OLED_WIDTH * OLED_PAGE_COUNT];
static uint8_t s_prev_fb[sizeof(s_fb)];
static bool s_prev_valid;
static esp_lcd_panel_handle_t s_panel;
static esp_lcd_panel_io_handle_t s_io;
static bool s_power_on;
static bool s_all_on;

// SSD1306 "entire display on": 0xA5 lights every pixel regardless of RAM, 0xA4 shows RAM again.
#define SSD1306_CMD_ENTIRE_DISPLAY_RAM 0xA4
#define SSD1306_CMD_ENTIRE_DISPLAY_ON  0xA5

static void remember_frame(void)
{
    memcpy(s_prev_fb, s_fb, sizeof(s_fb));
    s_prev_valid = true;
}

static esp_err_t sync_panel(esp_lcd_panel_handle_t panel, esp_lcd_panel_io_handle_t io,
                            bool power, bool all_on, int64_t *frame_us)
{
    esp_err_t err = esp_lcd_panel_disp_on_off(panel, false);
    if (err == ESP_OK) err = esp_lcd_panel_init(panel);
    if (err == ESP_OK) err = esp_lcd_panel_invert_color(panel, false);
    if (err == ESP_OK) err = esp_lcd_panel_io_tx_param(io, SSD1306_CMD_ENTIRE_DISPLAY_RAM, NULL, 0);
    if (err == ESP_OK) {
        const int64_t start = frame_us ? esp_timer_get_time() : 0;
        err = esp_lcd_panel_draw_bitmap(panel, 0, 0, OLED_WIDTH, OLED_HEIGHT, s_fb);
        if (frame_us) *frame_us = esp_timer_get_time() - start;
    }
    if (err == ESP_OK && all_on) err = esp_lcd_panel_io_tx_param(io, SSD1306_CMD_ENTIRE_DISPLAY_ON, NULL, 0);
    if (err == ESP_OK && power) err = esp_lcd_panel_disp_on_off(panel, true);
    return err;
}

esp_err_t oled_init(void)
{
    if (s_panel) return ESP_OK;
    i2c_master_bus_handle_t bus;
    esp_lcd_panel_io_handle_t io = NULL;
    esp_lcd_panel_handle_t panel = NULL;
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

    err = i2c_master_probe(bus, CONFIG_OLED_I2C_ADDR, I2C_PROBE_TIMEOUT_MS);
    if (err != ESP_OK) {
        if (err == ESP_ERR_NOT_FOUND) {
            ESP_LOGE(TAG, "OLED not found at 0x%02X (SDA GPIO%d, SCL GPIO%d). Check wiring and power "
                      "(VIN -> 3.3V), SDA/SCL not swapped, or try address 0x3D in menuconfig.",
                     CONFIG_OLED_I2C_ADDR, BOARD_I2C_SDA_GPIO, BOARD_I2C_SCL_GPIO);
        }
        goto failed;
    }

    const esp_lcd_panel_io_i2c_config_t io_cfg = {
        .dev_addr = CONFIG_OLED_I2C_ADDR,
        .scl_speed_hz = CONFIG_OLED_I2C_HZ,
        .control_phase_bytes = 1,  // values per the SSD1306 datasheet / IDF i2c_oled example
        .lcd_cmd_bits = 8,
        .lcd_param_bits = 8,
        .dc_bit_offset = 6,
        .transaction_timeout_ms = I2C_TRANSFER_TIMEOUT_MS,
    };
    err = esp_lcd_new_panel_io_i2c(bus, &io_cfg, &io);
    if (err != ESP_OK) goto failed;

    esp_lcd_panel_ssd1306_config_t ssd_cfg = { .height = OLED_HEIGHT };
    const esp_lcd_panel_dev_config_t panel_cfg = {
        .bits_per_pixel = 1,
        .reset_gpio_num = -1,      // these modules have no reset pin
        .vendor_config = &ssd_cfg,
    };
    err = esp_lcd_new_panel_ssd1306(io, &panel_cfg, &panel);
    if (err == ESP_OK) err = esp_lcd_panel_reset(panel);
    if (err != ESP_OK) goto failed;

    // Write black before enabling the panel, even if display RAM survived an MCU reset.
    oled_clear();
    int64_t frame_us;
    err = sync_panel(panel, io, true, false, &frame_us);
    if (err != ESP_OK) goto failed;
    s_panel = panel;
    s_io = io;
    s_power_on = true;
    s_all_on = false;
    remember_frame();
    ESP_LOGI(TAG, "SSD1306 %dx%d ready at 0x%02X, I2C %d kHz, full frame: %d.%d ms",
             OLED_WIDTH, OLED_HEIGHT, CONFIG_OLED_I2C_ADDR, CONFIG_OLED_I2C_HZ / 1000,
             (int)(frame_us / 1000), (int)(frame_us % 1000 / 100));
    return ESP_OK;

failed:
    ESP_LOGE(TAG, "SSD1306 init failed: %s", esp_err_to_name(err));
    if (panel) esp_lcd_panel_del(panel);
    if (io) esp_lcd_panel_io_del(io);
    const esp_err_t cleanup_err = i2c_del_master_bus(bus);
    if (cleanup_err != ESP_OK) ESP_LOGE(TAG, "I2C bus cleanup failed: %s", esp_err_to_name(cleanup_err));
    return err;
}

static esp_err_t restore_panel(bool power, bool all_on)
{
    s_prev_valid = false;
    const esp_err_t err = sync_panel(s_panel, s_io, power, all_on, NULL);
    if (err == ESP_OK) {
        s_power_on = power;
        s_all_on = all_on;
        remember_frame();
    }
    return err;
}

esp_err_t oled_recover(void)
{
    if (!s_panel) return ESP_ERR_INVALID_STATE;
    return restore_panel(s_power_on, s_all_on);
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

    const int64_t right = (int64_t)x + w;
    const int64_t bottom = (int64_t)y + h;
    if (filled || w <= 2 || h <= 2) {
        oled_fill_rect(x, y, right, bottom);
        return;
    }

    const int64_t next_x = (int64_t)x + 1;
    const int64_t next_y = (int64_t)y + 1;
    oled_fill_rect(x, y, right, next_y);
    oled_fill_rect(x, bottom - 1, right, bottom);
    oled_fill_rect(x, next_y, next_x, bottom - 1);
    oled_fill_rect(right - 1, next_y, right, bottom - 1);
}

static void oled_draw_glyph(int x, int y, const uint8_t *glyph)
{
    if (x <= -FONT5X7_W || x >= OLED_WIDTH || y <= -FONT5X7_H || y >= OLED_HEIGHT) return;

    int page = y < 0 ? 0 : y / OLED_PAGE_HEIGHT;
    int first = x < 0 ? -x : 0;
    int end = OLED_WIDTH - x;
    if (end > FONT5X7_W) end = FONT5X7_W;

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

static int text_end(int x, const char *s, int scale, bool trailing_space)
{
    const size_t count = strlen(s);
    if (count == 0) return x;
    const int64_t advance = (int64_t)FONT5X7_ADVANCE * scale;
    const int64_t start = (int64_t)x - (trailing_space ? 0 : scale);
    if (count > (uint64_t)((INT_MAX - start) / advance)) return INT_MAX;
    return (int)(start + (int64_t)count * advance);
}

int oled_text(int x, int y, const char *s, int scale)
{
    scale = scale < 1 ? 1 : scale;
    const int next_x = text_end(x, s, scale, true);
    const int64_t advance = (int64_t)FONT5X7_ADVANCE * scale;
    const int64_t glyph_width = (int64_t)FONT5X7_W * scale;
    const int64_t glyph_height = (int64_t)FONT5X7_H * scale;
    if (y >= OLED_HEIGHT || y + glyph_height <= 0) return next_x;
    for (int64_t pen = x; *s && pen < OLED_WIDTH; s++, pen += advance) {
        if (pen + glyph_width <= 0) continue;
        const uint8_t *glyph = font5x7_glyph(*s);
        if (scale == 1) {
            oled_draw_glyph((int)pen, y, glyph);
            continue;
        }
        for (int col = 0; col < FONT5X7_W; col++) {
            const int64_t left = pen + (int64_t)col * scale;
            for (int row = 0; row < FONT5X7_H; row++) {
                if (glyph[col] & (1 << row)) {
                    const int64_t top = y + (int64_t)row * scale;
                    oled_fill_rect(left, top, left + scale, top + scale);
                }
            }
        }
    }
    return next_x;
}

int oled_text_width(const char *s, int scale)
{
    return text_end(0, s, scale < 1 ? 1 : scale, false);
}

typedef struct {
    uint8_t x_start, x_end;
    uint8_t page_start, page_end;
} oled_window_t;

// Two runs on one page are distinct only when at least 13 unchanged columns separate them.
#define OLED_MAX_PAGE_RUNS (1 + (OLED_WIDTH - 1) / (OLED_WRITE_OVERHEAD_BYTES + 2))
#define OLED_MAX_WINDOWS (OLED_PAGE_COUNT * OLED_MAX_PAGE_RUNS)

static size_t window_cost(oled_window_t w)
{
    return (w.x_end - w.x_start) * (w.page_end - w.page_start) + OLED_WRITE_OVERHEAD_BYTES;
}

static void add_window(oled_window_t run, oled_window_t *windows, size_t *count)
{
    size_t best = *count, saving = 0;
    oled_window_t best_window = run;
    for (size_t i = 0; i < *count; i++) {
        const oled_window_t above = windows[i];
        if (above.page_end != run.page_start) continue;
        const oled_window_t merged = {
            .x_start = above.x_start < run.x_start ? above.x_start : run.x_start,
            .x_end = above.x_end > run.x_end ? above.x_end : run.x_end,
            .page_start = above.page_start,
            .page_end = run.page_end,
        };
        const size_t separate = window_cost(above) + window_cost(run);
        const size_t together = window_cost(merged);
        if (together <= separate && (best == *count || separate - together > saving)) {
            best = i;
            saving = separate - together;
            best_window = merged;
        }
    }
    windows[best] = best_window;
    if (best == *count) (*count)++;
}

static size_t plan_windows(oled_window_t *windows)
{
    size_t count = 0;
    for (int page = 0; page < OLED_PAGE_COUNT; page++) {
        const uint8_t *cur = &s_fb[page * OLED_WIDTH];
        const uint8_t *prev = &s_prev_fb[page * OLED_WIDTH];
        if (memcmp(cur, prev, OLED_WIDTH) == 0) continue;
        for (int x = 0; x < OLED_WIDTH;) {
            if (cur[x] == prev[x]) {
                x++;
                continue;
            }
            const int start = x;
            int end = ++x;
            // A short unchanged gap costs less than opening a separate window.
            while (x < OLED_WIDTH && x - end <= OLED_WRITE_OVERHEAD_BYTES) {
                if (cur[x] != prev[x]) end = x + 1;
                x++;
            }
            add_window((oled_window_t){ start, end, page, page + 1 }, windows, &count);
        }
    }
    return count;
}

static esp_err_t send_window(oled_window_t w)
{
    const int width = w.x_end - w.x_start;
    const int pages = w.page_end - w.page_start;
    const uint8_t *pixels = &s_fb[w.page_start * OLED_WIDTH + w.x_start];
    if (width < OLED_WIDTH && pages > 1) {
        // Planning is complete, so the invalidated mirror can serve as packing space.
        for (int page = 0; page < pages; page++) {
            memcpy(&s_prev_fb[page * width], &pixels[page * OLED_WIDTH], width);
        }
        pixels = s_prev_fb;
    }
    return esp_lcd_panel_draw_bitmap(s_panel, w.x_start, w.page_start * OLED_PAGE_HEIGHT,
                                     w.x_end, w.page_end * OLED_PAGE_HEIGHT, pixels);
}

esp_err_t oled_show(void)
{
    if (!s_panel) return ESP_ERR_INVALID_STATE;
    if (!s_prev_valid) return oled_recover();

    oled_window_t windows[OLED_MAX_WINDOWS];
    const size_t count = plan_windows(windows);
    if (count == 0) return ESP_OK;
    size_t partial_cost = 0;
    for (size_t i = 0; i < count; i++) partial_cost += window_cost(windows[i]);

    // A failed transfer can leave both RAM and the controller configuration uncertain.
    s_prev_valid = false;
    if (partial_cost >= sizeof(s_fb) + OLED_WRITE_OVERHEAD_BYTES) {
        esp_err_t err = esp_lcd_panel_draw_bitmap(s_panel, 0, 0, OLED_WIDTH, OLED_HEIGHT, s_fb);
        if (err != ESP_OK) return err;
    } else {
        for (size_t i = 0; i < count; i++) {
            esp_err_t err = send_window(windows[i]);
            if (err != ESP_OK) return err;
        }
    }
    remember_frame();
    return ESP_OK;
}

esp_err_t oled_all_on(bool on)
{
    if (!s_panel) return ESP_ERR_INVALID_STATE;
    if (!s_prev_valid) return restore_panel(s_power_on, on);
    const esp_err_t err = esp_lcd_panel_io_tx_param(s_io, on ? SSD1306_CMD_ENTIRE_DISPLAY_ON : SSD1306_CMD_ENTIRE_DISPLAY_RAM,
                                                   NULL, 0);
    if (err == ESP_OK) s_all_on = on;
    else s_prev_valid = false;
    return err;
}

esp_err_t oled_power(bool on)
{
    if (!s_panel) return ESP_ERR_INVALID_STATE;
    if (!s_prev_valid) return restore_panel(on, s_all_on);
    const esp_err_t err = esp_lcd_panel_disp_on_off(s_panel, on);
    if (err == ESP_OK) s_power_on = on;
    else s_prev_valid = false;
    return err;
}
