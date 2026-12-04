#pragma once

#include <stdint.h>
#include "esp_err.h"

typedef void (*panel_row_t)(unsigned y, uint8_t *visible, void *context);

esp_err_t panel_init(void);
esp_err_t panel_refresh(panel_row_t draw, void *context);
