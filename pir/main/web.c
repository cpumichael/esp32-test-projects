#include <inttypes.h>
#include <stdio.h>
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "pir_state.h"
#include "web.h"

static const char *TAG = "web";

// index.html is embedded into the firmware by EMBED_TXTFILES in CMakeLists.txt.
extern const char index_html_start[] asm("_binary_index_html_start");
extern const char index_html_end[] asm("_binary_index_html_end");

static esp_err_t index_get(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    // EMBED_TXTFILES appends a NUL terminator; don't send it.
    return httpd_resp_send(req, index_html_start, index_html_end - index_html_start - 1);
}

static esp_err_t state_get(httpd_req_t *req)
{
    pir_state_t s = pir_state_get();
    int64_t now_us = esp_timer_get_time();

    char last[24] = "null";
    if (s.last_motion_us >= 0) {
        snprintf(last, sizeof(last), "%" PRId64, (now_us - s.last_motion_us) / 1000000);
    }

    char body[160];
    snprintf(body, sizeof(body),
             "{\"motion\":%s,\"last_motion_s_ago\":%s,\"motion_count\":%" PRIu32 ",\"uptime_s\":%" PRId64 "}",
             s.motion ? "true" : "false", last, s.motion_count, now_us / 1000000);

    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_sendstr(req, body);
}

void web_start(void)
{
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    httpd_handle_t server = NULL;
    esp_err_t err = httpd_start(&server, &cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "HTTP server failed to start: %s", esp_err_to_name(err));
        return;
    }

    static const httpd_uri_t routes[] = {
        { .uri = "/",          .method = HTTP_GET, .handler = index_get },
        { .uri = "/api/state", .method = HTTP_GET, .handler = state_get },
    };
    for (size_t i = 0; i < sizeof(routes) / sizeof(routes[0]); i++) {
        httpd_register_uri_handler(server, &routes[i]);
    }
    ESP_LOGI(TAG, "HTTP server on port %d", cfg.server_port);
}
