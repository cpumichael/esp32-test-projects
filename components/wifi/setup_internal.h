#pragma once
#include "setup_core.h"
#include "wifi_setup.h"
#include "esp_netif.h"

esp_err_t credentials_load(credentials_t *out);
esp_err_t credentials_save(const credentials_t *entry);
esp_err_t credentials_erase(void);
esp_err_t portal_start(esp_netif_t *ap, const char *url);
esp_err_t portal_stop(void);
wifi_phase_t setup_status(const char **message);
bool setup_submit(const credentials_t *entry);
