// Live check against the real Home Assistant, using the firmware's ha_core parsing and
// request building over libcurl:  tools/test_ha.sh --live [--toggle <entity_id>]
// Reads CONFIG_HA_URL / CONFIG_HA_TOKEN from secrets.defaults and the entities from
// ha_entities.json. The token is never printed, only its length.
#include <curl/curl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "ha_core.h"

typedef struct { char *data; size_t len; } buf_t;

static size_t on_data(char *p, size_t size, size_t n, void *arg)
{
    buf_t *b = arg;
    size_t add = size * n;
    char *grown = realloc(b->data, b->len + add + 1);
    if (!grown) return 0;
    b->data = grown;
    memcpy(b->data + b->len, p, add);
    b->len += add;
    b->data[b->len] = '\0';
    return add;
}

static char s_url[256], s_auth[1024];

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

static long http(const char *path, const char *body, buf_t *resp)
{
    char url[512];
    snprintf(url, sizeof(url), "%s%s", s_url, path);
    CURL *c = curl_easy_init();
    struct curl_slist *h = NULL;
    h = curl_slist_append(h, s_auth);
    h = curl_slist_append(h, "Content-Type: application/json");
    curl_easy_setopt(c, CURLOPT_URL, url);
    curl_easy_setopt(c, CURLOPT_HTTPHEADER, h);
    curl_easy_setopt(c, CURLOPT_TIMEOUT, 5L);
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, on_data);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, resp);
    if (body) curl_easy_setopt(c, CURLOPT_POSTFIELDS, body);
    long status = 0;
    CURLcode rc = curl_easy_perform(c);
    if (rc == CURLE_OK) curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &status);
    else printf("  request failed: %s\n", curl_easy_strerror(rc));
    curl_slist_free_all(h);
    curl_easy_cleanup(c);
    return status;
}

static const char *hint(long status)
{
    return status == 401 ? " (token rejected: check CONFIG_HA_TOKEN)"
         : status == 404 ? " (unknown entity_id)" : "";
}

static bool read_state(const ha_entity_t *e, ha_reading_t *r)
{
    char path[128];
    snprintf(path, sizeof(path), "/api/states/%s", e->id);
    buf_t resp = { 0 };
    long status = http(path, NULL, &resp);
    bool ok = status == 200 && resp.data && ha_core_parse_state(e, resp.data, r);
    printf("  GET %-48s HTTP %ld%s", e->id, status, hint(status));
    if (ok) printf("  -> %s, \"%s\"%s", r->on ? "on" : "off", r->text, r->has_value ? " (number)" : "");
    printf("\n");
    free(resp.data);
    return ok;
}

static bool set_on(const ha_entity_t *e, bool on)
{
    char path[96], body[160];
    if (!ha_core_toggle_request(e, on, path, sizeof(path), body, sizeof(body))) {
        printf("  %s can't be switched (type %s)\n", e->id, ha_type_name(e->type));
        return false;
    }
    buf_t resp = { 0 };
    long status = http(path, body, &resp);
    printf("  POST %s %s -> HTTP %ld%s\n", path, body, status, hint(status));
    free(resp.data);
    return status == 200;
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
    char token[900] = "";
    const bool have_url = read_secret(path, "CONFIG_HA_URL", s_url, sizeof(s_url));
    const bool have_token = read_secret(path, "CONFIG_HA_TOKEN", token, sizeof(token));
    printf("secrets.defaults: CONFIG_HA_URL %s, CONFIG_HA_TOKEN %s",
           have_url ? s_url : "missing", have_token ? "present" : "missing");
    if (have_token) printf(" (%zu chars)", strlen(token));
    printf("\n");
    if (!have_url || !have_token) return 1;
    snprintf(s_auth, sizeof(s_auth), "Authorization: Bearer %s", token);
    memset(token, 0, sizeof(token));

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
    static ha_entity_t entities[HA_MAX_ENTITIES];
    int count = ha_core_parse_entities(json, entities, HA_MAX_ENTITIES);
    printf("ha_entities.json: %d entities\n", count);
    if (count <= 0) return 1;

    curl_global_init(CURL_GLOBAL_DEFAULT);
    buf_t api = { 0 };
    long status = http("/api/", NULL, &api);
    printf("GET /api/ -> HTTP %ld%s\n", status, hint(status));
    free(api.data);
    if (status != 200) {
        curl_global_cleanup();
        return 1;
    }

    int ok = 0;
    for (int i = 0; i < count; i++) {
        ha_reading_t r;
        if (read_state(&entities[i], &r)) ok++;
    }
    printf("%d/%d entities read\n", ok, count);

    int rc = ok == count ? 0 : 1;
    if (toggle) {
        int i = 0;
        while (i < count && strcmp(entities[i].id, toggle) != 0) i++;
        if (i == count) {
            printf("--toggle %s: not in ha_entities.json\n", toggle);
            rc = 1;
        } else {
            ha_reading_t before, after;
            bool good = read_state(&entities[i], &before) && set_on(&entities[i], !before.on);
            sleep(1);
            good = good && read_state(&entities[i], &after) && after.on != before.on;
            printf("Toggle %s: %s\n", toggle, good ? "state changed" : "state did NOT change");
            printf("Restoring the original state...\n");
            set_on(&entities[i], before.on);
            if (!good) rc = 1;
        }
    }
    curl_global_cleanup();
    return rc;
}
