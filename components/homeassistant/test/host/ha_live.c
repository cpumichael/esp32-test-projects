// Live check against the real Home Assistant over its WebSocket API, using the firmware's
// ha_core message building and parsing over libcurl:  tools/test_ha.sh --live [--toggle <entity_id>]
// Reads CONFIG_HA_URL / CONFIG_HA_TOKEN from secrets.defaults and the entities from
// ha_entities.json. The token is never printed, only its length. Needs a libcurl with
// WebSocket support (Homebrew curl; tools/test_ha.sh finds it).
#include <curl/curl.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ha_core.h"

static char s_url[256], s_token[1024];

// Read KEY="value" from secrets.defaults. Reports lines that lack the CONFIG_ prefix,
// without their values.
static bool read_secret(const char *path, const char *key, char *out, size_t size)
{
    FILE *f = fopen(path, "r");
    if (!f) return false;
    char line[2048];
    bool found = false;
    const char *bare = key + strlen("CONFIG_");
    int lineno = 0;
    while (fgets(line, sizeof(line), f)) {
        lineno++;
        const size_t klen = strlen(key);
        if (strncmp(line, key, klen) == 0 && line[klen] == '=' && line[klen + 1] == '"') {
            char *start = line + klen + 2, *end = strrchr(start, '"');
            if (end && (size_t)(end - start) < size) {
                memcpy(out, start, end - start);
                out[end - start] = '\0';
                found = true;
            }
        } else if (strncmp(line, bare, strlen(bare)) == 0 && line[strlen(bare)] == '=') {
            printf("secrets.defaults line %d: %s=... is missing the CONFIG_ prefix (ESP-IDF ignores it)\n",
                   lineno, bare);
        }
    }
    fclose(f);
    return found;
}

// ---- WebSocket over libcurl (CONNECT_ONLY = 2: libcurl does the upgrade, we send/recv frames)

static CURL *s_ws;
static char *s_msg;          // last received message (owned)

// Receive one complete text message (all fragments) within timeout_ms. libcurl answers
// pings itself. Returns false on timeout or error.
static bool ws_recv(int timeout_ms)
{
    free(s_msg);
    s_msg = NULL;
    size_t len = 0, cap = 0;
    curl_socket_t sock;
    curl_easy_getinfo(s_ws, CURLINFO_ACTIVESOCKET, &sock);
    for (;;) {
        char chunk[4096];
        size_t got = 0;
        const struct curl_ws_frame *meta = NULL;
        CURLcode rc = curl_ws_recv(s_ws, chunk, sizeof(chunk), &got, &meta);
        if (rc == CURLE_AGAIN) {
            struct pollfd p = { .fd = sock, .events = POLLIN };
            if (poll(&p, 1, timeout_ms) <= 0) return false;
            continue;
        }
        if (rc != CURLE_OK) {
            printf("  ws receive: %s\n", curl_easy_strerror(rc));
            return false;
        }
        if (!(meta->flags & CURLWS_TEXT)) continue;   // pong, close, binary
        if (len + got + 1 > cap) {
            cap = (len + got + 1) * 2;
            char *grown = realloc(s_msg, cap);
            if (!grown) return false;
            s_msg = grown;
        }
        memcpy(s_msg + len, chunk, got);
        len += got;
        s_msg[len] = '\0';
        if (meta->bytesleft == 0 && !(meta->flags & CURLWS_CONT)) return true;
    }
}

static bool ws_send(char *msg)   // frees msg
{
    if (!msg) return false;
    size_t sent = 0;
    CURLcode rc = curl_ws_send(s_ws, msg, strlen(msg), &sent, 0, CURLWS_TEXT);
    free(msg);
    if (rc != CURLE_OK) printf("  ws send: %s\n", curl_easy_strerror(rc));
    return rc == CURLE_OK;
}

static ha_entity_t s_entities[HA_MAX_ENTITIES];
static ha_raw_t s_raw[HA_MAX_ENTITIES];
static int s_count;
static uint32_t s_seen;      // entities with an initial state

