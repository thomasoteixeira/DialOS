idf_component_register(
    SRCS "src/bsp_lcd.c" "src/bsp_input.c" "src/bsp_haptic.c" "src/bsp_power.c" "src/bsp_sd.c"
    INCLUDE_DIRS "include"
    PRIV_INCLUDE_DIRS "src"
    REQUIRES esp_driver_i2c esp_lcd
    PRIV_REQUIRES esp_driver_spi esp_driver_gpio esp_driver_ledc esp_adc esp_driver_sdmmc sdmmc fatfs esp_timer esp_pm log)
