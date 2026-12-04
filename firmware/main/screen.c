#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <stdatomic.h>

#include "esp_app_desc.h"
#include "esp_log.h"
#include "nvs.h"
#include "screen.h"
#include "calendar_panel.h"
#include "gallery.h"
#include "network.h"
#include "panel.h"
#include "weather_panel.h"
#include "todo.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

enum { BLACK, WHITE, YELLOW, RED };
static QueueHandle_t requests;
static atomic_int display_state;
static nvs_handle_t display_store;
static const char *TAG = "paper_screen";

typedef struct {
    screen_view_t view;
    bool force;
} screen_request_t;

typedef struct {
    screen_view_t view;
    gallery_view_t gallery;
    weather_panel_t weather;
    calendar_panel_t calendar;
} render_t;

static unsigned photo_at(const render_t *scene, int x, int y, int height)
{
    if (!scene->gallery.pixels) return WHITE;
    int top = (height - FRAME_HEIGHT) / 2;
    int sy = y - top;
    if (y >= height || sy < 0 || sy >= FRAME_HEIGHT) return WHITE;
    uint8_t packed = scene->gallery.pixels[sy * (FRAME_WIDTH / 4) + x / 4];
    return (packed >> (6 - 2 * (x & 3))) & 3;
}

static unsigned draw_pixel(const render_t *scene, int x, int y)
{
    if (scene->view.pattern) {
        if (x < 8 || y < 8 || x >= FRAME_WIDTH - 8 || y >= FRAME_HEIGHT - 8) return BLACK;
        if (y > 48 && y < 480 && x > 34 && x < FRAME_WIDTH - 34) return x / (FRAME_WIDTH / 4);
        // The unequal marks make mirrors and shifted image boundaries visible.
        if (y >= 18 && y < 30 && x >= 22 && x < 124) return RED;
        if (y >= 502 && y < 531 && x >= 588 && x < 726) return YELLOW;
        return WHITE;
    }
    if (scene->view.mode == SCREEN_PHOTO || scene->view.mode == SCREEN_TODO) return photo_at(scene, x, y, FRAME_HEIGHT);
    if (scene->view.mode == SCREEN_COMBINED) {
        int height = scene->weather.has_week ? WEATHER_COMPACT_WEEK_TOP : WEATHER_COMPACT_TOP;
        if (y < height) return photo_at(scene, x, y, height);
    }
    if (scene->view.mode == SCREEN_CALENDAR) return calendar_panel_pixel(&scene->calendar, x, y);
    return weather_panel_pixel(&scene->weather, x, y, scene->view.mode == SCREEN_COMBINED);
}

static unsigned transformed_pixel(const render_t *scene, int x, int y)
{
    const unsigned degrees = scene->view.pattern ? 0 : scene->view.rotation;
    if (degrees == 180) return draw_pixel(scene, FRAME_WIDTH - 1 - x, FRAME_HEIGHT - 1 - y);
    if (degrees == 90 || degrees == 270) {
        const int inside = FRAME_HEIGHT * FRAME_HEIGHT / FRAME_WIDTH;
        const int margin = (FRAME_WIDTH - inside) / 2;
        if (x < margin || x >= margin + inside) return WHITE;
        int vertical = (x - margin) * FRAME_HEIGHT / inside;
        int horizontal = y * FRAME_WIDTH / FRAME_HEIGHT;
        if (degrees == 90) return draw_pixel(scene, horizontal, FRAME_HEIGHT - 1 - vertical);
        return draw_pixel(scene, FRAME_WIDTH - 1 - horizontal, vertical);
    }
    return draw_pixel(scene, x, y);
}

static void draw_row(unsigned y, uint8_t *row, void *context)
{
    render_t *scene = context;
    for (unsigned x = 0; x < FRAME_WIDTH; x += 4) {
        uint8_t group = 0;
        for (unsigned i = 0; i < 4; ++i) {
            group = (group << 2) | transformed_pixel(scene, x + i, y);
        }
        row[x / 4] = group;
    }
}

