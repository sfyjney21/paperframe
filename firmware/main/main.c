#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "ble_link.h"
#include "cJSON.h"
#include "esp_console.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "gallery.h"
#include "network.h"
#include "photo_lan.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "screen.h"
#include "todo.h"

static const char *TAG = "paperframe";
static const char *modes[] = { "photo", "weather", "combined", "calendar", "todo" };
static nvs_handle_t preferences;
static SemaphoreHandle_t settings_lock;
static screen_view_t settings;

static screen_view_t snapshot(void)
{
    xSemaphoreTake(settings_lock, portMAX_DELAY);
    screen_view_t copy = settings;
    xSemaphoreGive(settings_lock);
    return copy;
}

static esp_err_t save_screen(screen_view_t next)
{
    uint32_t encoding = next.mode | ((next.rotation / 90) << 4) | (next.slot << 8);
    esp_err_t err = nvs_set_u32(preferences, "screen", encoding);
    if (err == ESP_OK) err = nvs_commit(preferences);
    if (err != ESP_OK) return err;
    xSemaphoreTake(settings_lock, portMAX_DELAY);
    settings = next;
    screen_show(settings);
    xSemaphoreGive(settings_lock);
    return ESP_OK;
}

static void weather_changed(void)
{
    xSemaphoreTake(settings_lock, portMAX_DELAY);
    if (settings.mode == SCREEN_WEATHER || settings.mode == SCREEN_COMBINED) screen_show(settings);
    xSemaphoreGive(settings_lock);
}

static void calendar_changed(void)
{
    xSemaphoreTake(settings_lock, portMAX_DELAY);
    if (settings.mode == SCREEN_CALENDAR) screen_show(settings);
    xSemaphoreGive(settings_lock);
}

static void todo_changed(void)
{
    xSemaphoreTake(settings_lock, portMAX_DELAY);
    if (settings.mode == SCREEN_TODO) screen_show(settings);
    xSemaphoreGive(settings_lock);
}

static void status(cJSON *data, uint32_t connection)
{
    screen_view_t show = snapshot();
    network_status_t net = network_status();
    cJSON_AddNumberToObject(data, "version", 1);
    cJSON_AddBoolToObject(data, "secure", ble_link_secure(connection));
    cJSON_AddStringToObject(data, "wifi", net.wifi);
    cJSON_AddStringToObject(data, "mode", modes[show.mode]);
    cJSON_AddNumberToObject(data, "rotation", show.rotation);
    cJSON_AddNumberToObject(data, "slot", show.slot);
    cJSON_AddStringToObject(data, "panel", screen_state());
    cJSON_AddStringToObject(data, "todo", todo_status());
    cJSON *slots = cJSON_AddArrayToObject(data, "photoSlots");
    for (unsigned i = 0; slots && i < FRAME_SLOTS; ++i)
        cJSON_AddItemToArray(slots, cJSON_CreateBool(gallery_has(i)));
    cJSON_AddBoolToObject(data, "weatherConfigured", network_weather_configured());
    cJSON_AddBoolToObject(data, "weatherLocationSet", net.weather_location_set);
    cJSON_AddBoolToObject(data, "weatherFetchFailed", net.weather_fetch_failed);
    cJSON_AddBoolToObject(data, "forecastEnabled", !show.hide_forecast);
    if (net.has_weather) {
        cJSON *weather = cJSON_AddObjectToObject(data, "weather");
        cJSON_AddNumberToObject(weather, "temperature", net.temperature);
        cJSON_AddNumberToObject(weather, "updatedAt", net.updated_at);
        if (net.weather_code >= 0) cJSON_AddNumberToObject(weather, "code", net.weather_code);
        cJSON_AddBoolToObject(weather, "stale", net.stale);
    } else {
        cJSON_AddNullToObject(data, "weather");
    }
}

static const char *string(const cJSON *object, const char *key)
{
    return cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(object, key));
}

