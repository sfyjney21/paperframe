#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

enum { PHOTO_LAN_KEY_BYTES = 32, PHOTO_LAN_BLOCK = 2048 };

typedef struct {
    uint16_t port;
    char address[16];
    uint8_t key[PHOTO_LAN_KEY_BYTES];
} photo_lan_offer_t;

bool photo_lan_busy(void);
esp_err_t photo_lan_start(uint32_t address, uint32_t offset, photo_lan_offer_t *offer);
esp_err_t photo_lan_stop(void);
