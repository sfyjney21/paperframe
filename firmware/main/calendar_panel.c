#include "calendar_panel.h"
#include "panel_type.h"

#include <stdio.h>

enum { INK, PAPER, OCHRE, CLAY };
enum { LEFT = 55, CELL = 94, RIGHT = LEFT + CELL * 7, GRID_TOP = 201, GRID_HEIGHT = 318 };

#include "calendar_font.h"

void calendar_panel_prepare(calendar_panel_t *view, const struct tm *date)
{
    *view = (calendar_panel_t){0};
    if (!date || date->tm_year < 70 || date->tm_year > 8099 ||
        date->tm_mon < 0 || date->tm_mon >= 12 ||
        date->tm_wday < 0 || date->tm_wday > 6) return;

    static const unsigned month_lengths[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    unsigned year = date->tm_year + 1900;
    unsigned month = date->tm_mon;
    bool leap = year % 4 == 0 && (year % 100 != 0 || year % 400 == 0);
    unsigned days = month_lengths[month] + (month == 1 && leap);
    if (date->tm_mday < 1 || (unsigned)date->tm_mday > days) return;

    view->month = month + 1;
    view->today = date->tm_mday;
    view->first_column = (date->tm_wday + 7 - (date->tm_mday - 1) % 7) % 7;
    view->days = days;
    view->rows = (view->first_column + days + 6) / 7;
    snprintf(view->year, sizeof(view->year), "%u", year);
}

static bool month_at(unsigned month, int x, int y)
{
    if (y < 48 || y > 129 || x < LEFT || x > LEFT + 240) return false;
    int left = LEFT;
    if (month > 10) {
        const glyph_t *ten = &cal_month_glyphs[9];
        if (glyph_at(ten, x, y, left, 124, 1)) return true;
        left += ten->advance;
        month -= 10;
    }
    const glyph_t *number = &cal_month_glyphs[month - 1];
    return glyph_at(number, x, y, left, 124, 1) ||
        glyph_at(&cal_month_glyphs[10], x, y, left + number->advance, 124, 1);
}

static bool year_at(const char *year, int x, int y)
{
    if (x < RIGHT - 126 || x >= RIGHT || y < 83 || y > 123) return false;
    int left = RIGHT;
    for (int i = 3; i >= 0; --i) {
        const glyph_t *digit = &cal_day_glyphs[year[i] - '0'];
        left -= digit->advance;
        if (glyph_at(digit, x, y, left, 118, 1)) return true;
    }
    return false;
}

static bool day_at(int day, int x, int y, int center, int baseline)
{
    const glyph_t *ones = &cal_day_glyphs[day % 10];
    const glyph_t *tens = day >= 10 ? &cal_day_glyphs[day / 10] : NULL;
    int width = ones->advance + (tens ? tens->advance : 0);
    int left = center - width / 2;
    if (tens) {
        if (glyph_at(tens, x, y, left, baseline, 1)) return true;
        left += tens->advance;
    }
    return glyph_at(ones, x, y, left, baseline, 1);
}

unsigned calendar_panel_pixel(const calendar_panel_t *view, int x, int y)
{
    if (x < LEFT || x >= RIGHT) return PAPER;
    if (y >= 147 && y < 149) return INK;
    if (!view->month) {
        if (glyph_at(&cal_wait_title, x, y, LEFT, 124, 1) ||
            glyph_at(&cal_wait_hint, x, y, LEFT, 255, 1)) return INK;
        return PAPER;
    }
    if (y < 147)
        return month_at(view->month, x, y) || year_at(view->year, x, y) ? INK : PAPER;
    const int column = (x - LEFT) / CELL;
    const int center = LEFT + column * CELL + CELL / 2;
    const bool weekend = column == 0 || column == 6;

    if (y < GRID_TOP) {
        const glyph_t *label = &cal_weekday_glyphs[column];
        if (glyph_at(label, x, y, center - label->advance / 2, 185, 1)) return weekend ? CLAY : INK;
        if (weekend && y >= 193 && y < 196 && x >= center - 15 && x < center + 15)
            return OCHRE;
        return PAPER;
    }

    if (y >= GRID_TOP + GRID_HEIGHT) return PAPER;
    int cell_height = GRID_HEIGHT / view->rows;
    if (cell_height > 74) cell_height = 74;
    int row = (y - GRID_TOP) / cell_height;
    int day = row * 7 + column - (int)view->first_column + 1;
    if (day < 1 || day > (int)view->days) return PAPER;
    int mid_y = GRID_TOP + row * cell_height + cell_height / 2;
    bool digit = day_at(day, x, y, center, mid_y + 15);
    if ((unsigned)day == view->today) {
        int dx = x - center, dy = y - mid_y;
        if (dx < 0) dx = -dx;
        dx = dx > 10 ? dx - 10 : 0;
        const int radius = 24;
        if (dx * dx + dy * dy <= radius * radius) return digit ? PAPER : CLAY;
    }
    return digit ? (weekend ? CLAY : INK) : PAPER;
}