static bool uint_value(const cJSON *object, const char *key, uint32_t maximum, uint32_t *value)
{
    const cJSON *number = cJSON_GetObjectItemCaseSensitive(object, key);
    if (!cJSON_IsNumber(number)) return false;
    double n = number->valuedouble;
    if (!isfinite(n) || n < 0 || n > maximum || n != trunc(n)) return false;
    *value = (uint32_t)n;
    return true;
}

static esp_err_t change_screen(const char *action, const cJSON *params)
{
    screen_view_t next = snapshot();
    if (strcmp(action, "display.mode") == 0) {
        const char *value = string(params, "mode");
        if (!value) return ESP_ERR_INVALID_ARG;
        bool found = false;
        for (unsigned i = 0; i < sizeof(modes) / sizeof(modes[0]); ++i) {
            if (strcmp(modes[i], value) != 0) continue;
            next.mode = i;
            found = true;
            break;
        }
        if (!found) return ESP_ERR_INVALID_ARG;
    } else if (strcmp(action, "display.rotation") == 0) {
        uint32_t degrees;
        if (!uint_value(params, "degrees", 270, &degrees) || degrees % 90) return ESP_ERR_INVALID_ARG;
        next.rotation = degrees;
    } else if (strcmp(action, "display.refresh") == 0) {
        screen_force(next);
        return ESP_OK;
    } else {
        bool found = false;
        for (unsigned j = 1; j <= FRAME_SLOTS; ++j) {
            unsigned slot = (next.slot + j) % FRAME_SLOTS;
            if (!gallery_has(slot)) continue;
            next.slot = slot;
            found = true;
            break;
        }
        if (!found) return ESP_ERR_NOT_FOUND;
    }
    return save_screen(next);
}

static esp_err_t photo_action(const char *action, const cJSON *request, cJSON *data)
{
    uint32_t checksum;
    if (!strcmp(action, "photo.lan.stop")) return photo_lan_stop();
    if (!strcmp(action, "photo.cancel")) {
        esp_err_t err = photo_lan_stop();
        if (err == ESP_OK) gallery_cancel();
        return err;
    }
    if (photo_lan_busy()) return ESP_ERR_INVALID_STATE;
    if (!strcmp(action, "photo.select") || !strcmp(action, "photo.remove")) {
        uint32_t slot;
        if (!uint_value(request, "slot", FRAME_SLOTS - 1, &slot)) return ESP_ERR_INVALID_ARG;
        if (!gallery_has(slot)) return ESP_ERR_NOT_FOUND;
        screen_view_t next = snapshot();
        if (!strcmp(action, "photo.select")) {
            next.slot = slot;
            next.mode = SCREEN_PHOTO;
            return save_screen(next);
        }
        esp_err_t err = gallery_remove(slot);
        if (err == ESP_OK && next.slot == slot &&
            (next.mode == SCREEN_PHOTO || next.mode == SCREEN_COMBINED)) screen_show(next);
        return err;
    }
    if (!uint_value(request, "checksum", UINT32_MAX, &checksum)) return ESP_ERR_INVALID_ARG;
    if (!strcmp(action, "photo.start")) {
        uint32_t slot, size, offset;
        const char *format = string(request, "format");
        if (!uint_value(request, "slot", FRAME_SLOTS - 1, &slot) ||
            !uint_value(request, "size", FRAME_BYTES, &size) || size != FRAME_BYTES ||
            !format || strcmp(format, "indexed4-msb")) return ESP_ERR_INVALID_ARG;
        esp_err_t err = gallery_start(slot, checksum, &offset);
        if (err != ESP_OK) return err;
        cJSON_AddNumberToObject(data, "offset", offset);
        const char *transport = string(request, "transport");
        if (transport && strcmp(transport, "lan") == 0) {
            photo_lan_offer_t offer = { 0 };
            if (photo_lan_start(network_ipv4(), offset, &offer) == ESP_OK) {
                char key[PHOTO_LAN_KEY_BYTES * 2 + 1];
                const char hex[] = "0123456789abcdef";
                for (unsigned i = 0; i < PHOTO_LAN_KEY_BYTES; ++i) {
                    key[i * 2] = hex[offer.key[i] >> 4];
                    key[i * 2 + 1] = hex[offer.key[i] & 15];
                }
                key[sizeof(key) - 1] = 0;
                cJSON *lan = cJSON_AddObjectToObject(data, "lan");
                cJSON_AddStringToObject(lan, "address", offer.address);
                cJSON_AddNumberToObject(lan, "port", offer.port);
                cJSON_AddNumberToObject(lan, "block", PHOTO_LAN_BLOCK);
                cJSON_AddStringToObject(lan, "key", key);
                explicit_bzero(key, sizeof(key));
                explicit_bzero(offer.key, sizeof(offer.key));
            }
        }
        return ESP_OK;
    }

    const cJSON *show = cJSON_GetObjectItemCaseSensitive(request, "show");
    if (show && !cJSON_IsBool(show)) return ESP_ERR_INVALID_ARG;
    unsigned slot;
    esp_err_t err = gallery_commit(checksum, &slot);
    if (err != ESP_OK) return err;
    if (!cJSON_IsFalse(show)) {
        screen_view_t next = snapshot();
        next.slot = slot;
        if (cJSON_IsTrue(show)) next.mode = SCREEN_PHOTO;
        err = save_screen(next);
        if (err != ESP_OK) {
            // The bank was committed. The selected slot can be changed later.
            ESP_LOGW(TAG, "unable to persist active view");
        }
        cJSON_AddBoolToObject(data, "showing", err == ESP_OK);
    }
    cJSON_AddNumberToObject(data, "slot", slot);
    cJSON_AddNumberToObject(data, "checksum", checksum);
    return ESP_OK;
}

