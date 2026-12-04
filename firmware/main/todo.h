#pragma once

#include "gallery.h"

esp_err_t todo_init(void (*changed)(void));
esp_err_t todo_configure(const char *url, const char *token);
const char *todo_status(void);
bool todo_poll(void);
bool todo_open(gallery_view_t *view);
void todo_close(gallery_view_t *view);
