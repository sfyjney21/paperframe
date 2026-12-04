#include "weather_panel.h"
#include "panel_type.h"

#include <stdint.h>
#include <stdlib.h>

enum { INK, PAPER, OCHRE, CLAY };

#include "weather_font.h"

static bool rectangle(int x, int y, int left, int top, int right, int bottom)
{
    return x >= left && x < right && y >= top && y < bottom;
}

static bool disc(int x, int y, int cx, int cy, int radius)
{
    int dx = x - cx, dy = y - cy;
    return dx * dx + dy * dy <= radius * radius;
}

static bool cloud(int x, int y, int inset)
{
    return rectangle(x, y, 52 + inset, 111 + inset, 191 - inset, 139 - inset) ||
        disc(x, y, 61, 120, 21 - inset) ||
        disc(x, y, 100, 100, 35 - inset) ||
        disc(x, y, 142, 103, 30 - inset) ||
        disc(x, y, 178, 120, 19 - inset);
}

weather_sky_t weather_sky(int code)
{
    if (code == 0) return SKY_CLEAR;
    if (code == 1 || code == 2) return SKY_PARTLY;
    if (code == 3) return SKY_CLOUDY;
    if (code == 45 || code == 48) return SKY_FOG;
    if ((code >= 71 && code <= 77) || code == 85 || code == 86) return SKY_SNOW;
    if (code >= 95) return SKY_STORM;
    if (code >= 51 && code <= 82) return SKY_RAIN;
    return SKY_UNKNOWN;
}

static unsigned sky_pixel(weather_sky_t sky, int x, int y)
{
    if (sky == SKY_CLEAR) {
        if (disc(x, y, 122, 105, 50)) return OCHRE;
        if (disc(x, y, 122, 105, 55)) return CLAY;
        if (rectangle(x, y, 70, 168, 160, 171)) return CLAY;
    }
    if (sky == SKY_PARTLY || sky == SKY_CLOUDY || sky == SKY_RAIN ||
        sky == SKY_SNOW || sky == SKY_STORM) {
        if (cloud(x, y, 0)) return cloud(x, y, 4) && sky <= SKY_CLOUDY ? PAPER : INK;
        if (sky == SKY_PARTLY && disc(x, y, 151, 78, 37)) return OCHRE;
        if (sky == SKY_CLOUDY && rectangle(x, y, 67, 151, 157, 155)) return INK;
        if (sky == SKY_RAIN && y >= 149 && y < 173 &&
            (x + (y - 149) / 2 >= 67 && x + (y - 149) / 2 <= 177) &&
            (x + (y - 149) / 2 - 67) % 24 <= 4) return CLAY;
        if (sky == SKY_SNOW && (disc(x, y, 83, 158, 4) || disc(x, y, 118, 168, 4) ||
            disc(x, y, 148, 156, 4) || disc(x, y, 174, 165, 4))) return CLAY;
        if (sky == SKY_STORM && rectangle(x, y, 101, 139, 147, 185)) {
            if ((y < 158 && x >= 136 - (y - 140) * 2 && x < 143 - (y - 140) / 2) ||
                (y >= 154 && y < 164 && x >= 105 && x <= 140) ||
                (y >= 161 && x >= 118 - (y - 161) / 2 && x <= 140 - (y - 161))) return CLAY;
        }
    }
    if (sky == SKY_FOG) {
        if (rectangle(x, y, 44, 106, 196, 109) || rectangle(x, y, 66, 128, 199, 132) ||
            rectangle(x, y, 41, 153, 173, 157)) return INK;
        if (disc(x, y, 142, 86, 41)) return OCHRE;
    }
    if ((sky == SKY_UNAVAILABLE || sky == SKY_UNKNOWN) &&
        disc(x, y, 122, 102, 46) && !disc(x, y, 122, 102, 43)) return INK;
    return PAPER;
}

unsigned weather_art_pixel(weather_sky_t sky, int x, int y)
{
    // Cut-paper hills at the bottom form a common horizon for each condition.
    const int far_hill = 178 + abs(x - 191) / 4;
    const int near_hill = 191 + abs(x - 38) / 6;
    if (y > near_hill) return CLAY;
    if (y > far_hill) return INK;
    return sky_pixel(sky, x, y);
}

static int glyph_index(char c)
{
    if (c == '-') return 10;
    if (c == ':') return 11;
    if (c == '/') return 12;
    return c - '0';
}

static int run_width(const glyph_t *font, const char *value, int reduction)
{
    int width = 0;
    for (const char *c = value; *c; ++c) width += font[glyph_index(*c)].advance / reduction;
    return width;
}

static bool run_at(const glyph_t *font, const char *value, int x, int y,
                   int left, int baseline, int reduction)
{
    if (x < left || y > baseline + 5 || y < baseline - 146 / reduction) return false;
    for (const char *c = value; *c; ++c) {
        const glyph_t *glyph = &font[glyph_index(*c)];
        if (glyph_at(glyph, x, y, left, baseline, reduction)) return true;
        left += glyph->advance / reduction;
        if (x < left) break;
    }
    return false;
}

