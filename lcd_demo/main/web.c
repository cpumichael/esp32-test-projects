#include <stdint.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <inttypes.h>
#include "esp_clk_tree.h"
#include "esp_heap_caps.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "lcd.h"
#include "sysstats.h"
#include "web.h"
#include "ui_stats.h"
#include "power.h"
#include "touch.h"
#include "homeassistant.h"

static const char *TAG = "web";

#define SNAPSHOT_TIMEOUT_MS 500
#define BMP_HEADER_BYTES (14 + 40 + 12)   // file header, BITMAPINFOHEADER, RGB565 masks

static const char INDEX_HTML[] =
    "<!doctype html><html><head><meta charset=utf-8><meta name=viewport content='width=device-width'>"
    "<title>lcd_demo</title><style>body{background:#0e121e;color:#ccd;font-family:sans-serif;text-align:center}"
    "img{width:640px;max-width:100%;image-rendering:pixelated;border:1px solid #445;margin-top:12px}"
    "a,label{color:#0af;margin:0 8px}</style></head><body>"
    "<img id=s src=/screenshot.bmp alt=screenshot><p>"
    "<a href=# id=refresh>Refresh</a>"
    "<label><input type=checkbox id=auto> Auto (1 s)</label>"
    "<a href=/screenshot.bmp download=lcd.bmp>Download</a></p>"
    "<script>const s=document.getElementById('s'),a=document.getElementById('auto');"
    "let timer,request=0;"
    "function load(){clearTimeout(timer);s.src='/screenshot.bmp?t='+Date.now()+'&n='+ ++request}"
    "function schedule(){clearTimeout(timer);if(a.checked)timer=setTimeout(()=>{if(a.checked)load()},1000)}"
    "s.onload=s.onerror=schedule;"
    "a.onchange=()=>{if(a.checked)load();else clearTimeout(timer)};"
    "document.getElementById('refresh').onclick=e=>{e.preventDefault();load()};</script>"
    "</body></html>";

// ---- Screenshot instrumentation: socket-level counters, filled by a send override that calls
// the server's own default send, so what goes on the wire is unchanged. httpd runs handlers in
// one task, so plain statics are enough.
int httpd_default_send(httpd_handle_t hd, int sockfd, const char *buf, size_t buf_len, int flags);  // esp_http_server, not in its public header

#define SLOW_SEND_US 2000   // a send that took this long most likely waited for TCP send buffer space

typedef struct {
    uint32_t calls, slow;
    uint64_t bytes;
    int64_t us, max_us;
} send_stats_t;
static send_stats_t s_send;

static int counting_send(httpd_handle_t hd, int sockfd, const char *buf, size_t buf_len, int flags)
{
    const int64_t t = esp_timer_get_time();
    const int ret = httpd_default_send(hd, sockfd, buf, buf_len, flags);
    const int64_t dt = esp_timer_get_time() - t;
    s_send.calls++;
    s_send.us += dt;
    if (dt > s_send.max_us) s_send.max_us = dt;
    if (dt >= SLOW_SEND_US) s_send.slow++;
    if (ret > 0) s_send.bytes += ret;
    return ret;
}

// The whole BMP file (header, then pixels), in PSRAM, allocated on the first request. The pixels
// start at an even offset, so they can be written as uint16_t.
static uint8_t *s_bmp;

static void put16(uint8_t *p, uint16_t v) { p[0] = v; p[1] = v >> 8; }
static void put32(uint8_t *p, uint32_t v) { put16(p, v); put16(p + 2, v >> 16); }

static esp_err_t index_get(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    return httpd_resp_send(req, INDEX_HTML, sizeof(INDEX_HTML) - 1);
}

// 16-bit BMP with BI_BITFIELDS RGB565 masks, rows bottom-up. The snapshot writes the pixels
// straight into the file buffer behind the header, and the file goes out in one
// httpd_resp_send (Content-Length, no chunked encoding).
// Instrumented: one log line per request with the time of each stage and the socket writes.
static atomic_bool private_frame;

void web_private_frame(bool hidden) { private_frame = hidden; }

