#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "esp_partition.h"

enum { FRAME_WIDTH = 768, FRAME_HEIGHT = 552, FRAME_BYTES = FRAME_WIDTH * FRAME_HEIGHT / 4,
       FRAME_SLOTS = 4 };

esp_err_t gallery_init(void);
bool gallery_has(unsigned slot);
esp_err_t gallery_remove(unsigned slot);
typedef struct {
    const uint8_t *pixels;
    esp_partition_mmap_handle_t mapping;
} gallery_view_t;

esp_err_t gallery_open(unsigned slot, gallery_view_t *view);
void gallery_close(gallery_view_t *view);
esp_err_t gallery_start(unsigned slot, uint32_t checksum, uint32_t *offset);
esp_err_t gallery_write(uint32_t offset, const uint8_t *data, size_t size, uint32_t *next);
esp_err_t gallery_commit(uint32_t checksum, unsigned *slot);
void gallery_cancel(void);
