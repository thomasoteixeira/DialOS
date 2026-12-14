/* Battery management (see power.h). */
#include "power.h"
#include "bus.h"

#include <string.h>

#include "dial_bsp.h"
#include "dial_ui.h"
#include "esp_log.h"
#include "esp_sleep.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "ui.h"

static const char *TAG = "power";

#define USB_MV 4500
#define SAG_MV_PER_PCT 1 /* backlight 100 % ≈ 100 mV of sag (to calibrate with the battery in) */
#define SLEEP_PCT 5
#define WAKE_CHECK_US (5LL * 60 * 1000000)

static power_t s_p = {.usb = true, .pct = -1, .minutes_left = -1};
static int s_hist[31]; /* % at the start of each of the last 30 minutes (-1 = none) */

static int curve(int mv)
{
    /* LiPo at light load, 3.0 V cut-off of the protection, 4.2 V full. */
    static const int pts[][2] = {{3300, 0}, {3500, 5}, {3600, 10}, {3680, 20}, {3740, 30}, {3790, 45},
                                 {3850, 55}, {3920, 65}, {4000, 77}, {4080, 88}, {4200, 100}};
    const int n = sizeof(pts) / sizeof(pts[0]);
    if (mv <= pts[0][0]) return 0;
    for (int i = 1; i < n; i++) {
        if (mv <= pts[i][0])
            return pts[i - 1][1] + (mv - pts[i - 1][0]) * (pts[i][1] - pts[i - 1][1]) / (pts[i][0] - pts[i - 1][0]);
    }
    return 100;
}

static void go_to_sleep(void)
{
    ESP_LOGW(TAG, "battery empty: sleeping, checking for USB every 5 min");
    dial_lcd_backlight(0);
    esp_sleep_enable_timer_wakeup(WAKE_CHECK_US);
    esp_deep_sleep_start();
}

void power_boot_check(void)
{
    if (esp_reset_reason() != ESP_RST_DEEPSLEEP) return;
    int mv = dial_power_rail_mv();
    if (mv > 0 && mv < USB_MV && curve(mv) <= SLEEP_PCT + 2) go_to_sleep(); /* still no charger */
}

static void toast(const char *t, uint8_t h)
{
    bus_post_text(BUS_POWER, BUS_POWER_WARN, h, t); /* ui_shell shows it */
}

static void task(void *arg)
{
    int ema = -1, usb_n = 0, bat_n = 0, empty_s = 0, warned = 100;
    int64_t minute_t = 0;
    for (int i = 0; i < 31; i++) s_hist[i] = -1;
    for (;;) {
        int raw = dial_power_rail_mv();
        if (raw > 0) {
            /* Debounced source: two samples in a row. */
            if (raw > USB_MV) usb_n++, bat_n = 0;
            else bat_n++, usb_n = 0;
            bool usb = s_p.usb;
            if (usb_n >= 2) usb = true;
            if (bat_n >= 2) usb = false;
            if (usb != s_p.usb) {
                ESP_LOGI(TAG, "%s", usb ? "USB" : "battery");
                ema = -1;
                warned = 100;
                for (int i = 0; i < 31; i++) s_hist[i] = -1;
                if (usb) dial_haptic_play(DIAL_HAPTIC_SOFT);
            }
            s_p.usb = usb;
            if (usb) {
                s_p.mv = raw;
                s_p.pct = -1;
                s_p.minutes_left = -1;
                s_p.low = false;
            } else {
                int comp = raw + dial_ui_backlight_shown() * SAG_MV_PER_PCT;
                ema = ema < 0 ? comp * 16 : ema + comp - ema / 16;
                s_p.mv = ema / 16;
                int pct = curve(s_p.mv);
                if (s_p.pct < 0 || pct < s_p.pct || pct >= s_p.pct + 3) s_p.pct = pct;
                if (s_p.pct <= 20) s_p.low = true;
                if (s_p.pct >= 30) s_p.low = false;

                int64_t now = esp_timer_get_time();
                if (now - minute_t >= 60000000) {
                    minute_t = now;
                    memmove(&s_hist[1], &s_hist[0], 30 * sizeof(int));
                    s_hist[0] = s_p.pct;
                    int old = -1, mins = 0;
                    for (int i = 30; i >= 10 && old < 0; i--) {
                        if (s_hist[i] >= 0) old = s_hist[i], mins = i;
                    }
                    s_p.minutes_left = old > s_p.pct ? s_p.pct * mins / (old - s_p.pct) : -1;
                }

                if (s_p.pct <= 20 && warned > 20) {
                    warned = 20;
                    toast("Bateria em 20%: brilho e tela economizando", DIAL_HAPTIC_BUZZ);
                } else if (s_p.pct <= 10 && warned > 10) {
                    warned = 10;
                    toast("Bateria em 10%: ligue no USB", DIAL_HAPTIC_BUZZ);
                }
                empty_s = s_p.pct <= SLEEP_PCT ? empty_s + 1 : 0;
                if (empty_s == 25) toast("Bateria acabando: desligando", DIAL_HAPTIC_BUZZ);
                if (empty_s >= 30) go_to_sleep();
            }
            dial_ui_set_backlight_cap(s_p.low ? 50 : 100);
        }
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}

void power_start(void)
{
    xTaskCreate(task, "power", 3072, NULL, 2, NULL);
}

void power_get(power_t *out)
{
    *out = s_p;
}

const char *power_icon(const power_t *p)
{
    if (p->usb) return LV_SYMBOL_CHARGE;
    return p->pct > 80 ? LV_SYMBOL_BATTERY_FULL : p->pct > 55 ? LV_SYMBOL_BATTERY_3
         : p->pct > 30 ? LV_SYMBOL_BATTERY_2   : p->pct > 10 ? LV_SYMBOL_BATTERY_1
                                                : LV_SYMBOL_BATTERY_EMPTY;
}