static esp_err_t dispatch(const paper_request_t *record, cJSON *params, cJSON *data)
{
    if (record->kind == WIRE_PIXELS) {
        if (photo_lan_busy()) return ESP_ERR_INVALID_STATE;
        if (record->size <= 4) return ESP_ERR_INVALID_SIZE;
        uint32_t next;
        esp_err_t err = gallery_write(wire_u32(record->body), record->body + 4,
                                      record->size - 4, &next);
        if (err == ESP_OK) cJSON_AddNumberToObject(data, "offset", next);
        return err;
    }
    const char *action = string(params, "action");
    if (!action) return ESP_ERR_INVALID_ARG;
    if (!strcmp(action, "status")) {
        status(data, record->connection);
        return ESP_OK;
    }
    if (!strcmp(action, "display.mode") || !strcmp(action, "display.rotation") ||
        !strcmp(action, "display.refresh") || !strcmp(action, "photo.next"))
        return change_screen(action, params);
    if (!strcmp(action, "photo.start") || !strcmp(action, "photo.commit") ||
        !strcmp(action, "photo.cancel") || !strcmp(action, "photo.lan.stop") ||
        !strcmp(action, "photo.select") || !strcmp(action, "photo.remove"))
        return photo_action(action, params, data);
    if (!strcmp(action, "todo.configure")) {
        return todo_configure(string(params, "url"), string(params, "token"));
    }
    if (!strcmp(action, "network.join")) {
        const char *ssid = string(params, "ssid");
        char *password = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(params, "password"));
        if (!ssid || !password) return ESP_ERR_INVALID_ARG;
        esp_err_t err = network_join(ssid, password);
        explicit_bzero(password, strlen(password));
        return err;
    }
    if (!strcmp(action, "weather.location")) {
        const cJSON *lat = cJSON_GetObjectItemCaseSensitive(params, "latitude");
        const cJSON *lon = cJSON_GetObjectItemCaseSensitive(params, "longitude");
        if (!cJSON_IsNumber(lat) || !cJSON_IsNumber(lon)) return ESP_ERR_INVALID_ARG;
        return network_location(lat->valuedouble, lon->valuedouble);
    }
    if (!strcmp(action, "calendar.time")) {
        uint32_t now;
        const cJSON *offset = cJSON_GetObjectItemCaseSensitive(params, "utcOffsetMinutes");
        if (!uint_value(params, "unix", UINT32_MAX, &now) ||
            !cJSON_IsNumber(offset) || offset->valuedouble != offset->valueint)
            return ESP_ERR_INVALID_ARG;
        return network_clock_sync(now, offset->valueint);
    }
    if (!strcmp(action, "weather.update")) {
        esp_err_t err = network_refresh();
        if (err == ESP_ERR_NOT_SUPPORTED) {
            cJSON_AddStringToObject(data, "reason", "天气服务尚未配置");
        } else if (err == ESP_ERR_INVALID_STATE) {
            cJSON_AddStringToObject(data, "reason", "相框尚未连上 Wi-Fi");
        } else if (err == ESP_ERR_NOT_FOUND) {
            cJSON_AddStringToObject(data, "reason", "请先保存天气位置");
        }
        return err;
    }
    if (!strcmp(action, "weather.forecast")) {
        const cJSON *value = cJSON_GetObjectItemCaseSensitive(params, "enabled");
        if (!cJSON_IsBool(value)) return ESP_ERR_INVALID_ARG;
        const bool enabled = cJSON_IsTrue(value);
        if (enabled == !snapshot().hide_forecast) return ESP_OK;
        esp_err_t err = nvs_set_u8(preferences, "forecast_on", enabled);
        if (err == ESP_OK) err = nvs_commit(preferences);
        if (err != ESP_OK) return err;
        xSemaphoreTake(settings_lock, portMAX_DELAY);
        settings.hide_forecast = !enabled;
        xSemaphoreGive(settings_lock);
        weather_changed();
        return ESP_OK;
    }
    return ESP_ERR_NOT_SUPPORTED;
}

