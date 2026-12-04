idf_component_register(
    SRCS "main.c" "ble_link.c" "wire.c" "gallery.c" "screen.c"
         "panel.c" "network.c" "photo_lan.c" "weather_panel.c" "weather_forecast.c"
         "calendar_panel.c" "todo.c"
    INCLUDE_DIRS "."
    REQUIRES bt console esp_app_format esp_driver_gpio esp_driver_spi esp_driver_usb_serial_jtag
             esp_event esp_http_client esp_netif esp_partition esp_wifi
             mbedtls nvs_flash esp_timer lwip
)

# The row renderer is on the critical path before each e-paper update.
set_source_files_properties(screen.c weather_panel.c calendar_panel.c
    PROPERTIES COMPILE_OPTIONS "-O2")