static esp_err_t screenshot_get(httpd_req_t *req)
{
    if (private_frame) {
        httpd_resp_set_status(req, "503 Service Unavailable");
        return httpd_resp_sendstr(req, "Private display");
    }
    const int64_t t0 = esp_timer_get_time();
    const int w = lcd_width(), h = lcd_height();
    if (w <= 0 || h <= 0) {
        httpd_resp_set_status(req, "503 Service Unavailable");
        return httpd_resp_sendstr(req, "This board has no LCD\n");
    }
    const uint32_t row_bytes = w * 2;   // 640: already a multiple of 4, so no row padding
    const uint32_t image_bytes = row_bytes * h, file_bytes = BMP_HEADER_BYTES + image_bytes;
    _Static_assert(BMP_HEADER_BYTES % 2 == 0, "pixels must start 2-byte aligned");
    if (!s_bmp) s_bmp = heap_caps_malloc(file_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_bmp) {
        httpd_resp_set_status(req, "503 Service Unavailable");
        return httpd_resp_sendstr(req, "No memory for the screenshot\n");
    }
    s_send = (send_stats_t){ 0 };
    httpd_sess_set_send_override(req->handle, httpd_req_to_sockfd(req), counting_send);

    // The chip is little-endian, so each uint16_t is already in BMP byte order.
    esp_err_t err = lcd_snapshot_bottom_up((uint16_t *)(s_bmp + BMP_HEADER_BYTES), SNAPSHOT_TIMEOUT_MS);
    int64_t wait_us, copy_us;
    lcd_snapshot_timing(&wait_us, &copy_us);
    if (err != ESP_OK) {
        httpd_resp_set_status(req, "503 Service Unavailable");
        return httpd_resp_sendstr(req, err == ESP_ERR_INVALID_STATE ? "No presented framebuffer\n"
                                      : err == ESP_ERR_TIMEOUT ? "Display snapshot timed out\n"
                                                               : "Snapshot failed\n");
    }
    const int64_t t_snap = esp_timer_get_time();

    uint8_t *hdr = s_bmp;
    memset(hdr, 0, BMP_HEADER_BYTES);
    hdr[0] = 'B';
    hdr[1] = 'M';
    put32(hdr + 2, file_bytes);
    put32(hdr + 10, BMP_HEADER_BYTES);
    put32(hdr + 14, 40);              // BITMAPINFOHEADER
    put32(hdr + 18, w);
    put32(hdr + 22, h);               // positive: rows bottom-up
    put16(hdr + 26, 1);
    put16(hdr + 28, 16);
    put32(hdr + 30, 3);               // BI_BITFIELDS
    put32(hdr + 34, image_bytes);
    put32(hdr + 38, 2835);            // 72 dpi
    put32(hdr + 42, 2835);
    put32(hdr + 54, 0xF800);          // red, green, blue masks
    put32(hdr + 58, 0x07E0);
    put32(hdr + 62, 0x001F);
    const int64_t encode_us = esp_timer_get_time() - t_snap;

    httpd_resp_set_type(req, "image/bmp");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    // Don't let browsers park idle keep-alive sockets in httpd's few slots during auto-refresh.
    httpd_resp_set_hdr(req, "Connection", "close");
    const int64_t t_send = esp_timer_get_time();
    const esp_err_t sent = httpd_resp_send(req, (const char *)s_bmp, file_bytes);
    const int64_t http_us = esp_timer_get_time() - t_send;
    if (sent != ESP_OK) {
        ESP_LOGW(TAG, "Screenshot: send failed after %d ms", (int)((esp_timer_get_time() - t0) / 1000));
        return sent;
    }
    const int64_t total_us = esp_timer_get_time() - t0;
    uint32_t hz = 0;
    esp_clk_tree_src_get_freq_hz(SOC_MOD_CLK_CPU, ESP_CLK_TREE_SRC_FREQ_PRECISION_CACHED, &hz);
    ESP_LOGI(TAG, "Screenshot @%" PRIu32 " MHz: total %" PRId64 " us, %" PRIu32 " KB/s | wait %" PRId64
                  " copy %" PRId64 " encode %" PRId64 " http %" PRId64 " (in send %" PRId64 ") us | file %"
                  PRIu32 " B, wire %" PRIu64 " B in %" PRIu32 " sends (avg %" PRIu64 " B, max %" PRId64
                  " us, %" PRIu32 " >= %d us)",
             hz / 1000000, total_us, (uint32_t)(s_send.bytes * 1000000 / 1024 / (total_us ? total_us : 1)),
             wait_us, copy_us, encode_us, http_us, s_send.us, file_bytes, s_send.bytes, s_send.calls,
             s_send.calls ? s_send.bytes / s_send.calls : 0, s_send.max_us, s_send.slow, SLOW_SEND_US);
    return ESP_OK;
}

// Latest sysstats snapshot as JSON. Allocates per request (not while sampling) and never
// waits for a new sample.
static esp_err_t stats_get(httpd_req_t *req)
{
    sysstats_snapshot_t *snap = malloc(sizeof(*snap));
    if (!snap) {
        httpd_resp_set_status(req, "503 Service Unavailable");
        return httpd_resp_sendstr(req, "No memory for the stats\n");
    }
    sysstats_get(snap);
    const size_t len = sysstats_format_json(snap, NULL, 0);
    char *json = malloc(len + UI_JSON_SIZE);
    if (!json) {
        free(snap);
        httpd_resp_set_status(req, "503 Service Unavailable");
        return httpd_resp_sendstr(req, "No memory for the stats\n");
    }
    sysstats_format_json(snap, json, len + 1);
    free(snap);
    int extra = ui_json(json + len - 1, UI_JSON_SIZE);
    if (extra < 0) {
        free(json);
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "UI statistics overflow");
    }
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    const esp_err_t err = httpd_resp_send(req, json, len - 1 + extra);
    free(json);
    return err;
}

