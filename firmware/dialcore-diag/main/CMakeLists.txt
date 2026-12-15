idf_component_register(SRCS "main.c" "ota.c" "espnow.c" "ble.c" "power.c" "hid.c" "apple.c"
                       PRIV_REQUIRES dialink dialink_node esp_driver_uart esp_driver_gpio
                                     esp_driver_i2s esp_timer spi_flash app_update esp_app_format mbedtls log
                                     esp_wifi esp_netif esp_event nvs_flash bt esp_pm)
