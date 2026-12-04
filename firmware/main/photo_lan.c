#include "photo_lan.h"

#include <errno.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "gallery.h"
#include "lwip/sockets.h"
#include "psa/crypto.h"

enum { TAG_BYTES = 16, ACCEPT_SECONDS = 12, BLOCK_SECONDS = 7 };
static const char *TAG = "paper_lan";
static atomic_bool active;
static atomic_bool cancelled;

typedef struct {
    int listener;
    uint32_t offset;
    uint8_t key[PHOTO_LAN_KEY_BYTES];
    uint8_t encrypted[PHOTO_LAN_BLOCK + TAG_BYTES];
    uint8_t pixels[PHOTO_LAN_BLOCK];
} transfer_t;

bool photo_lan_busy(void)
{
    return atomic_load(&active);
}

static bool wait_readable(int fd, int64_t deadline)
{
    while (!atomic_load(&cancelled) && esp_timer_get_time() < deadline) {
        fd_set fds;
        FD_ZERO(&fds);
        FD_SET(fd, &fds);
        struct timeval timeout = { .tv_usec = 200000 };
        int ready = select(fd + 1, &fds, NULL, NULL, &timeout);
        if (ready > 0) return true;
        if (ready < 0 && errno != EINTR) return false;
    }
    return false;
}

static bool read_block(int client, uint8_t *output, size_t len)
{
    const int64_t deadline = esp_timer_get_time() + BLOCK_SECONDS * INT64_C(1000000);
    for (size_t read = 0; read < len;) {
        if (!wait_readable(client, deadline)) return false;
        ssize_t count = recv(client, output + read, len - read, 0);
        if (count <= 0) return false;
        read += count;
    }
    return true;
}

static void number_bytes(uint8_t *out, uint32_t value)
{
    for (unsigned i = 0; i < 4; ++i) out[i] = value >> (8 * i);
}

static esp_err_t receive_photo(int client, transfer_t *server)
{
    if (psa_crypto_init() != PSA_SUCCESS) return ESP_FAIL;
    psa_key_attributes_t attributes = PSA_KEY_ATTRIBUTES_INIT;
    psa_set_key_type(&attributes, PSA_KEY_TYPE_AES);
    psa_set_key_usage_flags(&attributes, PSA_KEY_USAGE_DECRYPT);
    psa_set_key_algorithm(&attributes, PSA_ALG_GCM);
    psa_key_id_t key = 0;
    psa_status_t key_result = psa_import_key(&attributes, server->key, sizeof(server->key), &key);
    psa_reset_key_attributes(&attributes);
    if (key_result != PSA_SUCCESS) return ESP_FAIL;
    esp_err_t result = ESP_OK;
    for (uint32_t index = 0; result == ESP_OK && server->offset < FRAME_BYTES; ++index) {
        size_t size = FRAME_BYTES - server->offset;
        if (size > PHOTO_LAN_BLOCK) size = PHOTO_LAN_BLOCK;
        if (!read_block(client, server->encrypted, size + TAG_BYTES)) {
            result = ESP_ERR_TIMEOUT;
            break;
        }
        uint8_t nonce[12] = { 0 };
        uint8_t offset[4];
        number_bytes(nonce + 8, index);
        number_bytes(offset, server->offset);
        size_t decoded = 0;
        if (psa_aead_decrypt(key, PSA_ALG_GCM, nonce, sizeof(nonce), offset, sizeof(offset),
                             server->encrypted, size + TAG_BYTES, server->pixels,
                             sizeof(server->pixels), &decoded) != PSA_SUCCESS || decoded != size) {
            result = ESP_ERR_INVALID_CRC;
            break;
        }
        result = gallery_write(server->offset, server->pixels, size, &server->offset);
        if (result == ESP_OK && server->offset < FRAME_BYTES) {
            const uint8_t ack = 0;
            if (send(client, &ack, 1, 0) != 1) result = ESP_FAIL;
        }
    }
    (void)psa_destroy_key(key);
    return result;
}

static void transfer_task(void *arg)
{
    transfer_t *server = arg;
    int64_t deadline = esp_timer_get_time() + ACCEPT_SECONDS * INT64_C(1000000);
    int client = wait_readable(server->listener, deadline)
        ? accept(server->listener, NULL, NULL) : -1;
    close(server->listener);
    esp_err_t result = ESP_ERR_TIMEOUT;
    if (client >= 0) {
        struct timeval timeout = { .tv_sec = 4 };
        (void)setsockopt(client, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
        result = receive_photo(client, server);
    }
    explicit_bzero(server, sizeof(*server));
    free(server);
    // Once the final ACK can be read, the BLE task may commit the staging bank.
    atomic_store(&active, false);
    if (client >= 0) {
        const uint8_t ack = result != ESP_OK;
        (void)send(client, &ack, 1, 0);
        close(client);
    }
    ESP_LOGI(TAG, "receive: %s", esp_err_to_name(result));
    vTaskDelete(NULL);
}

esp_err_t photo_lan_start(uint32_t address, uint32_t offset, photo_lan_offer_t *offer)
{
    if (!address || offset >= FRAME_BYTES || photo_lan_busy()) return ESP_ERR_INVALID_STATE;
    transfer_t *server = calloc(1, sizeof(*server));
    if (!server) return ESP_ERR_NO_MEM;
    int listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (listener < 0) { free(server); return ESP_FAIL; }
    struct sockaddr_in local = {
        .sin_family = AF_INET, .sin_addr.s_addr = address, .sin_port = 0,
    };
    socklen_t length = sizeof(local);
    if (bind(listener, (struct sockaddr *)&local, sizeof(local)) != 0 ||
        listen(listener, 1) != 0 ||
        getsockname(listener, (struct sockaddr *)&local, &length) != 0 ||
        !inet_ntop(AF_INET, &local.sin_addr, offer->address, sizeof(offer->address))) {
        close(listener);
        free(server);
        return ESP_FAIL;
    }

    server->listener = listener;
    server->offset = offset;
    esp_fill_random(server->key, sizeof(server->key));
    memcpy(offer->key, server->key, sizeof(offer->key));
    offer->port = ntohs(local.sin_port);
    atomic_store(&cancelled, false);
    atomic_store(&active, true);
    if (xTaskCreate(transfer_task, "paper_lan", 4096, server, 5, NULL) != pdPASS) {
        atomic_store(&active, false);
        close(listener);
        explicit_bzero(server, sizeof(*server));
        free(server);
        explicit_bzero(offer->key, sizeof(offer->key));
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

esp_err_t photo_lan_stop(void)
{
    atomic_store(&cancelled, true);
    int64_t deadline = esp_timer_get_time() + INT64_C(4500000);
    while (photo_lan_busy() && esp_timer_get_time() < deadline)
        vTaskDelay(pdMS_TO_TICKS(50) + 1);
    return photo_lan_busy() ? ESP_ERR_TIMEOUT : ESP_OK;
}