// Power diagnostics, read on demand (nothing polls or logs periodically). Adds the touch
// interrupt count and INT level, which show whether the INT wakeup path works.
static esp_err_t power_get(httpd_req_t *req)
{
    char json[768];
    int len = power_info_json(json, sizeof(json) - 96);
    if (len < 0 || len >= (int)sizeof(json) - 96) {
        httpd_resp_set_status(req, "500 Internal Server Error");
        return httpd_resp_sendstr(req, "Power info too long\n");
    }
    len--;   // reopen the object to append the touch fields
    len += snprintf(json + len, sizeof(json) - len,
                    ",\"touch_irq_ready\":%s,\"touch_irqs\":%u,\"touch_int_low\":%s,"
                    "\"ha_connected\":%s,\"ha_generation\":%" PRIu32 "}",
                    touch_irq_ready() ? "true" : "false", touch_irq_count(), touch_int_active() ? "true" : "false",
                    ha_connected() ? "true" : "false", ha_generation());
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, json, len);
}

// esp_pm_dump_locks: every PM lock and (CONFIG_PM_PROFILING) time per CPU mode and sleep counts.
static esp_err_t power_locks_get(httpd_req_t *req)
{
    char *text = NULL;
    size_t size = 0;
    FILE *f = open_memstream(&text, &size);
    if (!f) {
        httpd_resp_set_status(req, "503 Service Unavailable");
        return httpd_resp_sendstr(req, "No memory\n");
    }
    const esp_err_t dump_err = power_dump_locks(f);
    fclose(f);
    httpd_resp_set_type(req, "text/plain");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    esp_err_t err;
    if (dump_err != ESP_OK) {
        err = httpd_resp_sendstr(req, "Power management is not enabled\n");
    } else {
        err = httpd_resp_send(req, text, size);
    }
    free(text);
    return err;
}

// POST /api/power?auto=0|1&timeout=<seconds>: change and save the settings (for A/B power
// measurements without touching the screen, which would make the board interactive).
static esp_err_t power_post(httpd_req_t *req)
{
    char query[64], value[12];
    int auto_on = -1, timeout_s = -1;
    if (httpd_req_get_url_query_str(req, query, sizeof(query)) == ESP_OK) {
        if (httpd_query_key_value(query, "auto", value, sizeof(value)) == ESP_OK) auto_on = atoi(value) != 0;
        if (httpd_query_key_value(query, "timeout", value, sizeof(value)) == ESP_OK) timeout_s = atoi(value);
    }
    if (auto_on < 0 && timeout_s < 0) {
        httpd_resp_set_status(req, "400 Bad Request");
        return httpd_resp_sendstr(req, "Use ?auto=0|1 and/or ?timeout=<5..3600 s>\n");
    }
    const esp_err_t err = app_power_configure(auto_on, timeout_s);
    if (err != ESP_OK) {
        httpd_resp_set_status(req, err == ESP_ERR_INVALID_ARG ? "400 Bad Request" : "500 Internal Server Error");
        return httpd_resp_sendstr(req, esp_err_to_name(err));
    }
    return power_get(req);
}

static httpd_handle_t server;

esp_err_t web_set_online(bool online)
{
    if (!online) {
        if (!server) return ESP_OK;
        esp_err_t err = httpd_stop(server);
        if (err == ESP_OK) {
            server = NULL;
            ESP_LOGI(TAG, "Operational HTTP stopped");
        }
        return err;
    }
    if (server) return ESP_OK;
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.lru_purge_enable = true;
    esp_err_t err = httpd_start(&server, &cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "HTTP server failed to start: %s", esp_err_to_name(err));
        return err;
    }
    static const httpd_uri_t routes[] = {
        { .uri = "/", .method = HTTP_GET, .handler = index_get },
        { .uri = "/screenshot.bmp", .method = HTTP_GET, .handler = screenshot_get },
        { .uri = "/api/stats", .method = HTTP_GET, .handler = stats_get },
        { .uri = "/api/power", .method = HTTP_GET, .handler = power_get },
        { .uri = "/api/power", .method = HTTP_POST, .handler = power_post },
        { .uri = "/api/power/locks", .method = HTTP_GET, .handler = power_locks_get },
    };
    for (size_t i = 0; i < sizeof(routes) / sizeof(routes[0]); i++) {
        err = httpd_register_uri_handler(server, &routes[i]);
        if (err != ESP_OK) {
            web_set_online(false);
            return err;
        }
    }
    ESP_LOGI(TAG, "HTTP server on port %d: /, /screenshot.bmp, /api/stats and /api/power", cfg.server_port);
    return ESP_OK;
}
