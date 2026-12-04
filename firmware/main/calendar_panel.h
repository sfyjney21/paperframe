#pragma once

#include <time.h>

typedef struct {
    unsigned month, today, first_column, days, rows;
    char year[5];
} calendar_panel_t;

void calendar_panel_prepare(calendar_panel_t *view, const struct tm *date);
unsigned calendar_panel_pixel(const calendar_panel_t *view, int x, int y);
