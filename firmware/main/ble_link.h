#pragma once
#include "esp_err.h"
#include "wire.h"

typedef struct {
    uint32_t connection;
    uint16_t id;
    uint16_t size;
    uint8_t kind;
    uint8_t body[WIRE_MAX_BODY + 1];
} paper_request_t;

esp_err_t ble_link_init(void);
void ble_open_pairing(void);
bool ble_link_receive(paper_request_t *request);
bool ble_link_secure(uint32_t connection);
void ble_link_reply(const paper_request_t *request, const char *json);
