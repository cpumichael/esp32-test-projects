#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include "esp_err.h"
#define MAX_AVOID 4

typedef struct {
    uint8_t bssid[MAX_AVOID][6];
    size_t count;
} avoid_list_t;

typedef struct {
    avoid_list_t avoid;
    uint8_t last_fail[6];
    int fail_streak;
    bool rotate;
} roam_t;

void roam_failure(roam_t *r, const uint8_t *bssid);
esp_err_t pick_other_ap(const avoid_list_t *avoid, bool *any_ap);
