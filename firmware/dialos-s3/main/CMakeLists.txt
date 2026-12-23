idf_component_register(
    SRCS "main.c" "net.c" "link.c" "dcota.c" "settings.c" "screen.c"
         "ui_shell.c" "ui_launcher.c" "app_settings.c"
         "ha.c" "app_casa.c" "casa_ring.c" "casa_cam.c" "idle.c" "pin.c" "apps.c" "rt.c" "ui_wifi.c" "metrics.c" "power.c"
         "zp.c" "app_zprobe.c" "bus.c" "energy.c" "comp.c" "app_mesa.c" "ui_ring.c" "timer.c" "app_timer.c" "app_lanterna.c" "notif.c" "webauth.c" "palm.c" "palm_learn.c" "alerts.c" "sheets.c"
    INCLUDE_DIRS "."
    EMBED_TXTFILES "web/index.html" "web/wifi.html"
    PRIV_REQUIRES dial_bsp dial_ui dialink dialink_node lvgl
                  esp_driver_uart esp_driver_gpio esp_pm esp_timer app_update nvs_flash esp_wifi esp_netif esp_event
                  esp_http_server esp_https_ota esp_http_client mbedtls cjson esp_app_format
                  mdns esp_websocket_client esp_jpeg esp_psram fatfs log littlefs zprobe espcoredump)
