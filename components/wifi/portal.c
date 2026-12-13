#include "setup_internal.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "lwip/sockets.h"
#include <stdio.h>
#include <string.h>

extern const char page[] asm("_binary_setup_html_start");
static httpd_handle_t server;
static struct ifreq interface;
static char token[33], origin[32];

static bool matches(httpd_req_t *req, const char *name, const char *expected)
{
    char value[48];
    return httpd_req_get_hdr_value_str(req, name, value, sizeof(value)) == ESP_OK &&
           !strcmp(value, expected);
}

static esp_err_t handle(httpd_req_t *req)
{
    // Only accept the displayed IPv4 literal, including on GET (DNS rebinding).
    if (!matches(req, "Host", origin + 7) || strchr(req->uri, '?'))
        return httpd_resp_send_err(req, HTTPD_403_FORBIDDEN, "Use the address on the display");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_set_hdr(req, "Content-Security-Policy",
        "default-src 'self'; style-src 'unsafe-inline'; script-src 'unsafe-inline'; frame-ancestors 'none'; form-action 'self'");
    if (req->method == HTTP_GET) {
        if (strcmp(req->uri, "/provision/status")) {
            httpd_resp_set_type(req, "text/html; charset=utf-8");
            return httpd_resp_sendstr(req, page);
        }
        const char *message;
        wifi_phase_t phase = setup_status(&message);
        char json[192];
        // Only fixed English messages, never form or network data.
        snprintf(json, sizeof(json), "{\"message\":\"%s\",\"ready\":%s,\"done\":%s}",
                 message, phase == NET_WAITING ? "true" : "false",
                 phase == NET_SUCCESS ? "true" : "false");
        httpd_resp_set_type(req, "application/json");
        httpd_resp_set_hdr(req, "X-Setup-Token", token);
        return httpd_resp_sendstr(req, json);
    }
    if (!matches(req, "Origin", origin) || !matches(req, "X-Setup-Token", token))
        return httpd_resp_send_err(req, HTTPD_403_FORBIDDEN, "Reload setup");
    if (!req->content_len || req->content_len > FORM_MAX ||
        (!matches(req, "Content-Type", "application/x-www-form-urlencoded;charset=UTF-8") &&
        !matches(req, "Content-Type", "application/x-www-form-urlencoded")))
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid request");
    char body[FORM_MAX];
    size_t n = 0;
    int64_t end = esp_timer_get_time() + 4000000;
    while (n < req->content_len && esp_timer_get_time() < end) {
        int got = httpd_req_recv(req, body + n, req->content_len - n);
        if (got <= 0) break;
        n += got;
    }
    credentials_t entry;
    bool valid = n == req->content_len && credentials_parse(body, n, &entry);
    wipe(body, sizeof(body));
    bool accepted = valid && setup_submit(&entry);
    wipe(&entry, sizeof(entry));
    if (!valid) return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid credentials");
    httpd_resp_set_status(req, accepted ? "202 Accepted" : "409 Conflict");
    return httpd_resp_sendstr(req, accepted ? "Checking" : "Setup unavailable");
}

esp_err_t portal_stop(void)
{
    if (server) {
        esp_err_t err = httpd_stop(server);
        if (err != ESP_OK) return err;
        server = NULL;
        ESP_LOGI("setup", "Portal stopped");
    }
    wipe(token, sizeof(token));
    return ESP_OK;
}

esp_err_t portal_start(esp_netif_t *ap, const char *url)
{
    esp_err_t err = esp_netif_get_netif_impl_name(ap, interface.ifr_name);
    if (err != ESP_OK || !interface.ifr_name[0]) return ESP_FAIL;
    snprintf(origin, sizeof(origin), "%s", url);
    uint8_t bytes[16];
    esp_fill_random(bytes, sizeof(bytes));
    for (int i = 0; i < sizeof(bytes); ++i) snprintf(token + 2*i, 3, "%02x", bytes[i]);
    wipe(bytes, sizeof(bytes));
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.if_name = &interface;
    cfg.recv_wait_timeout = cfg.send_wait_timeout = 2;
    cfg.lru_purge_enable = true;
    cfg.stack_size = 5120;
    cfg.max_open_sockets = 4;
    err = httpd_start(&server, &cfg);
    if (err != ESP_OK) return err;
    static const httpd_uri_t routes[] = {
        {.uri="/", .method=HTTP_GET, .handler=handle},
        {.uri="/provision", .method=HTTP_GET, .handler=handle},
        {.uri="/provision/status", .method=HTTP_GET, .handler=handle},
        {.uri="/provision/credentials", .method=HTTP_POST, .handler=handle}
    };
    for (int i = 0; i < sizeof(routes)/sizeof(routes[0]); ++i) {
        err = httpd_register_uri_handler(server, &routes[i]);
        if (err != ESP_OK) {
            portal_stop();
            return err;
        }
    }
    ESP_LOGI("setup", "Portal listening on AP interface");
    return ESP_OK;
}