static const char *message(esp_err_t err)
{
    switch (err) {
    case ESP_ERR_INVALID_ARG:
    case ESP_ERR_INVALID_SIZE: return "参数不正确";
    case ESP_ERR_NOT_FOUND: return "没有可显示的照片";
    case ESP_ERR_INVALID_CRC: return "照片校验失败，请重新发送";
    case ESP_ERR_INVALID_STATE: return "相框当前无法执行，请稍后重试";
    case ESP_ERR_NOT_SUPPORTED: return "设备不支持这项操作";
    default: return "设备操作失败";
    }
}

static void reply(paper_request_t *request)
{
    cJSON *params = request->kind == WIRE_COMMAND
        ? cJSON_ParseWithLengthOpts((const char *)request->body, request->size + 1, NULL, true)
        : NULL;
    cJSON *response = cJSON_CreateObject();
    cJSON *data = cJSON_CreateObject();
    if (!response || !data) goto done;
    esp_err_t err = dispatch(request, params, data);
    cJSON_AddBoolToObject(response, "ok", err == ESP_OK);
    if (err == ESP_OK) {
        cJSON_AddItemToObject(response, "data", data);
        data = NULL;
    } else {
        const char *specific = string(data, "reason");
        cJSON_AddStringToObject(response, "error", specific ? specific : message(err));
    }
    char json[512];
    if (cJSON_PrintPreallocated(response, json, sizeof(json), false)) ble_link_reply(request, json);
done:
    cJSON_Delete(params);
    cJSON_Delete(response);
    cJSON_Delete(data);
}

static int serial_pattern(int argc, char **argv)
{
    if (argc == 2 && !strcmp(argv[1], "todo")) {
        screen_view_t preview = snapshot();
        preview.mode = SCREEN_TODO;
        screen_show(preview);
        puts("To Do preview queued if a cached frame is present.");
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1], "calendar")) {
        screen_view_t preview = snapshot();
        preview.mode = SCREEN_CALENDAR;
        screen_show(preview);
        puts("Calendar preview queued.");
        return 0;
    }
    if ((argc == 2 || (argc == 3 && !strcmp(argv[2], "today"))) &&
        (!strcmp(argv[1], "weather") || !strcmp(argv[1], "combined"))) {
        screen_view_t preview = snapshot();
        preview.mode = !strcmp(argv[1], "weather") ? SCREEN_WEATHER : SCREEN_COMBINED;
        if (argc == 3) preview.hide_forecast = true;
        screen_show(preview);
        puts("Weather preview queued.");
        return 0;
    }
    if (argc != 1) {
        puts("Usage: pattern [todo|calendar|weather|combined [today]]");
        return 1;
    }
    screen_view_t test = { .pattern = true };
    screen_force(test);
    puts("Four-color test queued. Wait for the panel refresh result.");
    return 0;
}

