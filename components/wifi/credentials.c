#include "setup_internal.h"
#include "nvs.h"

#define KEY "credentials"

esp_err_t credentials_load(credentials_t *out)
{
    wipe(out, sizeof(*out));
    nvs_handle_t h;
    esp_err_t err = nvs_open("wifi", NVS_READONLY, &h);
    if (err != ESP_OK) return err;
    uint8_t record[RECORD_BYTES];
    size_t size = sizeof(record);
    err = nvs_get_blob(h, KEY, record, &size);
    nvs_close(h);
    if (err == ESP_OK && !credentials_decode(record, size, out)) err = ESP_ERR_INVALID_RESPONSE;
    wipe(record, sizeof(record));
    return err;
}

static esp_err_t update(const credentials_t *entry)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open("wifi", NVS_READWRITE, &h);
    if (err != ESP_OK) return err;
    if (entry) {
        uint8_t record[RECORD_BYTES];
        err = credentials_encode(entry, record) ? nvs_set_blob(h, KEY, record, sizeof(record)) : ESP_ERR_INVALID_ARG;
        wipe(record, sizeof(record));
    } else {
        err = nvs_erase_key(h, KEY);
        if (err == ESP_ERR_NVS_NOT_FOUND) err = ESP_OK;
    }
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    return err;
}

esp_err_t credentials_save(const credentials_t *entry) { return update(entry); }
esp_err_t credentials_erase(void) { return update(NULL); }
