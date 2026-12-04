#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <time.h>

typedef struct cJSON cJSON;

enum { FORECAST_VISIBLE_DAYS = 7, FORECAST_CACHE_DAYS = 9 };

typedef struct {
    uint32_t date;
    int8_t high, low;
    uint8_t code;
} forecast_day_t;

typedef struct {
    unsigned count;
    int utc_offset_seconds;
    forecast_day_t days[FORECAST_CACHE_DAYS];
} weather_forecast_t;

void weather_forecast_parse(const cJSON *response, weather_forecast_t *forecast);
bool weather_forecast_same(const weather_forecast_t *a, const weather_forecast_t *b);
bool weather_forecast_time(const weather_forecast_t *forecast, time_t stamp, struct tm *local);
const forecast_day_t *weather_forecast_week(const weather_forecast_t *forecast, time_t now);
