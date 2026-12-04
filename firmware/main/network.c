#include "network.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include "cJSON.h"
#include "esp_crt_bundle.h"
#include "esp_event.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs.h"
#include "photo_lan.h"
#include "todo.h"

enum { UPDATE_MINUTES = 15, RETRY_SECONDS = 30, MIN_VALID_TIME = 1700000000 };
static const char *TAG = "paper_net";
static const char *endpoint = CONFIG_PAPERFRAME_WEATHER_ENDPOINT;

typedef struct { double latitude, longitude; } location_t;
static location_t location;
static bool has_location;
static bool has_credentials;
static network_status_t state = { .wifi = "offline" };
static SemaphoreHandle_t state_lock;
static SemaphoreHandle_t station_lock;
static TaskHandle_t worker;
static nvs_handle_t locations;
static esp_netif_t *station_interface;
static void (*weather_changed)(void);
static void (*calendar_changed)(void);
static int32_t utc_offset_minutes = 480;

bool network_weather_configured(void)
{
    return strncmp(endpoint, "https://", 8) == 0;
}

bool network_local_date(struct tm *date)
{
    return network_local_time(time(NULL), date);
}

bool network_local_time(time_t timestamp, struct tm *date)
{
    if (timestamp < MIN_VALID_TIME) return false;
    xSemaphoreTake(state_lock, portMAX_DELAY);
    timestamp += utc_offset_minutes * 60;
    xSemaphoreGive(state_lock);
    return gmtime_r(&timestamp, date) != NULL;
}

esp_err_t network_clock_sync(time_t now, int offset)
{
    if (now < MIN_VALID_TIME || offset < -720 || offset > 840) return ESP_ERR_INVALID_ARG;
    xSemaphoreTake(state_lock, portMAX_DELAY);
    esp_err_t err = ESP_OK;
    if (utc_offset_minutes != offset) {
        err = nvs_set_i32(locations, "utc_offset", offset);
        if (err == ESP_OK) err = nvs_commit(locations);
        if (err == ESP_OK) utc_offset_minutes = offset;
    }
    const struct timeval stamp = { .tv_sec = now };
    if (err == ESP_OK && settimeofday(&stamp, NULL) != 0) err = ESP_FAIL;
    xSemaphoreGive(state_lock);
    if (err == ESP_OK) xTaskNotifyGive(worker);
    return err;
}

network_status_t network_status(void)
{
    xSemaphoreTake(state_lock, portMAX_DELAY);
    network_status_t snapshot = state;
    snapshot.weather_location_set = has_location;
    xSemaphoreGive(state_lock);
    time_t now = time(NULL);
    snapshot.stale = snapshot.has_weather && now - snapshot.updated_at > 3 * UPDATE_MINUTES * 60;
    return snapshot;
}

uint32_t network_ipv4(void)
{
    if (strcmp(network_status().wifi, "online") != 0) return 0;
    esp_netif_ip_info_t info;
    return esp_netif_get_ip_info(station_interface, &info) == ESP_OK ? info.ip.addr : 0;
}

static void station_event(void *ctx, esp_event_base_t base, int32_t event, void *data)
{
    (void)ctx;
    (void)data;
    xSemaphoreTake(state_lock, portMAX_DELAY);
    if (base == IP_EVENT && event == IP_EVENT_STA_GOT_IP) state.wifi = "online";
    if (base == WIFI_EVENT && (event == WIFI_EVENT_STA_DISCONNECTED || event == WIFI_EVENT_STA_STOP))
        state.wifi = "offline";
    xSemaphoreGive(state_lock);
    if (base == IP_EVENT && event == IP_EVENT_STA_GOT_IP) xTaskNotifyGive(worker);
}

struct http_body {
    char data[1536];
    size_t size;
    bool too_long;
};

static esp_err_t receive_body(esp_http_client_event_t *event)
{
    if (event->event_id != HTTP_EVENT_ON_DATA) return ESP_OK;
    struct http_body *body = event->user_data;
    size_t len = event->data_len;
    if (len > sizeof(body->data) - 1 - body->size) {
        body->too_long = true;
        return ESP_FAIL;
    }
    memcpy(body->data + body->size, event->data, len);
    body->size += len;
    return ESP_OK;
}