// Receive and apply messages until result `id` arrives (or, with id 0, until timeout).
// Returns the result's success; *changed collects the entities that events touched.
static bool pump(int id, int timeout_ms, uint32_t *changed, ha_ws_msg_t *result)
{
    ha_ws_msg_t m;
    while (ws_recv(timeout_ms)) {
        ha_core_ws_message(s_msg, s_entities, s_count, s_raw, &m);
        if (m.kind == HA_WS_EVENT && changed) *changed |= m.changed;
        if (m.kind == HA_WS_RESULT && m.id == id) {
            if (result) *result = m;
            return m.success;
        }
    }
    if (result) memset(result, 0, sizeof(*result));
    return false;
}

static void print_entity(int i)
{
    ha_reading_t r;
    ha_core_reading(&s_entities[i], &s_raw[i], &r);
    printf("  %-48s ", s_entities[i].id);
    if (!s_raw[i].has_state) printf("no state (unknown entity_id?)\n");
    else printf("-> %s, \"%s\"%s\n", r.on ? "on" : "off", r.text, r.has_value ? " (number)" : "");
    if (s_entities[i].controls && s_raw[i].has_state) {
        ha_light_t l;
        ha_core_light(&s_entities[i], &s_raw[i], &l);
        static const char *const MODES[] = { "none", "white", "color" };
        printf("     light: mode %s, brightness %s%d%%, %d K (range %d-%d)%s, hue %.1f sat %.1f%s\n", MODES[l.mode],
               l.has_brightness ? "" : "n/a ", l.brightness_pct, l.kelvin, l.min_kelvin, l.max_kelvin,
               !l.has_kelvin ? " n/a" : l.kelvin_estimated ? " estimated" : "", l.hue, l.sat, l.has_hs ? "" : " n/a");
    }
}

static bool set_on(int i, int id, bool on)
{
    char *msg = ha_core_toggle_msg(id, &s_entities[i], on);
    if (!msg) {
        printf("  %s can't be switched (type %s)\n", s_entities[i].id, ha_type_name(s_entities[i].type));
        return false;
    }
    printf("  call_service %s %s\n", on ? "on" : "off", s_entities[i].id);
    ha_ws_msg_t res;
    if (!ws_send(msg)) return false;
    const bool ok = pump(id, 5000, NULL, &res);
    if (!ok) printf("  -> failed%s%s\n", res.error[0] ? ": " : " (no result)", res.error);
    return ok;
}

static void log_warning(const char *msg) { printf("  warning: %s\n", msg); }

