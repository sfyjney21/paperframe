#pragma once

#include <stdbool.h>
#include "weather_forecast.h"

enum { WEATHER_COMPACT_TOP = 434, WEATHER_COMPACT_WEEK_TOP = 306 };

typedef enum { SKY_UNAVAILABLE, SKY_CLEAR, SKY_PARTLY, SKY_CLOUDY,
               SKY_FOG, SKY_RAIN, SKY_SNOW, SKY_STORM, SKY_UNKNOWN } weather_sky_t;

typedef struct {
    weather_sky_t sky;
    char date[6];
    char range[10];
} weather_tile_t;

typedef struct {
    weather_sky_t sky;
    char temperature[5];
    char date[6];
    char updated[6];
    bool location_set;
    bool has_week;
    weather_tile_t week[FORECAST_VISIBLE_DAYS];
} weather_panel_t;

weather_sky_t weather_sky(int code);
unsigned weather_art_pixel(weather_sky_t sky, int x, int y);
unsigned weather_panel_pixel(const weather_panel_t *view, int x, int y, bool compact);