static bool fetch(location_t coordinates, double *temperature, int *code, weather_forecast_t *forecast)
{
    char url[384];
    int size = snprintf(url, sizeof(url), "%s%clatitude=%.5f&longitude=%.5f", endpoint,
                        strchr(endpoint, '?') ? '&' : '?', coordinates.latitude, coordinates.longitude);
    if (size < 0 || size >= (int)sizeof(url)) return false;
    struct http_body *body = calloc(1, sizeof(*body));
    if (!body) return false;
    const esp_http_client_config_t config = {
        .url = url,
        .method = HTTP_METHOD_GET,
        .timeout_ms = 14000,
        .addr_type = HTTP_ADDR_TYPE_INET,
        .buffer_size = 1024,
        .disable_auto_redirect = true,
        .event_handler = receive_body,
        .user_data = body,
        .crt_bundle_attach = esp_crt_bundle_attach,
    };
    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (!client) {
        free(body);
        return false;
    }
    esp_err_t err = esp_http_client_perform(client);
    int status = esp_http_client_get_status_code(client);
    esp_http_client_cleanup(client);
    if (err != ESP_OK || status != 200 || body->too_long) {
        ESP_LOGW(TAG, "weather HTTP result %s, status %d", esp_err_to_name(err), status);
        free(body);
        return false;
    }
    cJSON *response = cJSON_ParseWithLengthOpts(body->data, body->size + 1, NULL, true);
    free(body);
    const cJSON *reading = cJSON_GetObjectItemCaseSensitive(response, "temperature");
    const cJSON *condition = cJSON_GetObjectItemCaseSensitive(response, "code");
    bool valid = cJSON_IsNumber(reading) && isfinite(reading->valuedouble) &&
                 reading->valuedouble >= -100 && reading->valuedouble <= 100;
    if (valid) *temperature = reading->valuedouble;
    *code = cJSON_IsNumber(condition) && condition->valueint >= 0 && condition->valueint <= 99 &&
        condition->valuedouble == condition->valueint ? condition->valueint : -1;
    weather_forecast_parse(response, forecast);
    cJSON_Delete(response);
    return valid;
}

static void work(void *arg)
{
    (void)arg;
    bool has_sntp = false;
    time_t retry_after = 0;
    bool update_wanted = true;
    bool was_online = false;
    int last_day = -1;
    uint32_t last_week_start = 0;
    for (;;) {
        if (ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(RETRY_SECONDS * 1000)) > 0) {
            retry_after = 0;
            update_wanted = true;
        }
        struct tm local_date;
        if (network_local_date(&local_date)) {
            int day = local_date.tm_year * 366 + local_date.tm_yday;
            if (day != last_day) {
                last_day = day;
                if (calendar_changed) calendar_changed();
            }
        }
        network_status_t snapshot = network_status();
        const forecast_day_t *week = weather_forecast_week(&snapshot.forecast, time(NULL));
        const uint32_t week_start = week ? week->date : 0;
        if (last_week_start && week_start != last_week_start) update_wanted = true;
        last_week_start = week_start;
        const bool online = strcmp(snapshot.wifi, "online") == 0;
        if (!online && strcmp(snapshot.wifi, "offline") == 0) {
            xSemaphoreTake(station_lock, portMAX_DELAY);
            if (has_credentials && strcmp(network_status().wifi, "offline") == 0) {
                xSemaphoreTake(state_lock, portMAX_DELAY);
                state.wifi = "joining";
                xSemaphoreGive(state_lock);
                const esp_err_t result = esp_wifi_connect();
                if (result != ESP_OK) {
                    xSemaphoreTake(state_lock, portMAX_DELAY);
                    state.wifi = "offline";
                    xSemaphoreGive(state_lock);
                }
            }
            xSemaphoreGive(station_lock);
        }
        if (!online) { was_online = false; continue; }
        if (!has_sntp) {
            esp_sntp_config_t config = ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
            has_sntp = esp_netif_sntp_init(&config) == ESP_OK;
        }
        if (!was_online) update_wanted = true;
        was_online = true;

        time_t now = time(NULL);
        if (now < MIN_VALID_TIME || photo_lan_busy()) continue;
        if (todo_poll()) continue;
        if (!network_weather_configured() || now < retry_after) continue;
        if (!update_wanted && snapshot.has_weather &&
            now - snapshot.updated_at < UPDATE_MINUTES * 60) continue;

        xSemaphoreTake(state_lock, portMAX_DELAY);
        location_t selected = location;
        bool located = has_location;
        xSemaphoreGive(state_lock);
        if (!located) continue;
        double temperature;
        int code;
        weather_forecast_t forecast;
        if (!fetch(selected, &temperature, &code, &forecast)) {
            retry_after = now + RETRY_SECONDS;
            xSemaphoreTake(state_lock, portMAX_DELAY);
            if (location.latitude == selected.latitude && location.longitude == selected.longitude) {
                state.weather_fetch_failed = true;
            }
            xSemaphoreGive(state_lock);
            ESP_LOGW(TAG, "weather fetch failed");
            continue;
        }
        xSemaphoreTake(state_lock, portMAX_DELAY);
        bool still_current = location.latitude == selected.latitude && location.longitude == selected.longitude;
        if (still_current) {
            state.weather_fetch_failed = false;
            state.temperature = temperature;
            state.weather_code = code;
            state.forecast = forecast;
            state.updated_at = time(NULL);
            state.has_weather = true;
            update_wanted = false;
        }
        xSemaphoreGive(state_lock);
        if (still_current) {
            ESP_LOGI(TAG, "weather updated, %u days cached", forecast.count);
            if (weather_changed) weather_changed();
        }
    }
}

