#include "setup_core.h"
#include <string.h>

void wipe(void *data, size_t len)
{
    volatile unsigned char *p = data;
    while (len--) *p++ = 0;
}

static int hex(unsigned char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

static bool valid(const credentials_t *c)
{
    if (!c->ssid[0] || !memchr(c->ssid, 0, sizeof(c->ssid)) ||
        !memchr(c->password, 0, sizeof(c->password))) return false;
    size_t n = strlen(c->password);
    if (n < 8) return false;
    for (size_t i = 0; i < n; i++) {
        unsigned char ch = c->password[i];
        if (ch < 32 || ch > 126 || (n == 64 && hex(ch) < 0)) return false;
    }
    for (const unsigned char *p = (const unsigned char *)c->ssid; *p; p++)
        if (*p < 32 || *p == 127) return false;
    return true;
}

// V1: version, byte counts, 32 SSID bytes and 64 password bytes, zero padded.
bool credentials_encode(const credentials_t *c, uint8_t *r)
{
    if (!valid(c)) return false;
    memset(r, 0, RECORD_BYTES);
    r[0] = 1;
    r[1] = strlen(c->ssid);
    r[2] = strlen(c->password);
    memcpy(r + 3, c->ssid, r[1]);
    memcpy(r + 35, c->password, r[2]);
    return true;
}

bool credentials_decode(const uint8_t *r, size_t size, credentials_t *out)
{
    wipe(out, sizeof(*out));
    if (size != RECORD_BYTES || r[0] != 1 || r[1] > 32 || r[2] > 64) return false;
    memcpy(out->ssid, r + 3, r[1]);
    memcpy(out->password, r + 35, r[2]);
    uint8_t check[RECORD_BYTES];
    bool ok = credentials_encode(out, check) && memcmp(check, r, sizeof(check)) == 0;
    wipe(check, sizeof(check));
    if (!ok) wipe(out, sizeof(*out));
    return ok;
}

static bool field(const char *p, size_t size, char *dest, size_t capacity)
{
    size_t used = 0;
    for (size_t i = 0; i < size; i++) {
        unsigned char c = p[i];
        if (c == '%') {
            if (i + 2 >= size) return false;
            int a = hex(p[i + 1]), b = hex(p[i + 2]);
            if (a < 0 || b < 0) return false;
            c = a * 16 + b;
            i += 2;
        } else if (c == '+') c = ' ';
        else if (c == '&' || c == '=') return false;
        if (!c || used >= capacity - 1) return false;
        dest[used++] = c;
    }
    return true;
}

bool credentials_parse(const char *p, size_t size, credentials_t *out)
{
    wipe(out, sizeof(*out));
    if (size > FORM_MAX || size < 15 || memcmp(p, "ssid=", 5)) return false;
    const char *sep = memchr(p, '&', size);
    if (!sep || p + size - sep < 10 || memcmp(sep, "&password=", 10)) return false;
    if (field(p + 5, sep - (p + 5), out->ssid, sizeof(out->ssid)) &&
        field(sep + 10, p + size - (sep + 10), out->password, sizeof(out->password)) &&
        valid(out)) return true;
    wipe(out, sizeof(*out));
    return false;
}

bool setup_action_allowed(wifi_phase_t phase, bool configured, bool occupied, wifi_action_t action)
{
    if (occupied || phase == NET_BOOT) return false;
    if (action == WIFI_CANCEL_SETUP)
        return configured && phase >= NET_STARTING_SETUP && phase <= NET_DHCP;
    if (phase != NET_CONNECTING && phase != NET_RETRY && phase != NET_ONLINE && phase != NET_ERROR)
        return false;
    return action == WIFI_RECONFIGURE || (action == WIFI_FORGET && configured);
}

bool setup_can_save(wifi_phase_t phase, bool cancel_pending, uint32_t event_epoch,
                    uint32_t active_epoch, uint32_t event_ip, uint32_t live_ip,
                    const uint8_t expected[6], const uint8_t live[6])
{
    return phase == NET_DHCP && !cancel_pending && event_epoch == active_epoch &&
           event_ip && event_ip == live_ip && !memcmp(expected, live, 6);
}
