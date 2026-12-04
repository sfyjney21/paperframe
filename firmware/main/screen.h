#pragma once
#include <stdbool.h>
#include "esp_err.h"

typedef enum { SCREEN_PHOTO, SCREEN_WEATHER, SCREEN_COMBINED, SCREEN_CALENDAR, SCREEN_TODO } screen_mode_t;

typedef struct {
    screen_mode_t mode;
    unsigned rotation;
    unsigned slot;
    bool pattern;
    bool hide_forecast;
} screen_view_t;

esp_err_t screen_init(void);
void screen_show(screen_view_t view);
void screen_force(screen_view_t view);
const char *screen_state(void);