static unsigned temperature_at(const weather_panel_t *view, int x, int y,
                               int left, int baseline, int reduction)
{
    if (run_at(temperature_glyphs, view->temperature, x, y, left, baseline, reduction)) return INK;
    const int degrees_x = left + run_width(temperature_glyphs, view->temperature, reduction) + 16 / reduction;
    const int degrees_y = baseline - 110 / reduction;
    if (disc(x, y, degrees_x, degrees_y, 14 / reduction) &&
        !disc(x, y, degrees_x, degrees_y, 9 / reduction)) return CLAY;
    return PAPER;
}

static unsigned week_at(const weather_panel_t *view, int x, int y, int top)
{
    enum { LEFT = 55, WIDTH = 94, HEIGHT = 124 };
    if (x < LEFT || x >= LEFT + WIDTH * FORECAST_VISIBLE_DAYS || y >= top + HEIGHT) return PAPER;
    if (y < top + 2) return INK;

    int column = (x - LEFT) / WIDTH;
    int center = LEFT + column * WIDTH + WIDTH / 2;
    if (column && x == LEFT + column * WIDTH && y >= top + 16 && y < top + 116) return INK;
    const weather_tile_t *tile = &view->week[column];
    int offset = y - top;
    if (offset < 41 && run_at(time_glyphs, tile->date, x, y,
                              center - run_width(time_glyphs, tile->date, 1) / 2, top + 33, 1))
        return INK;
    if (rectangle(x, y, center - 32, top + 42, center + 32, top + 87))
        return sky_pixel(tile->sky, 120 + (x - center) * 3, 52 + (offset - 42) * 3);
    if (offset < 91) return PAPER;

    int scale = run_width(time_glyphs, tile->range, 1) <= WIDTH - 13 ? 1 : 2;
    int length = run_width(time_glyphs, tile->range, scale);
    int left = center - (length + 6) / 2;
    if (run_at(time_glyphs, tile->range, x, y, left, top + 111, scale)) return INK;
    if (disc(x, y, left + length + 4, top + 96, 3) &&
        !disc(x, y, left + length + 4, top + 96, 1)) return INK;
    return PAPER;
}

unsigned weather_panel_pixel(const weather_panel_t *view, int x, int y, bool compact)
{
    static const glyph_t *const captions[] = {
        &ink_pending, &ink_clear, &ink_partly, &ink_cloudy, &ink_fog,
        &ink_rain, &ink_snow, &ink_storm, &ink_unknown,
    };
    const glyph_t *caption = captions[view->sky];
    bool ready = view->sky != SKY_UNAVAILABLE;

    if (compact) {
        if (view->has_week) {
            if (y >= 383 && y < 507) return week_at(view, x, y, 383);
            if (y >= 507) return PAPER;
            if (y < WEATHER_COMPACT_WEEK_TOP + 2) return INK;
            if (rectangle(x, y, 574, 311, 653, 378))
                return sky_pixel(view->sky, (x - 574) * 3, (y - 311) * 3);
            if (glyph_at(caption, x, y, 252, 361, 1)) return INK;
            return temperature_at(view, x, y, 58, 371, 3);
        }
        if (rectangle(x, y, 0, WEATHER_COMPACT_TOP, 768, WEATHER_COMPACT_TOP + 3)) return INK;
        if (rectangle(x, y, 574, 443, 654, 523))
            return weather_art_pixel(view->sky, (x - 574) * 3, (y - 443) * 3);
        if (ready && y >= 444 && y <= 532) {
            unsigned degrees = temperature_at(view, x, y, 58, 525, 2);
            if (degrees != PAPER) return degrees;
        }
        return glyph_at(caption, x, y, ready ? 286 : 58, ready ? 496 : 507, 1) ? INK : PAPER;
    }

    if (glyph_at(&ink_heading, x, y, 57, 94, 1)) return INK;
    if (run_at(time_glyphs, view->date, x, y, 710 - run_width(time_glyphs, view->date, 1), 93, 1))
        return INK;
    if (rectangle(x, y, 57, 115, 711, 117)) return INK;

    if (view->has_week) {
        if (rectangle(x, y, 497, 130, 707, 340))
            return weather_art_pixel(view->sky, (x - 497) * 8 / 7, (y - 130) * 8 / 7);
        if (y >= 351 && y < 475) return week_at(view, x, y, 351);
    } else {
        if (rectangle(x, y, 57, 440, 711, 442)) return INK;
        if (rectangle(x, y, 466, 150, 706, 390))
            return weather_art_pixel(view->sky, x - 466, y - 150);
    }

    if (!ready) {
        const glyph_t *hint = view->location_set ? &ink_retry : &ink_setup;
        if (glyph_at(caption, x, y, 58, 245, 1) || glyph_at(hint, x, y, 58, 302, 1)) return INK;
        return PAPER;
    }

    if (x >= 47 && x < 451 && y >= 150 && y < 310) {
        unsigned degrees = temperature_at(view, x, y, 53, view->has_week ? 280 : 301,
                                          run_width(temperature_glyphs, view->temperature, 1) > 351 ? 2 : 1);
        if (degrees != PAPER) return degrees;
    }
    if (glyph_at(caption, x, y, 58, view->has_week ? 326 : 369, 1)) return INK;
    const int footer = view->has_week ? 518 : 490;
    if (view->updated[0] && (glyph_at(&ink_updated, x, y, 58, footer, 1) ||
        run_at(time_glyphs, view->updated, x, y, 58 + ink_updated.advance + 12, footer, 1))) return INK;
    return PAPER;
}