static uint64_t hash_bytes(uint64_t hash, const void *data, size_t size)
{
    const unsigned char *bytes = data;
    for (size_t i = 0; i < size; ++i)
        hash = (hash ^ bytes[i]) * UINT64_C(1099511628211);
    return hash;
}

static uint64_t hash_text(uint64_t hash, const char *text)
{
    return hash_bytes(hash, text, strlen(text) + 1);
}

static uint64_t visual_signature(const render_t *scene, uint64_t seed)
{
    const screen_view_t *view = &scene->view;
    const unsigned identity[] = {view->pattern, view->pattern ? 0 : view->mode, view->rotation};
    uint64_t hash = hash_bytes(seed, identity, sizeof(identity));
    if (view->pattern) return hash;

    if (scene->gallery.pixels) {
        unsigned height = FRAME_HEIGHT;
        if (view->mode == SCREEN_COMBINED)
            height = scene->weather.has_week ? WEATHER_COMPACT_WEEK_TOP : WEATHER_COMPACT_TOP;
        const size_t stride = FRAME_WIDTH / 4;
        hash = hash_bytes(hash, scene->gallery.pixels + ((FRAME_HEIGHT - height) / 2) * stride,
                          height * stride);
    }

    if (view->mode == SCREEN_CALENDAR) {
        const calendar_panel_t *calendar = &scene->calendar;
        const unsigned date[] = {calendar->month, calendar->today, calendar->first_column, calendar->days};
        return hash_text(hash_bytes(hash, date, sizeof(date)), calendar->year);
    }
    if (view->mode != SCREEN_WEATHER && view->mode != SCREEN_COMBINED) return hash;

    const weather_panel_t *weather = &scene->weather;
    const bool compact = view->mode == SCREEN_COMBINED;
    const bool pending = weather->sky == SKY_UNAVAILABLE;
    const unsigned state[] = {weather->sky, weather->has_week,
                              !compact && pending && weather->location_set};
    hash = hash_bytes(hash, state, sizeof(state));
    if (!compact) hash = hash_text(hash, weather->date);
    if (!pending) hash = hash_text(hash, weather->temperature);
    if (weather->has_week) {
        for (unsigned i = 0; i < FORECAST_VISIBLE_DAYS; ++i) {
            const weather_tile_t *tile = &weather->week[i];
            hash = hash_bytes(hash, &tile->sky, sizeof(tile->sky));
            hash = hash_text(hash_text(hash, tile->date), tile->range);
        }
    }
    // A newer fetch timestamp alone does not change the information on the display.
    return hash;
}

