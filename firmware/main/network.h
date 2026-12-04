#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <time.h>
#include <stdint.h>
#include "esp_err.h"
#include "weather_forecast.h"

typedef struct {
    const char *wifi;
    bool has_weather;
    bool weather_location_set;
    bool weather_fetch_failed;
    double temperature;
    int weather_code;
    weather_forecast_t forecast;
    time_t updated_at;
    bool stale;
} network_status_t;

esp_err_t network_init(void (*on_weather)(void), void (*on_calendar)(void));
esp_err_t network_join(const char *ssid, const char *password);
esp_err_t network_location(double latitude, double longitude);
esp_err_t network_refresh(void);
network_status_t network_status(void);
uint32_t network_ipv4(void);
bool network_local_date(struct tm *date);
bool network_local_time(time_t timestamp, struct tm *date);
esp_err_t network_clock_sync(time_t now, int utc_offset_minutes);
bool network_weather_configured(void);
