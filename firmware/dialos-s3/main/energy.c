/* Energy management (energy.h). */
#include "energy.h"

#include "comp.h"
#include "dcota.h"
#include "dial_bsp.h"
#include "dial_ui.h"
#include "esp_log.h"
#include "esp_pm.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "idle.h"
#include "link.h"
#include "net.h"
#include "power.h"
#include "settings.h"
#include "timer.h"
#include "zp.h"

static const char *TAG = "energy";
static const char *const s_names[] = {"na bateria", "sempre", "nunca"};
static const int s_hib_old[] = {900, 1800, 3600, 7200, 0}; /* before 0.34.3 (key hib) */
static const int s_hib_opts[] = {300, 600, 900, 1800, 3600, 7200, 0}; /* s with the screen off; 0 = never */
static const char *const s_hib_names[] = {"5 min", "10 min", "15 min", "30 min", "1 h", "2 h", "nunca"};
#define N_HIB (sizeof(s_hib_opts) / sizeof(s_hib_opts[0]))
#define RADIO_OFF_AFTER_US (60LL * 1000000) /* screen off this long: Wi-Fi off */

static esp_pm_lock_handle_t s_cpu;
static volatile bool s_saving, s_sleeping;
static int s_mode = -1;
static int s_max_mhz;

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

static int hib_idx(void)
{
    return settings_opt("hib2", "hib", s_hib_old, 5, 1, s_hib_opts, N_HIB, 3); /* 30 min */
}

const char *energy_hibernate_text(void)
{
    return s_hib_names[hib_idx()];
}

