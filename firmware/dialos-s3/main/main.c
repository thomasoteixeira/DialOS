/*
 * DialOS for the ESP32-S3 side of the Dial (Phase 1).
 *
 * Boot order is chosen so the screen shows something as early as possible:
 * NVS -> power/SD -> UI (first frame) -> DialCore link -> Wi-Fi/web/OTA.
 * The diagnostics firmware stays in the factory partition as recovery.
 */
#include "dial_bsp.h"
#include "dial_ui.h"
#include "esp_app_desc.h"
#include "esp_log.h"
#include "dcota.h"
#include "ha.h"
#include "link.h"
#include "net.h"
#include "nvs_flash.h"
#include "screen.h"
#include "settings.h"
#include "apps.h"
#include "bus.h"
#include "energy.h"
#include "comp.h"
#include "metrics.h"
#include "power.h"
#include "ui.h"

static const char *TAG = "dialos";

void app_main(void)
{
    esp_err_t e = nvs_flash_init();
    if (e == ESP_ERR_NVS_NO_FREE_PAGES || e == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        e = nvs_flash_init();
    }
    ESP_ERROR_CHECK(e);
    ESP_LOGI(TAG, "DialOS %s", esp_app_get_description()->version);

    dial_power_init();
    power_boot_check(); /* woke from the empty-battery sleep without USB: back to sleep */
    dial_sd_mount();

    dial_ui_cfg_t ui = {.lcd_pclk_mhz = screen_wanted_mhz(), /* Ajustes > Tela */
                        #ifdef CONFIG_DIALOS_ROTATE_180
                        .rotate180 = true,
#endif
                        .brightness = settings_get_u8("bright", 70),
                        .knob_divisor = (uint8_t)ajustes_knob_divisor(ajustes_knob_level())};
    if (settings_get_u8("rot", 0)) ui.rotate180 = true;
    dial_ui_set_knob_dynamics(ajustes_knob_accel(), ajustes_knob_inertia());
    bus_start(); /* event bus: before the UI and every producer */
    ESP_ERROR_CHECK(dial_ui_start(&ui, ui_shell_build));
    power_start(); /* battery %, warnings, low-battery limits */
    energy_start(); /* screen dark: slower CPU, Wi-Fi and touch, panel and DialCore asleep */

    link_start();
    comp_start(); /* desk companion: BLE HID on DialCore when turned on */
    net_start();
    dcota_autosync_start(); /* DialCore follows the DialOS version by itself */
    ha_start();             /* Home Assistant: both houses, connect once Wi-Fi is up */
    metrics_start();        /* boot time, HA -> pixel, heap trend (docs/09 exit criteria) */
    apps_init();            /* declarative packages from /sys (after ha: they add entities) */
}
