#include <assert.h>
#include <stdio.h>

#include "cJSON.h"
#include "weather_forecast.h"

int main(void)
{
    const char *response =
        "{\"utc_offset_seconds\":28800,\"daily\":{"
        "\"time\":[\"2026-12-30\",\"2026-12-31\",\"2027-01-01\",\"2027-01-02\","
        "\"2027-01-03\",\"2027-01-04\",\"2027-01-05\",\"2027-01-06\",\"2027-01-07\"],"
        "\"temperature_2m_max\":[6,5,7,6,8,11,9,8,6],"
        "\"temperature_2m_min\":[-2,-1,-2.5,-1,0,2,1,0,-2],"
        "\"weather_code\":[3,1,1,2,2,3,2,0,2]}}";
    cJSON *json = cJSON_Parse(response);
    assert(json);
    weather_forecast_t forecast;
    weather_forecast_parse(json, &forecast);
    assert(forecast.count == 9);

    const forecast_day_t *week = weather_forecast_week(&forecast, 1798646340);
    assert(week && week[0].date == 20261231 && week[6].date == 20270106);
    week = weather_forecast_week(&forecast, 1798646400);
    assert(week && week[0].date == 20270101 && week[6].date == 20270107);
    assert(week[0].high == 7 && week[0].low == -2 && week[0].code == 1);
    assert(!weather_forecast_week(&forecast, 1798732800));

    cJSON *daily = cJSON_GetObjectItemCaseSensitive(json, "daily");
    cJSON *codes = cJSON_GetObjectItemCaseSensitive(daily, "weather_code");
    cJSON *highs = cJSON_GetObjectItemCaseSensitive(daily, "temperature_2m_max");
    cJSON_ReplaceItemInArray(highs, 3, cJSON_CreateNumber(20));
    weather_forecast_t changed;
    weather_forecast_parse(json, &changed);
    assert(changed.count == 9 && !weather_forecast_same(&forecast, &changed));

    cJSON_ReplaceItemInArray(codes, 3, cJSON_CreateNull());
    weather_forecast_parse(json, &changed);
    assert(changed.count == 0 && !weather_forecast_week(&changed, 1798646340));

    cJSON_Delete(json);
    puts("Forecast date, midnight rollover, change detection and incomplete data passed.");
    return 0;
}