static int serial_pair(int argc, char **argv)
{
    (void)argc; (void)argv;
    ble_open_pairing();
    return 0;
}

static int serial_info(int argc, char **argv)
{
    (void)argc; (void)argv;
    const uint32_t caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    const network_status_t net = network_status();
    const screen_view_t view = snapshot();
    struct tm date;
    char local[12] = "pending";
    if (network_local_date(&date)) strftime(local, sizeof(local), "%Y-%m-%d", &date);
    printf("heap free=%zu min=%zu largest=%zu date=%s wifi=%s weather=%s mode=%s forecast=%s days=%u todo=%s\n",
           heap_caps_get_free_size(caps), heap_caps_get_minimum_free_size(caps),
           heap_caps_get_largest_free_block(caps), local, net.wifi,
           net.has_weather ? (net.stale ? "stale" : "ready") : "pending", modes[view.mode],
           view.hide_forecast ? "off" : "on", net.forecast.count, todo_status());
    return 0;
}

static void console_start(void)
{
    esp_console_repl_t *console = NULL;
    esp_console_repl_config_t repl = ESP_CONSOLE_REPL_CONFIG_DEFAULT();
    repl.prompt = "paperframe>";
    esp_console_dev_usb_serial_jtag_config_t serial = ESP_CONSOLE_DEV_USB_SERIAL_JTAG_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_console_new_repl_usb_serial_jtag(&serial, &repl, &console));
    esp_console_cmd_t pattern = {
        .command = "pattern", .help = "Refresh a test, weather, calendar or To Do preview", .func = serial_pattern,
    };
    esp_console_cmd_t pair = {
        .command = "pair", .help = "Allow first owner pairing for two minutes", .func = serial_pair,
    };
    esp_console_cmd_t info = {
        .command = "info", .help = "Show free heap, calendar and network status", .func = serial_info,
    };
    ESP_ERROR_CHECK(esp_console_cmd_register(&pattern));
    ESP_ERROR_CHECK(esp_console_cmd_register(&pair));
    ESP_ERROR_CHECK(esp_console_cmd_register(&info));
    ESP_ERROR_CHECK(esp_console_start_repl(console));
}

void app_main(void)
{
    ESP_ERROR_CHECK(nvs_flash_init());
    ESP_ERROR_CHECK(nvs_open("paper_app", NVS_READWRITE, &preferences));
    uint32_t saved = 0;
    if (nvs_get_u32(preferences, "screen", &saved) == ESP_OK &&
        (saved & 15) <= SCREEN_TODO && ((saved >> 4) & 15) <= 3 && (saved >> 8) < FRAME_SLOTS) {
        settings = (screen_view_t) { .mode = saved & 15, .rotation = ((saved >> 4) & 15) * 90,
                                    .slot = saved >> 8 };
    }
    uint8_t forecast_on = 1;
    if (nvs_get_u8(preferences, "forecast_on", &forecast_on) == ESP_OK)
        settings.hide_forecast = !forecast_on;
    settings_lock = xSemaphoreCreateMutex();
    if (!settings_lock) abort();
    ESP_ERROR_CHECK(gallery_init());
    ESP_ERROR_CHECK(todo_init(todo_changed));
    ESP_ERROR_CHECK(screen_init());
    ESP_ERROR_CHECK(network_init(weather_changed, calendar_changed));
    if ((settings.mode == SCREEN_WEATHER || settings.mode == SCREEN_COMBINED) &&
        !network_status().weather_location_set) screen_show(settings);
    ESP_ERROR_CHECK(ble_link_init());
    console_start();
    ESP_LOGI(TAG, "ready; type pattern over USB for a one-shot display test");

    paper_request_t request;
    while (ble_link_receive(&request)) {
        if (ble_link_secure(request.connection)) reply(&request);
        explicit_bzero(request.body, request.size);
    }
}