void energy_hibernate_next(void)
{
    settings_set_u8("hib2", (uint8_t)((hib_idx() + 1) % N_HIB));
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

bool energy_sleeping(void)
{
    return s_sleeping;
}

static volatile bool s_radio_off;

bool energy_radio_off(void)
{
    return s_radio_off;
}

static portMUX_TYPE s_hold_mux = portMUX_INITIALIZER_UNLOCKED;
static volatile unsigned s_holds;

void energy_hold(unsigned what, bool on)
{
    portENTER_CRITICAL(&s_hold_mux);
    s_holds = on ? s_holds | what : s_holds & ~what;
    portEXIT_CRITICAL(&s_hold_mux);
}

/* Something that must not be cut: an update, the ZProbe, the Wi-Fi setup,
 * an app being installed. */
static bool busy(void)
{
    if (s_holds) return true;
    ota_phase_t op = ota_phase(NULL, NULL);
    if (op == OTA_RECEIVING || op == OTA_VERIFYING || op == OTA_REBOOTING || dcota_busy()) return true;
    if (zp_active()) return true; /* the ZProbe uses DialCore's radio and the Wi-Fi */
    net_state_t n;
    net_get_state(&n);
    return n.ap_mode; /* Wi-Fi setup: the phone talks to the Dial's AP */
}

static void pm_apply(int max_mhz, bool light_sleep)
{
    /* 80 MHz is the floor: below it the APB (UART, LCD SPI) would slow down.
     * At 240 (screen lit) no scaling at all: dropping to 80 between frames
     * made the ring animations stutter on battery. */
    esp_pm_config_t pm = {.max_freq_mhz = max_mhz, .min_freq_mhz = max_mhz >= 240 ? 240 : 80,
                          .light_sleep_enable = light_sleep};
    esp_err_t e = esp_pm_configure(&pm);
    if (e != ESP_OK) ESP_LOGE(TAG, "esp_pm_configure: %s", esp_err_to_name(e));
}

static void set_saving(bool on)
{
    s_saving = on;
    if (on) esp_pm_lock_release(s_cpu);
    else esp_pm_lock_acquire(s_cpu);
    esp_wifi_set_ps(on ? WIFI_PS_MAX_MODEM : WIFI_PS_MIN_MODEM);
    dial_touch_set_period(on ? 50 : 10);
    ESP_LOGI(TAG, "%s", on ? "saving (screen dark)" : "full speed");
}

/* Light sleep: DialCore told first (it wakes us with bursts), then the inputs
 * become wake sources and the PM may sleep. Back: the other way round. */
static bool set_sleeping(bool on, bool core_low)
{
    if (on) {
        int r = link_set_power(core_low, true);
        if (r != 0 && r != -16) return false;
        dial_input_set_sleep(true);
        pm_apply(s_max_mhz, true);
    } else {
        pm_apply(s_max_mhz, false);
        dial_input_set_sleep(false);
        link_set_power(core_low, false);
    }
    s_sleeping = on;
    ESP_LOGI(TAG, "light sleep %s", on ? "on" : "off");
    return true;
}

static void task(void *arg)
{
    int core_fail = 0;
    int64_t core_retry = 0, core_wait = 0, off_since = 0;
    bool radio_off = false;
    for (;;) {
        int64_t now = esp_timer_get_time();
        power_t p;
        power_get(&p);

        /* CPU: 240 MHz on USB or with the screen lit (smooth animations),
           160 MHz scaling down to 80 on battery with the screen dark */
        int max = p.usb || !idle_screen_dark() ? 240 : 160;
        if (max != s_max_mhz) {
            s_max_mhz = max;
            pm_apply(max, s_sleeping);
        }

        bool allowed = energy_allowed();
        bool b = busy();
        bool want_saving = allowed && idle_screen_dark() && !b;
        if (want_saving != s_saving) set_saving(want_saving);

        bool off = idle_screen_off();
        if (!off) off_since = 0;
        else if (!off_since) off_since = now;
        int64_t off_for = off_since ? now - off_since : 0;

        /* DialCore: low power whenever its radio is not in use (the screen
         * may be on). An old DialCore refuses: retry only after a while. */
        /* DialCore 0.31.2+ keeps Bluetooth (the phone) while low; an older
           one refuses with -16 while HID is on and stays normal */
        bool core_low = !b;
        bool want_sleep = want_saving && off && link_sleep_ok();
        if (want_sleep != s_sleeping) {
            set_sleeping(want_sleep, core_low);
        } else if (link_alive() && (core_low != link_low_power() || !link_power_known()) &&
                   (!core_fail || now - core_retry > core_wait || !core_low)) {
            int r = link_set_power(core_low, s_sleeping);
            if (r && core_low) {
                core_fail++;
                core_retry = now;
                /* busy (radio, HID) or no answer: soon; refused by an old DialCore: rarely */
                core_wait = r == -16 || r == -110 ? 30000000LL : 600000000LL;
                ESP_LOGW(TAG, "DialCore low power refused (%d)", r);
            } else if (!r) {
                core_fail = 0;
            }
        }

        /* Wi-Fi off a minute after the screen went off, on battery; back as soon
         * as the screen lights (Home Assistant connects when its app opens). */
        bool want_radio_off = !p.usb && allowed && off && off_for > RADIO_OFF_AFTER_US && !b;
        if (want_radio_off != radio_off) {
            radio_off = want_radio_off;
            s_radio_off = radio_off;
            net_radio(!radio_off);
        }

        /* Hibernate: screen off long enough on battery, nothing going on. */
        int hib = s_hib_opts[hib_idx()];
        /* A timer lives in RAM: deep sleep would lose it and its alarm. */
        if (hib && !p.usb && allowed && off && off_for > (int64_t)hib * 1000000 && !b && !tmr_active()) {
            ESP_LOGW(TAG, "hibernating after %d min with the screen off", hib / 60);
            power_hibernate();
        }

        vTaskDelay(pdMS_TO_TICKS(s_saving ? 1000 : 250));
    }
}

void energy_start(void)
{
    power_t p;
    power_get(&p);
    s_max_mhz = p.usb ? 240 : 160;
    pm_apply(s_max_mhz, false);
    esp_pm_lock_create(ESP_PM_CPU_FREQ_MAX, 0, "ui", &s_cpu);
    esp_pm_lock_acquire(s_cpu);
    xTaskCreate(task, "energy", 3072, NULL, 2, NULL);
}
