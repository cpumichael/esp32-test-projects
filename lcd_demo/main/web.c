#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "lcd.h"
#include "sysstats.h"
#include "web.h"

static const char *TAG = "web";

#define SNAPSHOT_TIMEOUT_MS 500
#define ROWS_PER_CHUNK 16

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

static uint16_t *s_shot;   // snapshot copy in PSRAM, allocated on the first request

static void put16(uint8_t *p, uint16_t v) { p[0] = v; p[1] = v >> 8; }
static void put32(uint8_t *p, uint32_t v) { put16(p, v); put16(p + 2, v >> 16); }

static esp_err_t index_get(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    return httpd_resp_send(req, INDEX_HTML, sizeof(INDEX_HTML) - 1);
}

// 16-bit BMP with BI_BITFIELDS RGB565 masks: the framebuffer pixels go out as they are.
static esp_err_t screenshot_get(httpd_req_t *req)
{
    const int w = lcd_width(), h = lcd_height();
    if (w <= 0 || h <= 0) {
        httpd_resp_set_status(req, "503 Service Unavailable");
        return httpd_resp_sendstr(req, "This board has no LCD\n");
    }
    if (!s_shot) s_shot = heap_caps_malloc((size_t)w * h * 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_shot) {
        httpd_resp_set_status(req, "503 Service Unavailable");
        return httpd_resp_sendstr(req, "No memory for the screenshot\n");
    }
    const int64_t t0 = esp_timer_get_time();
    esp_err_t err = lcd_snapshot(s_shot, SNAPSHOT_TIMEOUT_MS);
    if (err != ESP_OK) {
        httpd_resp_set_status(req, "503 Service Unavailable");
        return httpd_resp_sendstr(req, err == ESP_ERR_INVALID_STATE ? "No presented framebuffer\n"
                                      : err == ESP_ERR_TIMEOUT ? "Display snapshot timed out\n"
                                                               : "Snapshot failed\n");
    }
    const int64_t t_copy = esp_timer_get_time();

    const uint32_t row_bytes = w * 2;   // 640: already a multiple of 4
    const uint32_t data_offset = 14 + 40 + 12, image_bytes = row_bytes * h;
    uint8_t hdr[14 + 40 + 12] = { 'B', 'M' };
    put32(hdr + 2, data_offset + image_bytes);
    put32(hdr + 10, data_offset);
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

    httpd_resp_set_type(req, "image/bmp");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    // Don't let browsers park idle keep-alive sockets in httpd's few slots during auto-refresh.
    httpd_resp_set_hdr(req, "Connection", "close");
    if (httpd_resp_send_chunk(req, (const char *)hdr, sizeof(hdr)) != ESP_OK) {
        ESP_LOGW(TAG, "Screenshot: client went away during the header");
        return ESP_FAIL;
    }

    // Bottom-up rows; the chip is little-endian, so each uint16_t is already in BMP byte order.
    static uint8_t chunk[ROWS_PER_CHUNK * 320 * 2];
    const int rows_per_chunk = sizeof(chunk) / row_bytes;
    for (int y = h - 1; y >= 0;) {
        int n = 0;
        for (; n < rows_per_chunk && y >= 0; n++, y--) {
            memcpy(chunk + n * row_bytes, &s_shot[y * w], row_bytes);
        }
        if (httpd_resp_send_chunk(req, (const char *)chunk, n * row_bytes) != ESP_OK) {
            ESP_LOGW(TAG, "Screenshot: send failed after %d ms", (int)((esp_timer_get_time() - t0) / 1000));
            return ESP_FAIL;
        }
    }
    esp_err_t sent = httpd_resp_send_chunk(req, NULL, 0);
    if (sent != ESP_OK) {
        ESP_LOGW(TAG, "Screenshot: failed to finish response");
        return sent;
    }
    ESP_LOGI(TAG, "Screenshot: copy %d ms, total %d ms", (int)((t_copy - t0) / 1000),
             (int)((esp_timer_get_time() - t0) / 1000));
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
    char *json = malloc(len + 1);
    if (!json) {
        free(snap);
        httpd_resp_set_status(req, "503 Service Unavailable");
        return httpd_resp_sendstr(req, "No memory for the stats\n");
    }
    sysstats_format_json(snap, json, len + 1);
    free(snap);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    const esp_err_t err = httpd_resp_send(req, json, len);
    free(json);
    return err;
}

void web_start(void)
{
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.lru_purge_enable = true;
    httpd_handle_t server = NULL;
    esp_err_t err = httpd_start(&server, &cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "HTTP server failed to start: %s", esp_err_to_name(err));
        return;
    }
    static const httpd_uri_t routes[] = {
        { .uri = "/", .method = HTTP_GET, .handler = index_get },
        { .uri = "/screenshot.bmp", .method = HTTP_GET, .handler = screenshot_get },
        { .uri = "/api/stats", .method = HTTP_GET, .handler = stats_get },
    };
    for (size_t i = 0; i < sizeof(routes) / sizeof(routes[0]); i++) {
        httpd_register_uri_handler(server, &routes[i]);
    }
    ESP_LOGI(TAG, "HTTP server on port %d: /, /screenshot.bmp and /api/stats", cfg.server_port);
}
