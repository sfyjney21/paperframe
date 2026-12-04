#include "wire.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static unsigned received;

static bool check_record(uint8_t kind, uint16_t id, const uint8_t *body, size_t size)
{
    static const char command[] = "{\"action\":\"status\"}";
    if (received == 0) {
        assert(kind == WIRE_COMMAND && id == 42 && size == sizeof(command) - 1);
        assert(memcmp(command, body, size) == 0);
    } else {
        assert(kind == WIRE_PIXELS && id == 43 && size == 5);
        assert(wire_u32(body) == 0x1a200 && body[4] == 0xaa);
    }
    ++received;
    return true;
}

int main(void)
{
    static const char command[] = "{\"action\":\"status\"}";
    static const uint8_t pixels[] = {0, 0xa2, 1, 0, 0xaa};
    static const uint8_t check[] = "123456789";
    assert(wire_crc32_update(0, check, sizeof(check) - 1) == 0xcbf43926);
    uint32_t partial = wire_crc32_update(0, check, 3);
    assert(wire_crc32_update(partial, check + 3, 6) == 0xcbf43926);

    uint8_t packet[2 * WIRE_HEADER + sizeof(command) - 1 + sizeof(pixels)];
    size_t cursor = WIRE_HEADER + sizeof(command) - 1;
    wire_header(packet, WIRE_COMMAND, 42, sizeof(command) - 1);
    memcpy(packet + WIRE_HEADER, command, sizeof(command) - 1);
    wire_header(packet + cursor, WIRE_PIXELS, 43, sizeof(pixels));
    memcpy(packet + cursor + WIRE_HEADER, pixels, sizeof(pixels));

    for (size_t cut = 0; cut < sizeof(packet); ++cut) {
        wire_stream_t stream = {0};
        received = 0;
        assert(wire_feed(&stream, packet, cut, check_record));
        assert(wire_feed(&stream, packet + cut, sizeof(packet) - cut, check_record));
        assert(stream.used == 0 && received == 2);
    }

    wire_stream_t stream = {0};
    uint8_t bad_header[] = {1, 4, WIRE_PIXELS, 0, 0};
    received = 0;
    assert(!wire_feed(&stream, bad_header, sizeof(bad_header), check_record));
    assert(stream.used == 0);
    assert(wire_feed(&stream, packet, sizeof(packet), check_record));
    assert(received == 2);
    puts("Firmware record handling and incremental CRC passed");
}
