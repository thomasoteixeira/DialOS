idf_component_register(
    SRCS "main.c" "lcd.c" "gfx.c" "input.c" "haptic.c" "sys.c" "link.c" "usbc6.c" "net.c" "ui.c"
    INCLUDE_DIRS "."
    EMBED_TXTFILES "web/index.html"
    PRIV_REQUIRES dialink dialink_node
                  esp_driver_spi esp_driver_gpio esp_driver_ledc esp_driver_i2c esp_driver_uart
                  esp_driver_sdmmc esp_lcd esp_adc esp_psram esp_timer spi_flash app_update
                  fatfs sdmmc nvs_flash esp_wifi esp_netif esp_event esp_http_server
                  esp_https_ota esp_http_client mbedtls cjson esp_app_format
                  usb usb_host_cdc_acm mdns log)

# Status lines are deliberately clipped to the 40-column screen buffers.
target_compile_options(${COMPONENT_LIB} PRIVATE -Wno-format-truncation)
