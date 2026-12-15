/* Energy saving with the screen dark (energy.h). */
#include "energy.h"

#include "comp.h"
#include "dcota.h"
#include "dial_bsp.h"
#include "dial_ui.h"
#include "esp_log.h"
#include "esp_pm.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "idle.h"
#include "link.h"
#include "net.h"
#include "power.h"
#include "settings.h"
#include "zp.h"

static const char *TAG = "energy";
static const char *const s_names[] = {"na bateria", "sempre", "nunca"};
static esp_pm_lock_handle_t s_cpu;
static volatile bool s_saving;

static int s_mode = -1;

static int mode(void)
{
    if (s_mode < 0) {
        uint8_t m = settings_get_u8("eco", 0);
        s_mode = m < 3 ? m : 0;
    }
    return s_mode;
}

const char *energy_setting_text(void)
{
    return s_names[mode()];
}

void energy_setting_next(void)
{
    s_mode = (mode() + 1) % 3;
    settings_set_u8("eco", (uint8_t)s_mode);
}

bool energy_allowed(void)
{
    int m = mode();
    if (m == 2) return false;
    if (m == 1) return true;
    power_t p;
    power_get(&p);
    return !p.usb;
}

bool energy_saving(void)
{
    return s_saving;
}

static bool want_saving(void)
{
    if (!energy_allowed() || !idle_screen_dark()) return false;
    ota_phase_t op = ota_phase(NULL, NULL);
    if (op == OTA_RECEIVING || op == OTA_VERIFYING || op == OTA_REBOOTING || dcota_busy()) return false;
    if (zp_active()) return false; /* the ZProbe uses DialCore's radio */
    net_state_t n;
    net_get_state(&n);
    if (n.ap_mode) return false;   /* Wi-Fi setup: the phone talks to the Dial's AP */
    return true;
}

static void apply(bool on)
{
    s_saving = on;
    if (on) esp_pm_lock_release(s_cpu);
    else esp_pm_lock_acquire(s_cpu);
    esp_wifi_set_ps(on ? WIFI_PS_MAX_MODEM : WIFI_PS_MIN_MODEM);
    dial_touch_set_period(on ? 50 : 10);
    ESP_LOGI(TAG, "%s", on ? "saving (screen dark)" : "full speed");
}

static void task(void *arg)
{
    int core_fail = 0;
    uint32_t core_retry = 0;
    for (;;) {
        bool want = want_saving();
        if (want != s_saving) apply(want);
        /* DialCore: outside the UI, this waits for its answer. An old DialCore
           (no DL_SYS_POWER) answers an error: try again only after a while. */
        uint32_t now = (uint32_t)(xTaskGetTickCount() * portTICK_PERIOD_MS);
        bool core_low = want && !comp_enabled(); /* BLE HID keeps DialCore up */
        if (link_alive() && core_low != link_low_power() && (!core_fail || now - core_retry > 600000 || !core_low)) {
            int r = link_set_low_power(core_low);
            if (r && core_low) {
                core_fail++;
                core_retry = now;
                ESP_LOGW(TAG, "DialCore low power refused (%d)", r);
            } else if (!r) {
                core_fail = 0;
            }
        }
        vTaskDelay(pdMS_TO_TICKS(want ? 1000 : 250));
    }
}

void energy_start(void)
{
    /* 240 MHz while the screen is on (lock held), 80 MHz allowed when dark.
       80 MHz is the floor: below it the APB (UART, LCD SPI) would slow down. */
    esp_pm_config_t pm = {.max_freq_mhz = 240, .min_freq_mhz = 80, .light_sleep_enable = false};
    esp_err_t e = esp_pm_configure(&pm);
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "esp_pm_configure: %s", esp_err_to_name(e));
        return;
    }
    esp_pm_lock_create(ESP_PM_CPU_FREQ_MAX, 0, "ui", &s_cpu);
    esp_pm_lock_acquire(s_cpu);
    xTaskCreate(task, "energy", 3072, NULL, 2, NULL);
}