esp_err_t network_init(void (*on_weather)(void), void (*on_calendar)(void))
{
    state_lock = xSemaphoreCreateMutex();
    station_lock = xSemaphoreCreateMutex();
    if (!state_lock || !station_lock) return ESP_ERR_NO_MEM;
    weather_changed = on_weather;
    calendar_changed = on_calendar;
    esp_err_t err = nvs_open("paper_weather", NVS_READWRITE, &locations);
    if (err != ESP_OK) return err;
    (void)nvs_get_i32(locations, "utc_offset", &utc_offset_minutes);
    size_t size = sizeof(location);
    has_location = nvs_get_blob(locations, "position", &location, &size) == ESP_OK &&
                   size == sizeof(location);
    if ((err = esp_netif_init()) != ESP_OK) return err;
    if ((err = esp_event_loop_create_default()) != ESP_OK) return err;
    station_interface = esp_netif_create_default_wifi_sta();
    if (!station_interface) return ESP_ERR_NO_MEM;
    wifi_init_config_t config = WIFI_INIT_CONFIG_DEFAULT();
    if ((err = esp_wifi_init(&config)) != ESP_OK) return err;
    if ((err = esp_wifi_set_mode(WIFI_MODE_STA)) != ESP_OK) return err;
    if ((err = esp_wifi_set_ps(WIFI_PS_MIN_MODEM)) != ESP_OK) return err;
    if ((err = esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, station_event, NULL)) != ESP_OK)
        return err;
    if ((err = esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, station_event, NULL)) != ESP_OK)
        return err;
    wifi_config_t saved = { 0 };
    has_credentials = esp_wifi_get_config(WIFI_IF_STA, &saved) == ESP_OK && saved.sta.ssid[0];
    explicit_bzero(&saved, sizeof(saved));
    if (xTaskCreate(work, "paper_network", 6144, NULL, 4, &worker) != pdPASS) return ESP_ERR_NO_MEM;
    if (has_credentials) {
        err = esp_wifi_start();
        if (err != ESP_OK) return err;
        xTaskNotifyGive(worker);
    }
    return ESP_OK;
}

esp_err_t network_join(const char *ssid, const char *password)
{
    size_t ssid_len = strlen(ssid), password_len = strlen(password);
    if (!ssid_len || ssid_len > 32 || (password_len && (password_len < 8 || password_len > 63)))
        return ESP_ERR_INVALID_ARG;
    const char *texts[] = { ssid, password };
    for (unsigned i = 0; i < sizeof(texts) / sizeof(texts[0]); i++) {
        for (const unsigned char *c = (const unsigned char *)texts[i]; *c; c++)
            if (*c < 32 || *c == 127) return ESP_ERR_INVALID_ARG;
    }
    wifi_config_t station = { 0 };
    memcpy(station.sta.ssid, ssid, ssid_len);
    memcpy(station.sta.password, password, password_len);
    station.sta.threshold.authmode = password_len ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
    station.sta.pmf_cfg.capable = true;
    xSemaphoreTake(station_lock, portMAX_DELAY);
    wifi_config_t previous = { 0 };
    const bool saved = esp_wifi_get_config(WIFI_IF_STA, &previous) == ESP_OK && previous.sta.ssid[0];
    esp_err_t err = esp_wifi_start();
    if (err == ESP_OK) {
        (void)esp_wifi_disconnect();
        err = esp_wifi_set_config(WIFI_IF_STA, &station);
        if (err == ESP_OK) has_credentials = true;
        else if (saved) (void)esp_wifi_set_config(WIFI_IF_STA, &previous);
        xSemaphoreTake(state_lock, portMAX_DELAY);
        state.wifi = "offline";
        xSemaphoreGive(state_lock);
    }
    explicit_bzero(&station, sizeof(station));
    explicit_bzero(&previous, sizeof(previous));
    xSemaphoreGive(station_lock);
    xTaskNotifyGive(worker);
    return err;
}

esp_err_t network_location(double latitude, double longitude)
{
    if (!isfinite(latitude) || fabs(latitude) > 90 ||
        !isfinite(longitude) || fabs(longitude) > 180) return ESP_ERR_INVALID_ARG;
    const location_t next = { latitude, longitude };
    esp_err_t err = nvs_set_blob(locations, "position", &next, sizeof(next));
    if (err == ESP_OK) err = nvs_commit(locations);
    if (err != ESP_OK) return err;
    xSemaphoreTake(state_lock, portMAX_DELAY);
    const bool changed = has_location && state.has_weather &&
        (location.latitude != latitude || location.longitude != longitude);
    if (changed) {
        state.has_weather = false;
        state.forecast.count = 0;
    }
    location = next;
    has_location = true;
    state.weather_fetch_failed = false;
    xSemaphoreGive(state_lock);
    xTaskNotifyGive(worker);
    return ESP_OK;
}

esp_err_t network_refresh(void)
{
    if (!network_weather_configured()) return ESP_ERR_NOT_SUPPORTED;
    if (strcmp(network_status().wifi, "online") != 0) return ESP_ERR_INVALID_STATE;
    xSemaphoreTake(state_lock, portMAX_DELAY);
    bool location_ready = has_location;
    xSemaphoreGive(state_lock);
    if (!location_ready) return ESP_ERR_NOT_FOUND;
    xTaskNotifyGive(worker);
    return ESP_OK;
}
