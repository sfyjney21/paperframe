#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
    WIRE_HEADER = 5,
    WIRE_MAX_BODY = 1024,
    WIRE_COMMAND = 1,
    WIRE_PIXELS = 2,
    WIRE_REPLY = 3,
};

typedef struct {
    size_t used;
    uint8_t bytes[WIRE_HEADER + WIRE_MAX_BODY];
} wire_stream_t;

typedef bool (*wire_receiver_t)(uint8_t kind, uint16_t id,
                                 const uint8_t *body, size_t size);

bool wire_feed(wire_stream_t *stream, const uint8_t *data, size_t size,
               wire_receiver_t receiver);
void wire_header(uint8_t *buffer, uint8_t kind, uint16_t id, uint16_t size);
uint32_t wire_u32(const uint8_t *bytes);
uint32_t wire_crc32_update(uint32_t previous, const uint8_t *data, size_t size);
