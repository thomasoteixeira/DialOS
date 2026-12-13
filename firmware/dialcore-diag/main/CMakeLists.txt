idf_component_register(SRCS "main.c"
                       PRIV_REQUIRES dialink dialink_node esp_driver_uart esp_driver_gpio
                                     esp_driver_i2s esp_timer spi_flash app_update log)
