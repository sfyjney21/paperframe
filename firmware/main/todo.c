#include "todo.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "nvs.h"
#include "wire.h"

enum { BANK_SIZE = 0x1a000, POLL_SECONDS = 60 };
_Static_assert((size_t)FRAME_BYTES <= BANK_SIZE, "To Do frame fits in one bank");

typedef struct {
    char url[193];
    char token[97];
    char etag[67];
    uint8_t bank;
} todo_config_t;

typedef struct {
    char etag[67];
    uint32_t crc;
    bool has_crc;
} response_headers_t;

static const esp_partition_t *partition;
static SemaphoreHandle_t lock;
static nvs_handle_t preferences;
static todo_config_t config;
static unsigned generation;
static uint8_t pinned_bank;
static int64_t next_poll;
static bool failed;
static void (*on_changed)(void);

esp_err_t todo_init(void (*changed)(void))
{
    partition = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, 0x42, "todo");
    if (!partition || partition->size < BANK_SIZE * 2) return ESP_ERR_NOT_FOUND;
    lock = xSemaphoreCreateMutex();
    if (!lock) return ESP_ERR_NO_MEM;
    esp_err_t err = nvs_open("paper_todo", NVS_READWRITE, &preferences);
    if (err != ESP_OK) return err;
    size_t size = sizeof(config);
    if (nvs_get_blob(preferences, "settings", &config, &size) != ESP_OK ||
        size != sizeof(config) || config.bank > 2 ||
        config.url[sizeof(config.url) - 1] || config.token[sizeof(config.token) - 1] ||
        config.etag[sizeof(config.etag) - 1]) memset(&config, 0, sizeof(config));
    on_changed = changed;
    return ESP_OK;
}

static esp_err_t save(const todo_config_t *value)
{
    esp_err_t err = nvs_set_blob(preferences, "settings", value, sizeof(*value));
    if (err == ESP_OK) err = nvs_commit(preferences);
    if (err == ESP_OK) config = *value;
    return err;
}

esp_err_t todo_configure(const char *url, const char *token)
{
    if (!url || !token || strlen(url) >= sizeof(config.url) || strlen(token) >= sizeof(config.token))
        return ESP_ERR_INVALID_ARG;
    const char *safe_token = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    if (*url || *token) {
        if (strncmp(url, "https://", 8) || strlen(token) < 32 || strspn(token, safe_token) != strlen(token))
            return ESP_ERR_INVALID_ARG;
        const char *authority = url + 8;
        const char *path = strchr(authority, '/');
        if (!path || path == authority || strcspn(url, "@?#\\ \t\r\n") != strlen(url))
            return ESP_ERR_INVALID_ARG;
    }
    xSemaphoreTake(lock, portMAX_DELAY);
    esp_err_t err = ESP_OK;
    if (strcmp(config.url, url) || strcmp(config.token, token)) {
        todo_config_t updated = {0};
        strlcpy(updated.url, url, sizeof(updated.url));
        strlcpy(updated.token, token, sizeof(updated.token));
        err = save(&updated);
        explicit_bzero(updated.token, sizeof(updated.token));
        if (err == ESP_OK) {
            ++generation;
            next_poll = 0;
            failed = false;
        }
    }
    xSemaphoreGive(lock);
    return err;
}

const char *todo_status(void)
{
    xSemaphoreTake(lock, portMAX_DELAY);
    const char *status = !config.url[0] ? "unset" : failed ? "error" : config.bank ? "ready" : "waiting";
    xSemaphoreGive(lock);
    return status;
}

bool todo_open(gallery_view_t *view)
{
    xSemaphoreTake(lock, portMAX_DELAY);
    bool ready = config.bank && esp_partition_mmap(partition, (config.bank - 1) * BANK_SIZE,
        FRAME_BYTES, ESP_PARTITION_MMAP_DATA, (const void **)&view->pixels, &view->mapping) == ESP_OK;
    if (ready) pinned_bank = config.bank;
    xSemaphoreGive(lock);
    return ready;
}

void todo_close(gallery_view_t *view)
{
    if (!view->pixels) return;
    xSemaphoreTake(lock, portMAX_DELAY);
    esp_partition_munmap(view->mapping);
    pinned_bank = 0;
    xSemaphoreGive(lock);
}

