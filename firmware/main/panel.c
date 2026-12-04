#include "panel.h"

#include <stdbool.h>
#include <string.h>

#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "gallery.h"

enum {
    PIN_CLK = 4, PIN_DIN = 6, PIN_CS = 7, PIN_DC = 1, PIN_RST = 3, PIN_BUSY = 10,
    RAM_WIDTH = FRAME_WIDTH, RAM_HEIGHT = FRAME_HEIGHT,
    PANEL_SETUP = 0x00, POWER_OFF = 0x02, POWER_ON = 0x04, DEEP_SLEEP = 0x07,
    WRITE_RAM = 0x10, REFRESH = 0x12, RESOLUTION = 0x61,
};

static const char *TAG = "se0398";
static spi_device_handle_t spi;
static DMA_ATTR uint8_t row[RAM_WIDTH / 4];

_Static_assert(RAM_WIDTH % 4 == 0, "controller source width must align to four pixels");
_Static_assert(RAM_HEIGHT % 2 == 0, "the two gate banks must have equal height");

static unsigned logical_row(unsigned ram_row)
{
    // SE0398NZ07-FNG-A0 interleaves its two gate banks. With the panel
    // tail on the right, odd RAM rows scan down from the top edge and
    // even RAM rows scan up from the bottom edge, meeting in the middle.
    unsigned from_edge = ram_row / 2;
    return ram_row % 2 ? from_edge : FRAME_HEIGHT - 1 - from_edge;
}

static void pause_ms(unsigned ms)
{
    vTaskDelay(pdMS_TO_TICKS(ms) + 1);
}

esp_err_t panel_init(void)
{
    gpio_set_level(PIN_CS, 1);
    gpio_set_level(PIN_RST, 1);
    const gpio_config_t outputs = {
        .pin_bit_mask = (1ULL << PIN_CS) | (1ULL << PIN_RST) | (1ULL << PIN_DC),
        .mode = GPIO_MODE_OUTPUT,
    };
    esp_err_t err = gpio_config(&outputs);
    if (err != ESP_OK) return err;
    const gpio_config_t input = {
        .pin_bit_mask = 1ULL << PIN_BUSY,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
    };
    err = gpio_config(&input);
    if (err != ESP_OK) return err;
    const spi_bus_config_t bus = {
        .sclk_io_num = PIN_CLK,
        .mosi_io_num = PIN_DIN,
        .miso_io_num = -1,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .data4_io_num = -1, .data5_io_num = -1,
        .data6_io_num = -1, .data7_io_num = -1,
        .max_transfer_sz = sizeof(row),
    };
    err = spi_bus_initialize(SPI2_HOST, &bus, SPI_DMA_CH_AUTO);
    if (err != ESP_OK) return err;
    const spi_device_interface_config_t device = {
        .mode = 0,
        .clock_speed_hz = 1000000,
        .spics_io_num = -1,
        .queue_size = 1,
        .flags = SPI_DEVICE_HALFDUPLEX,
    };
    err = spi_bus_add_device(SPI2_HOST, &device, &spi);
    if (err != ESP_OK) spi_bus_free(SPI2_HOST);
    return err;
}

static esp_err_t transmit(const uint8_t *bytes, size_t size)
{
    spi_transaction_t tx = { .length = size * 8 };
    if (size <= sizeof(tx.tx_data)) {
        memcpy(tx.tx_data, bytes, size);
        tx.flags = SPI_TRANS_USE_TXDATA;
    } else {
        tx.tx_buffer = bytes;
    }
    return spi_device_polling_transmit(spi, &tx);
}

static esp_err_t command(uint8_t opcode, const uint8_t *data, size_t size)
{
    gpio_set_level(PIN_DC, 0);
    gpio_set_level(PIN_CS, 0);
    esp_err_t err = transmit(&opcode, 1);
    if (err == ESP_OK && size) {
        gpio_set_level(PIN_DC, 1);
        err = transmit(data, size);
    }
    gpio_set_level(PIN_CS, 1);
    return err;
}

static esp_err_t await_level(int level, unsigned timeout_ms)
{
    int64_t end = esp_timer_get_time() + (int64_t)timeout_ms * 1000;
    while (gpio_get_level(PIN_BUSY) != level) {
        if (esp_timer_get_time() >= end) return ESP_ERR_TIMEOUT;
        pause_ms(10);
    }
    return ESP_OK;
}

static esp_err_t run_operation(uint8_t opcode, bool has_parameter, unsigned timeout_ms)
{
    const uint8_t argument = 0;
    esp_err_t err = command(opcode, &argument, has_parameter);
    // Check low immediately, then allow time for the controller to assert BUSY.
    if (err == ESP_OK) err = await_level(0, 1500);
    if (err == ESP_OK) err = await_level(1, timeout_ms);
    if (err != ESP_OK) ESP_LOGW(TAG, "command 0x%02x: %s", opcode, esp_err_to_name(err));
    return err;
}

esp_err_t panel_refresh(panel_row_t draw, void *context)
{
    if (!spi) return ESP_ERR_INVALID_STATE;
    const uint8_t setup[] = { 0x0f, 0x09 }; // Forward scan, on-chip waveform. R61 sets the active size.
    const uint8_t size[] = { RAM_WIDTH >> 8, RAM_WIDTH & 255, RAM_HEIGHT >> 8, RAM_HEIGHT & 255 };
    const uint8_t sleep_key = 0xa5;

    gpio_set_level(PIN_RST, 0);
    pause_ms(12);
    gpio_set_level(PIN_RST, 1);
    pause_ms(25);
    esp_err_t err = await_level(1, 1500);
    if (err == ESP_OK) err = command(PANEL_SETUP, setup, sizeof(setup));
    if (err == ESP_OK) err = command(RESOLUTION, size, sizeof(size));
    if (err == ESP_OK) err = run_operation(POWER_ON, false, 5000);
    if (err == ESP_OK) err = command(WRITE_RAM, NULL, 0);
    if (err == ESP_OK) {
        gpio_set_level(PIN_DC, 1);
        gpio_set_level(PIN_CS, 0);
        for (unsigned y = 0; y < RAM_HEIGHT && err == ESP_OK; ++y) {
            draw(logical_row(y), row, context);
            err = transmit(row, sizeof(row));
            if ((y & 31) == 31) taskYIELD();
        }
        gpio_set_level(PIN_CS, 1);
    }
    if (err == ESP_OK) err = run_operation(REFRESH, true, 45000);
    if (err == ESP_OK) err = run_operation(POWER_OFF, true, 5000);
    if (err == ESP_OK) {
        err = command(DEEP_SLEEP, &sleep_key, 1);
    } else {
        // Hardware reset returns the controller to defaults, including charge pump off.
        gpio_set_level(PIN_RST, 0);
        pause_ms(15);
        gpio_set_level(PIN_RST, 1);
    }
    ESP_LOGI(TAG, "refresh: %s", esp_err_to_name(err));
    return err;
}
