/*
 * DialOS Hardware Diagnostics v0.1 (ESP32-S3).
 *
 * Boots every subsystem of the Waveshare ESP32-S3-Knob-Touch-LCD-1.8 in a
 * fixed order, records PASS/WARN/FAIL per subsystem, and is reachable from the
 * first boot for over-the-air updates (web UI at http://dialos.local).
 *
 * Order matters:
 *   1. display      — so every later step can show its result
 *   2. input        — I2C bus shared with haptics
 *   3. link probe   — decides whether GPIO38 is the UART or the haptic enable
 *   4. haptics      — drives GPIO38 only if the link did not take it
 *   5. battery, system, microSD
 *   6. network + OTA (confirms a freshly installed image after its self-test)
 *   7. UI
 */
#include "diag.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "net.h"
#include "nvs_flash.h"

void app_main(void)
{
    esp_err_t e = nvs_flash_init();
    if (e == ESP_ERR_NVS_NO_FREE_PAGES || e == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        nvs_flash_init();
    }
    report_line("DialOS Hardware Diagnostics starting");

    if (lcd_init() == ESP_OK) {
        gfx_clear(C_BG);
        gfx_ring(180, 180, 150, 166, C_ACCENT);
        gfx_text_center(150, "DialOS", C_FG, C_BG, 2);
        gfx_text_center(200, "diagnostico", C_DIM, C_BG, 1);
        lcd_present();
        lcd_backlight(80);
        results_set(TEST_DISPLAY, T_PASS, "init OK @%d MHz", CONFIG_DIAG_LCD_PCLK_MHZ);
    } else {
        results_set(TEST_DISPLAY, T_FAIL, "init failed");
    }

    input_init();
    results_set(TEST_KNOB, T_RUNNING, "turn both ways (Entrada)");
    link_start();
    haptic_init(link_pin_tx() != PIN_HAPTIC_EN);
    battery_init();
    system_test();
    sd_run_test();
    results_set(TEST_USB, T_PENDING, "opt-in: page USB");
    results_set(TEST_WIFI, T_PENDING, "tap on Wi-Fi page");
    net_start();
    ui_start();
    report_line("boot sequence done");
}