static bool hex(const char *value, size_t length)
{
    for (size_t i = 0; i < length; ++i) if (!isxdigit((unsigned char)value[i])) return false;
    return true;
}

static esp_err_t on_header(esp_http_client_event_t *event)
{
    if (event->event_id != HTTP_EVENT_ON_HEADER) return ESP_OK;
    response_headers_t *headers = event->user_data;
    const char *value = event->header_value;
    if (!strcasecmp(event->header_key, "ETag") && strlen(value) == 66 &&
        value[0] == '"' && value[65] == '"' && hex(value + 1, 64))
        memcpy(headers->etag, value, sizeof(headers->etag));
    if (!strcasecmp(event->header_key, "X-PaperFrame-CRC32") && strlen(value) == 8 && hex(value, 8)) {
        headers->crc = strtoul(value, NULL, 16);
        headers->has_crc = true;
    }
    return ESP_OK;
}

static int download(todo_config_t *current, uint8_t bank)
{
    response_headers_t headers = {0};
    esp_http_client_config_t request = {
        .url = current->url, .timeout_ms = 9000, .buffer_size = 1024,
        .disable_auto_redirect = true, .crt_bundle_attach = esp_crt_bundle_attach,
        .event_handler = on_header, .user_data = &headers, .addr_type = HTTP_ADDR_TYPE_INET,
    };
    esp_http_client_handle_t client = esp_http_client_init(&request);
    if (!client) return -1;
    char authorization[sizeof(current->token) + 7];
    snprintf(authorization, sizeof(authorization), "Bearer %s", current->token);
    esp_err_t auth = esp_http_client_set_header(client, "Authorization", authorization);
    explicit_bzero(authorization, sizeof(authorization));
    esp_err_t conditional = current->etag[0] ? esp_http_client_set_header(client, "If-None-Match", current->etag) : ESP_OK;
    int result = -1;
    if (auth != ESP_OK || conditional != ESP_OK || esp_http_client_open(client, 0) != ESP_OK) goto done;
    int64_t length = esp_http_client_fetch_headers(client);
    const int status = esp_http_client_get_status_code(client);
    if (status == 304 && current->bank) {
        result = 0;
        goto done;
    }
    if (status != 200 || length != FRAME_BYTES || !headers.has_crc || !headers.etag[0]) goto done;
    const size_t base = (bank - 1) * BANK_SIZE;
    if (esp_partition_erase_range(partition, base, BANK_SIZE) != ESP_OK) goto done;
    uint8_t buffer[768];
    size_t offset = 0;
    uint32_t crc = 0;
    int64_t deadline = esp_timer_get_time() + 25000000;
    while (offset < FRAME_BYTES && esp_timer_get_time() < deadline) {
        size_t remaining = FRAME_BYTES - offset;
        int count = esp_http_client_read(client, (char *)buffer,
                                         remaining < sizeof(buffer) ? remaining : sizeof(buffer));
        if (count <= 0 || esp_partition_write(partition, base + offset, buffer, count) != ESP_OK) goto done;
        crc = wire_crc32_update(crc, buffer, count);
        offset += count;
    }
    if (offset == FRAME_BYTES && esp_http_client_is_complete_data_received(client) && crc == headers.crc) {
        current->bank = bank;
        memcpy(current->etag, headers.etag, sizeof(current->etag));
        result = 1;
    }
done:
    esp_http_client_cleanup(client);
    return result;
}

bool todo_poll(void)
{
    xSemaphoreTake(lock, portMAX_DELAY);
    const int64_t now = esp_timer_get_time();
    uint8_t target = config.bank == 1 ? 2 : 1;
    if (!config.bank && pinned_bank == target) target = 2;
    if (!config.url[0] || now < next_poll || pinned_bank == target) {
        xSemaphoreGive(lock);
        return false;
    }
    todo_config_t current = config;
    unsigned version = generation;
    next_poll = now + POLL_SECONDS * 1000000LL;
    xSemaphoreGive(lock);

    int outcome = download(&current, target);
    xSemaphoreTake(lock, portMAX_DELAY);
    bool changed = false;
    if (version == generation) {
        if (outcome == 1 && save(&current) != ESP_OK) outcome = -1;
        changed = outcome == 1;
        failed = outcome < 0;
    }
    xSemaphoreGive(lock);
    explicit_bzero(current.token, sizeof(current.token));
    if (changed && on_changed) on_changed();
    return true;
}