static void refresh_loop(void *arg)
{
    (void)arg;
    const esp_app_desc_t *app = esp_app_get_description();
    const uint64_t seed = hash_bytes(UINT64_C(14695981039346656037), app->app_elf_sha256,
                                     sizeof(app->app_elf_sha256));
    uint64_t last = 0;
    bool saved = display_store && nvs_get_u64(display_store, "shown", &last) == ESP_OK;
    bool valid = saved;
    screen_request_t request;
    while (xQueueReceive(requests, &request, portMAX_DELAY)) {
        const screen_view_t next = request.view;
        render_t scene = { .view = next };
        if (!next.pattern && next.mode == SCREEN_CALENDAR) {
            struct tm local;
            if (network_local_date(&local)) calendar_panel_prepare(&scene.calendar, &local);
        }
        if (!next.pattern && (next.mode == SCREEN_WEATHER || next.mode == SCREEN_COMBINED)) {
            const network_status_t snapshot = network_status();
            struct tm local;
            time_t now = time(NULL);
            if (weather_forecast_time(&snapshot.forecast, now, &local) || network_local_date(&local))
                strftime(scene.weather.date, sizeof(scene.weather.date), "%m/%d", &local);
            scene.weather.location_set = snapshot.weather_location_set;
            if (snapshot.has_weather) {
                if (weather_forecast_time(&snapshot.forecast, snapshot.updated_at, &local) ||
                    network_local_time(snapshot.updated_at, &local))
                    strftime(scene.weather.updated, sizeof(scene.weather.updated), "%H:%M", &local);
                const int degrees = (int)floor(snapshot.temperature + 0.5);
                snprintf(scene.weather.temperature, sizeof(scene.weather.temperature), "%d", degrees);
                scene.weather.sky = weather_sky(snapshot.weather_code);
                const forecast_day_t *week = next.hide_forecast ? NULL :
                    weather_forecast_week(&snapshot.forecast, now);
                if (week) {
                    scene.weather.has_week = true;
                    for (unsigned i = 0; i < FORECAST_VISIBLE_DAYS; ++i) {
                        weather_tile_t *tile = &scene.weather.week[i];
                        tile->sky = weather_sky(week[i].code);
                        snprintf(tile->date, sizeof(tile->date), "%02u/%02u",
                                 (unsigned)(week[i].date / 100 % 100), (unsigned)(week[i].date % 100));
                        snprintf(tile->range, sizeof(tile->range), "%d/%d",
                                 (int)week[i].high, (int)week[i].low);
                    }
                }
            }
        }
        if (!next.pattern && (next.mode == SCREEN_PHOTO || next.mode == SCREEN_COMBINED))
            (void)gallery_open(next.slot, &scene.gallery);
        const bool todo = !next.pattern && next.mode == SCREEN_TODO;
        if (todo && !todo_open(&scene.gallery)) continue;
        const uint64_t signature = visual_signature(&scene, seed);
        if (!request.force && valid && signature == last) {
            atomic_store(&display_state, 2);
            ESP_LOGI(TAG, "unchanged screen, skipped refresh");
        } else {
            // Forget the old image before driving the glass in case power is lost mid-refresh.
            if (saved) {
                esp_err_t err = nvs_erase_key(display_store, "shown");
                if (err == ESP_OK) err = nvs_commit(display_store);
                if (err == ESP_OK || err == ESP_ERR_NVS_NOT_FOUND) saved = false;
                else ESP_LOGW(TAG, "could not invalidate saved image: %s", esp_err_to_name(err));
            }
            atomic_store(&display_state, 1);
            valid = panel_refresh(draw_row, &scene) == ESP_OK;
            if (valid) {
                last = signature;
                if (display_store) {
                    esp_err_t err = nvs_set_u64(display_store, "shown", last);
                    if (err == ESP_OK) err = nvs_commit(display_store);
                    saved = saved || err == ESP_OK;
                    if (err != ESP_OK) ESP_LOGW(TAG, "could not save displayed image: %s", esp_err_to_name(err));
                }
            }
            atomic_store(&display_state, valid ? 2 : -1);
        }
        if (todo) todo_close(&scene.gallery);
        else gallery_close(&scene.gallery);
    }
}

esp_err_t screen_init(void)
{
    esp_err_t err = nvs_open("paper_screen", NVS_READWRITE, &display_store);
    if (err != ESP_OK) ESP_LOGW(TAG, "display history is memory-only: %s", esp_err_to_name(err));
    err = panel_init();
    if (err != ESP_OK) return err;
    requests = xQueueCreate(1, sizeof(screen_request_t));
    if (!requests) return ESP_ERR_NO_MEM;
    return xTaskCreate(refresh_loop, "paper_screen", 4096, NULL, 3, NULL) == pdPASS
           ? ESP_OK : ESP_ERR_NO_MEM;
}

void screen_show(screen_view_t view)
{
    const screen_request_t request = { .view = view };
    xQueueOverwrite(requests, &request);
}

void screen_force(screen_view_t view)
{
    const screen_request_t request = { .view = view, .force = true };
    xQueueOverwrite(requests, &request);
}

const char *screen_state(void)
{
    switch (atomic_load(&display_state)) {
        case 1: return "refreshing";
        case 2: return "complete";
        case -1: return "error";
        default: return "idle";
    }
}