int ha_live_main(int argc, char **argv)
{
    // argv: --live <repo root> [--toggle <entity_id>]
    if (argc < 2) {
        fprintf(stderr, "usage: --live <repo root> [--toggle <entity_id>]\n");
        return 2;
    }
    const char *root = argv[1];
    const char *toggle = argc >= 4 && strcmp(argv[2], "--toggle") == 0 ? argv[3] : NULL;
    char path[1024];

    snprintf(path, sizeof(path), "%s/secrets.defaults", root);
    const bool have_url = read_secret(path, "CONFIG_HA_URL", s_url, sizeof(s_url));
    const bool have_token = read_secret(path, "CONFIG_HA_TOKEN", s_token, sizeof(s_token));
    printf("secrets.defaults: CONFIG_HA_URL %s, CONFIG_HA_TOKEN %s",
           have_url ? s_url : "missing", have_token ? "present" : "missing");
    if (have_token) printf(" (%zu chars)", strlen(s_token));
    printf("\n");
    if (!have_url || !have_token) return 1;
    char ws_url[300];
    if (!ha_core_ws_url(s_url, ws_url, sizeof(ws_url))) {
        printf("CONFIG_HA_URL must start with http:// or https://\n");
        return 1;
    }

    snprintf(path, sizeof(path), "%s/ha_entities.json", root);
    FILE *f = fopen(path, "rb");
    if (!f) {
        printf("ha_entities.json not found at the repo root (copy ha_entities.example.json)\n");
        return 1;
    }
    static char json[65536];
    size_t n = fread(json, 1, sizeof(json) - 1, f);
    json[n] = '\0';
    fclose(f);
    ha_core_set_log(log_warning);
    s_count = ha_core_parse_entities(json, s_entities, HA_MAX_ENTITIES);
    printf("ha_entities.json: %d entities\n", s_count);
    if (s_count <= 0) return 1;

    curl_global_init(CURL_GLOBAL_DEFAULT);
    s_ws = curl_easy_init();
    curl_easy_setopt(s_ws, CURLOPT_URL, ws_url);
    curl_easy_setopt(s_ws, CURLOPT_CONNECT_ONLY, 2L);
    curl_easy_setopt(s_ws, CURLOPT_CONNECTTIMEOUT, 5L);
    CURLcode rc = curl_easy_perform(s_ws);
    long status = 0;
    curl_easy_getinfo(s_ws, CURLINFO_RESPONSE_CODE, &status);
    printf("Connect %s -> %s (HTTP %ld)\n", ws_url, rc == CURLE_OK ? "OK" : curl_easy_strerror(rc), status);
    int result = 1;
    ha_ws_msg_t m;
    if (rc != CURLE_OK) goto done;

    // auth_required -> auth -> auth_ok / auth_invalid
    if (!ws_recv(5000)) goto done;
    ha_core_ws_message(s_msg, NULL, 0, NULL, &m);
    if (m.kind != HA_WS_AUTH_REQUIRED) {
        printf("Expected auth_required, got %.80s\n", s_msg);
        goto done;
    }
    ws_send(ha_core_auth_msg(s_token));
    memset(s_token, 0, sizeof(s_token));
    if (!ws_recv(5000)) goto done;
    ha_core_ws_message(s_msg, NULL, 0, NULL, &m);
    printf("Auth: %s%s%s\n", m.kind == HA_WS_AUTH_OK ? "ok" : "FAILED", m.error[0] ? ": " : "", m.error);
    if (m.kind != HA_WS_AUTH_OK) {
        if (m.kind == HA_WS_AUTH_INVALID) printf("  token rejected: check CONFIG_HA_TOKEN\n");
        goto done;
    }

    // One subscription per entity, as the firmware does; collect the initial states.
    for (int i = 0; i < s_count; i++) ws_send(ha_core_subscribe_msg(i + 1, &s_entities[i], 1));
    int answered = 0, failed = 0;
    while (answered < s_count || s_seen != (s_count == 32 ? 0xffffffffu : (1u << s_count) - 1)) {
        if (!ws_recv(answered < s_count ? 5000 : 1000)) break;   // unknown ids never send a state
        ha_core_ws_message(s_msg, s_entities, s_count, s_raw, &m);
        if (m.kind == HA_WS_EVENT) s_seen |= m.changed;
        if (m.kind == HA_WS_RESULT && m.id >= 1 && m.id <= s_count) {
            answered++;
            if (!m.success) {
                failed++;
                printf("  subscribe %s: %s\n", s_entities[m.id - 1].id, m.error);
            }
        }
    }
    int ok = 0;
    for (int i = 0; i < s_count; i++) {
        print_entity(i);
        if (s_raw[i].has_state) ok++;
    }
    printf("%d/%d subscriptions answered, %d failed; %d/%d entities have a state\n", answered, s_count, failed, ok,
           s_count);
    result = answered == s_count && failed == 0 && ok == s_count ? 0 : 1;

    if (toggle) {
        int i = 0;
        while (i < s_count && strcmp(s_entities[i].id, toggle) != 0) i++;
        if (i == s_count) {
            printf("--toggle %s: not in ha_entities.json\n", toggle);
            result = 1;
            goto done;
        }
        int id = s_count + 1;
        ha_reading_t before, after;
        ha_core_reading(&s_entities[i], &s_raw[i], &before);
        bool good = s_raw[i].has_state && set_on(i, id++, !before.on);
        // The new state arrives as a "c" diff; wait for it (up to 5 s).
        uint32_t changed = 0;
        for (int tries = 0; good && tries < 10; tries++) {
            pump(0, 500, &changed, NULL);
            ha_core_reading(&s_entities[i], &s_raw[i], &after);
            if (after.on != before.on) break;
        }
        good = good && after.on != before.on;
        if (good) print_entity(i);
        printf("Toggle %s: %s\n", toggle, good ? "state changed (pushed over the subscription)" : "state did NOT change");
        printf("Restoring the original state...\n");
        set_on(i, id++, before.on);
        if (!good) result = 1;
    }

done:
    free(s_msg);
    curl_easy_cleanup(s_ws);
    curl_global_cleanup();
    return result;
}
