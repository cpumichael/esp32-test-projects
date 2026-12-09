#pragma once

typedef int esp_err_t;
enum {
    ESP_OK, ESP_FAIL, ESP_ERR_NO_MEM, ESP_ERR_INVALID_ARG, ESP_ERR_INVALID_STATE,
    ESP_ERR_NOT_SUPPORTED, ESP_ERR_TIMEOUT,
};

const char *esp_err_to_name(esp_err_t err);
