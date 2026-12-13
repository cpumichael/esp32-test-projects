#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct { char ssid[33], password[65]; } credentials_t;
enum { RECORD_BYTES = 99, FORM_MAX = 320 };

void wipe(void *data, size_t len);
bool credentials_encode(const credentials_t *entry, uint8_t *record);
bool credentials_decode(const uint8_t *record, size_t size, credentials_t *out);
bool credentials_parse(const char *form, size_t size, credentials_t *out);

#include "wifi_setup_types.h"

bool setup_action_allowed(wifi_phase_t phase, bool configured, bool occupied, wifi_action_t action);
bool setup_can_save(wifi_phase_t phase, bool cancel_pending, uint32_t event_epoch,
                    uint32_t active_epoch, uint32_t event_ip, uint32_t live_ip,
                    const uint8_t expected[6], const uint8_t live[6]);
