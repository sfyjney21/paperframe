#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    int left, top, width, height, advance;
    const uint8_t *bits;
} glyph_t;

static inline bool glyph_at(const glyph_t *glyph, int x, int y, int left, int baseline, int reduction)
{
    if (x < left + glyph->left / reduction) return false;
    int u = (x - left) * reduction - glyph->left;
    int v = (y - baseline) * reduction - glyph->top;
    if (u < 0 || u >= glyph->width || v < 0 || v >= glyph->height) return false;
    int stride = (glyph->width + 7) / 8;
    return (glyph->bits[v * stride + u / 8] >> (7 - u % 8)) & 1;
}
