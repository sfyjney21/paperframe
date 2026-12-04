#include "weather_forecast.h"
#include "cJSON.h"

#include <math.h>
#include <stddef.h>
#include <string.h>

static int days_in_month(int year, int month)
{
    static const int lengths[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    return lengths[month - 1] + (month == 2 && year % 4 == 0 &&
        (year % 100 != 0 || year % 400 == 0));
}

static uint32_t date_key(const char *date)
{
    if (!date || strlen(date) != 10 || date[4] != '-' || date[7] != '-') return 0;
    uint32_t key = 0;
    for (int i = 0; i < 10; ++i) {
        if (i == 4 || i == 7) continue;
        if (date[i] < '0' || date[i] > '9') return 0;
        key = key * 10 + (unsigned)(date[i] - '0');
    }
    int year = key / 10000, month = key / 100 % 100, day = key % 100;
    if (year < 1970 || month < 1 || month > 12 || day < 1 || day > days_in_month(year, month))
        return 0;
    return key;
}

static uint32_t next_date(uint32_t date)
{
    int year = date / 10000, month = date / 100 % 100, day = date % 100;
    if (day < days_in_month(year, month)) return date + 1;
    if (month < 12) return year * 10000 + (month + 1) * 100 + 1;
    return (year + 1) * 10000 + 101;
}

static bool temperature(const cJSON *reading, int8_t *out)
{
    if (!cJSON_IsNumber(reading) || !isfinite(reading->valuedouble) ||
        reading->valuedouble < -100 || reading->valuedouble > 100) return false;
    *out = (int)floor(reading->valuedouble + 0.5);
    return true;
}

void weather_forecast_parse(const cJSON *response, weather_forecast_t *forecast)
{
    *forecast = (weather_forecast_t){0};
    const cJSON *offset = cJSON_GetObjectItemCaseSensitive(response, "utc_offset_seconds");
    if (!cJSON_IsNumber(offset) || offset->valuedouble != offset->valueint ||
        offset->valueint < -43200 || offset->valueint > 50400) return;

    const cJSON *daily = cJSON_GetObjectItemCaseSensitive(response, "daily");
    const cJSON *dates = cJSON_GetObjectItemCaseSensitive(daily, "time");
    const cJSON *highs = cJSON_GetObjectItemCaseSensitive(daily, "temperature_2m_max");
    const cJSON *lows = cJSON_GetObjectItemCaseSensitive(daily, "temperature_2m_min");
    const cJSON *codes = cJSON_GetObjectItemCaseSensitive(daily, "weather_code");
    if (!cJSON_IsArray(dates) || !cJSON_IsArray(highs) || !cJSON_IsArray(lows) || !cJSON_IsArray(codes)) return;

    int count = cJSON_GetArraySize(dates);
    if (count < FORECAST_VISIBLE_DAYS + 1 || count > FORECAST_CACHE_DAYS ||
        cJSON_GetArraySize(highs) != count || cJSON_GetArraySize(lows) != count ||
        cJSON_GetArraySize(codes) != count) return;

    uint32_t previous = 0;
    for (int i = 0; i < count; ++i) {
        forecast_day_t *day = &forecast->days[i];
        day->date = date_key(cJSON_GetStringValue(cJSON_GetArrayItem(dates, i)));
        const cJSON *code = cJSON_GetArrayItem(codes, i);
        if (!day->date || (previous && day->date != next_date(previous)) ||
            !temperature(cJSON_GetArrayItem(highs, i), &day->high) ||
            !temperature(cJSON_GetArrayItem(lows, i), &day->low) || day->high < day->low ||
            !cJSON_IsNumber(code) || code->valuedouble != code->valueint ||
            code->valueint < 0 || code->valueint > 99) return;
        day->code = code->valueint;
        previous = day->date;
    }
    forecast->utc_offset_seconds = offset->valueint;
    forecast->count = count;
}

bool weather_forecast_same(const weather_forecast_t *a, const weather_forecast_t *b)
{
    if (a->count != b->count || a->utc_offset_seconds != b->utc_offset_seconds) return false;
    for (unsigned i = 0; i < a->count; ++i) {
        const forecast_day_t *left = &a->days[i], *right = &b->days[i];
        if (left->date != right->date || left->high != right->high ||
            left->low != right->low || left->code != right->code) return false;
    }
    return true;
}

bool weather_forecast_time(const weather_forecast_t *forecast, time_t stamp, struct tm *local)
{
    if (!forecast->count || stamp <= 0) return false;
    stamp += forecast->utc_offset_seconds;
    return gmtime_r(&stamp, local) != NULL;
}

const forecast_day_t *weather_forecast_week(const weather_forecast_t *forecast, time_t now)
{
    struct tm local;
    if (!weather_forecast_time(forecast, now, &local)) return NULL;

    uint32_t today = (local.tm_year + 1900) * 10000 + (local.tm_mon + 1) * 100 + local.tm_mday;
    for (unsigned i = 0; i + FORECAST_VISIBLE_DAYS <= forecast->count; ++i) {
        if (forecast->days[i].date == next_date(today)) return &forecast->days[i];
    }
    return NULL;
}
