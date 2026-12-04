#include "wire.h"

#include <string.h>

static uint16_t read_u16(const uint8_t *bytes)
{
    return (uint16_t)bytes[0] | (uint16_t)bytes[1] << 8;
}

uint32_t wire_u32(const uint8_t *bytes)
{
    return (uint32_t)read_u16(bytes) | (uint32_t)read_u16(bytes + 2) << 16;
}

void wire_header(uint8_t *buffer, uint8_t kind, uint16_t id, uint16_t size)
{
    buffer[0] = size & 255;
    buffer[1] = size >> 8;
    buffer[2] = kind;
    buffer[3] = id & 255;
    buffer[4] = id >> 8;
}

bool wire_feed(wire_stream_t *stream, const uint8_t *data, size_t size,
               wire_receiver_t receiver)
{
    while (size) {
        size_t end = WIRE_HEADER;
        if (stream->used >= WIRE_HEADER) {
            end += read_u16(stream->bytes);
        }
        size_t take = end - stream->used;
        if (take > size) take = size;
        memcpy(stream->bytes + stream->used, data, take);
        stream->used += take;
        data += take;
        size -= take;
        if (stream->used < WIRE_HEADER) continue;
        uint8_t kind = stream->bytes[2];
        uint16_t body_size = read_u16(stream->bytes);
        if (body_size > WIRE_MAX_BODY ||
            (kind != WIRE_COMMAND && kind != WIRE_PIXELS)) {
            stream->used = 0;
            return false;
        }
        if (stream->used == WIRE_HEADER + (size_t)body_size) {
            stream->used = 0;
            if (!receiver(kind, read_u16(stream->bytes + 3),
                          stream->bytes + WIRE_HEADER, body_size)) return false;
        }
    }
    return true;
}

uint32_t wire_crc32_update(uint32_t previous, const uint8_t *data, size_t size)
{
    uint32_t crc = previous ^ UINT32_MAX;
    for (size_t i = 0; i < size; i++) {
        crc ^= data[i];
        for (unsigned bit = 0; bit < 8; bit++) {
            crc = (crc >> 1) ^ ((crc & 1u) ? UINT32_C(0xedb88320) : 0u);
        }
    }
    return crc ^ UINT32_MAX;
}
