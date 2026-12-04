#include "gallery.h"

#include "esp_partition.h"
#include "freertos/FreeRTOS.h"
#include "nvs.h"
#include "wire.h"

enum { BANK_BYTES = 0x1a000, BANK_COUNT = 2, VERIFY_BLOCK = 512 };

_Static_assert((unsigned)FRAME_BYTES <= BANK_BYTES, "gallery bank too small");
_Static_assert(BANK_BYTES % 4096 == 0, "bank must align with flash sectors");

static const esp_partition_t *partition;
static nvs_handle_t index_nvs;
static uint8_t active_banks;
static portMUX_TYPE bank_lock = portMUX_INITIALIZER_UNLOCKED;
static unsigned pinned_slot = FRAME_SLOTS;
static unsigned pinned_bank;

static struct {
    bool active;
    unsigned slot;
    unsigned bank;
    uint32_t offset;
    uint32_t checksum;
} staging;

static unsigned active_bank(unsigned slot)
{
    return (active_banks >> (slot * 2)) & 3;
}

static size_t bank_address(unsigned slot, unsigned bank)
{
    return (slot * BANK_COUNT + bank) * BANK_BYTES;
}

esp_err_t gallery_init(void)
{
    partition = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, 0x41, "gallery");
    if (!partition || partition->size < FRAME_SLOTS * BANK_COUNT * BANK_BYTES)
        return ESP_ERR_NOT_FOUND;
    esp_err_t err = nvs_open("paper_gallery", NVS_READWRITE, &index_nvs);
    if (err != ESP_OK) return err;
    err = nvs_get_u8(index_nvs, "banks", &active_banks);
    return err == ESP_ERR_NVS_NOT_FOUND ? ESP_OK : err;
}

static unsigned get_active_bank(unsigned slot)
{
    if (slot >= FRAME_SLOTS) return 0;
    portENTER_CRITICAL(&bank_lock);
    unsigned bank = active_bank(slot);
    portEXIT_CRITICAL(&bank_lock);
    return bank <= 2 ? bank : 0;
}

bool gallery_has(unsigned slot)
{
    return get_active_bank(slot) != 0;
}

static esp_err_t store_banks(uint8_t banks)
{
    esp_err_t err = nvs_set_u8(index_nvs, "banks", banks);
    if (err == ESP_OK) err = nvs_commit(index_nvs);
    if (err == ESP_OK) {
        portENTER_CRITICAL(&bank_lock);
        active_banks = banks;
        portEXIT_CRITICAL(&bank_lock);
    }
    return err;
}

esp_err_t gallery_remove(unsigned slot)
{
    if (slot >= FRAME_SLOTS) return ESP_ERR_INVALID_ARG;
    if (!gallery_has(slot)) return ESP_ERR_NOT_FOUND;
    esp_err_t err = store_banks(active_banks & ~(3u << (slot * 2)));
    if (err == ESP_OK && staging.active && staging.slot == slot) staging.active = false;
    return err;
}

esp_err_t gallery_open(unsigned slot, gallery_view_t *view)
{
    if (slot >= FRAME_SLOTS) return ESP_ERR_INVALID_ARG;
    portENTER_CRITICAL(&bank_lock);
    unsigned bank = active_bank(slot);
    if ((bank != 1 && bank != 2) || pinned_slot != FRAME_SLOTS) {
        portEXIT_CRITICAL(&bank_lock);
        return ESP_ERR_NOT_FOUND;
    }
    pinned_slot = slot;
    pinned_bank = bank - 1;
    portEXIT_CRITICAL(&bank_lock);
    const void *mapped = NULL;
    esp_err_t err = esp_partition_mmap(partition, bank_address(slot, bank - 1), FRAME_BYTES,
                                      ESP_PARTITION_MMAP_DATA, &mapped, &view->mapping);
    if (err == ESP_OK) {
        view->pixels = mapped;
    } else {
        portENTER_CRITICAL(&bank_lock);
        pinned_slot = FRAME_SLOTS;
        portEXIT_CRITICAL(&bank_lock);
    }
    return err;
}

void gallery_close(gallery_view_t *view)
{
    if (!view->pixels) return;
    esp_partition_munmap(view->mapping);
    view->pixels = NULL;
    portENTER_CRITICAL(&bank_lock);
    pinned_slot = FRAME_SLOTS;
    portEXIT_CRITICAL(&bank_lock);
}

esp_err_t gallery_start(unsigned slot, uint32_t checksum, uint32_t *offset)
{
    if (slot >= FRAME_SLOTS) return ESP_ERR_INVALID_ARG;
    if (staging.active && staging.slot == slot && staging.checksum == checksum) {
        *offset = staging.offset;
        return ESP_OK;
    }
    portENTER_CRITICAL(&bank_lock);
    unsigned bank = active_bank(slot) == 1 ? 1 : 0;
    bool in_use = pinned_slot == slot && pinned_bank == bank;
    portEXIT_CRITICAL(&bank_lock);
    if (in_use) return ESP_ERR_INVALID_STATE;
    staging.active = false;
    esp_err_t err = esp_partition_erase_range(partition, bank_address(slot, bank), BANK_BYTES);
    if (err != ESP_OK) return err;
    staging.active = true;
    staging.slot = slot;
    staging.bank = bank;
    staging.offset = 0;
    staging.checksum = checksum;
    *offset = 0;
    return ESP_OK;
}

esp_err_t gallery_write(uint32_t offset, const uint8_t *data, size_t size, uint32_t *next)
{
    if (!staging.active || offset != staging.offset || !size || size > FRAME_BYTES - offset)
        return ESP_ERR_INVALID_ARG;
    esp_err_t err = esp_partition_write(partition,
            bank_address(staging.slot, staging.bank) + offset, data, size);
    if (err != ESP_OK) {
        staging.active = false;
        return err;
    }
    staging.offset += size;
    *next = staging.offset;
    return ESP_OK;
}

esp_err_t gallery_commit(uint32_t checksum, unsigned *slot)
{
    if (!staging.active || staging.offset != FRAME_BYTES || staging.checksum != checksum)
        return ESP_ERR_INVALID_STATE;
    uint8_t buffer[VERIFY_BLOCK];
    const size_t base = bank_address(staging.slot, staging.bank);
    uint32_t read_crc = 0;
    for (size_t offset = 0; offset < FRAME_BYTES; offset += sizeof(buffer)) {
        size_t count = FRAME_BYTES - offset;
        if (count > sizeof(buffer)) count = sizeof(buffer);
        esp_err_t err = esp_partition_read(partition, base + offset, buffer, count);
        if (err != ESP_OK) return err;
        read_crc = wire_crc32_update(read_crc, buffer, count);
    }
    if (read_crc != checksum) {
        staging.active = false;
        return ESP_ERR_INVALID_CRC;
    }
    unsigned shift = staging.slot * 2;
    uint8_t next_banks = (active_banks & ~(3u << shift)) | ((staging.bank + 1) << shift);
    esp_err_t err = store_banks(next_banks);
    if (err != ESP_OK) return err;
    *slot = staging.slot;
    staging.active = false;
    return ESP_OK;
}

void gallery_cancel(void)
{
    staging.active = false;
}
