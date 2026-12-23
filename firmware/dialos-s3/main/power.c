/* Battery management (see power.h). */
#include "power.h"
#include "bus.h"

#include <string.h>

#include "dial_bsp.h"
#include "dial_ui.h"
#include "esp_log.h"
#include "esp_sleep.h"
#include "esp_pm.h"
#include "driver/rtc_io.h"
#include "driver/gpio.h"
#include "esp_system.h"
#include "esp_rtc_time.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "ui.h"
#include "energy.h"
#include "idle.h"
#include "settings.h"
#include "esp_attr.h"
#include "nvs.h"
#include "link.h"
#include "comp.h"
#include "ha.h"
#include <time.h>

static const char *TAG = "power";

#define USB_MV 4500
#define SLEEP_PCT 5
#define WAKE_CHECK_US (5LL * 60 * 1000000)
#define BATT_MAH 500
/* Sag under load: the cell and its protection measure ~0.5 ohm. Current
 * estimated from what is on: the screen lit (~70 mA plus the backlight) or
 * dark (~20 mA, a few mA in light sleep). */
#define R_MOHM 500

static power_t s_p = {.usb = true, .pct = -1, .minutes_left = -1, .ma = -1};
static int s_hist[31]; /* % at the start of each of the last 30 minutes (-1 = none) */
static int s_vfull = 4150; /* loaded mV of a full cell, learnt when unplugged after a full charge */

/* 24 h of samples, one every 5 min. In RTC memory that survives every reset
 * (crash, brownout, OTA) and the deep sleep; copied to NVS every 30 min, so a
 * battery that ran out (power lost) still leaves the log of how it went. */
#define LOG_MAGIC 0x504C4F47u /* "PLOG" */
RTC_NOINIT_ATTR static power_log_t s_log[POWER_LOG_N];
RTC_NOINIT_ATTR static int s_log_n, s_log_head;
RTC_NOINIT_ATTR static uint32_t s_log_magic;

#define LOG_SAVED 144 /* the last 12 h go to flash (the NVS partition is small) */

static void log_save(void)
{
    static power_log_t lin[LOG_SAVED];
    int n = s_log_n < LOG_SAVED ? s_log_n : LOG_SAVED;
    for (int i = 0; i < n; i++) lin[i] = s_log[(s_log_head - n + i + POWER_LOG_N) % POWER_LOG_N];
    nvs_handle_t h;
    if (nvs_open("plog", NVS_READWRITE, &h) != ESP_OK) return;
    if (n) nvs_set_blob(h, "log", lin, n * sizeof(power_log_t));
    nvs_commit(h);
    nvs_close(h);
}

static void log_restore(void)
{
    if (s_log_magic == LOG_MAGIC && s_log_n >= 0 && s_log_n <= POWER_LOG_N && s_log_head >= 0 &&
        s_log_head < POWER_LOG_N)
        return; /* survived in RTC memory */
    s_log_n = s_log_head = 0;
    s_log_magic = LOG_MAGIC;
    nvs_handle_t h;
    if (nvs_open("plog", NVS_READONLY, &h) != ESP_OK) return;
    size_t a = LOG_SAVED * sizeof(power_log_t);
    if (nvs_get_blob(h, "log", s_log, &a) == ESP_OK && a % sizeof(power_log_t) == 0) {
        s_log_n = (int)(a / sizeof(power_log_t));
        s_log_head = s_log_n % POWER_LOG_N;
        /* the log's clock restarted with the power: the old entries end "now"
           (how long it stayed off is unknown) */
        if (s_log_n) {
            /* relative to the boot: negative minutes, so the gaps between
               entries stay true (only the time it stayed off is unknown) */
            int32_t last = s_log[s_log_n - 1].min, now = (int32_t)power_now_min();
            for (int i = 0; i < s_log_n; i++) s_log[i].min = now - (last - s_log[i].min) - 1;
        }
    }
    nvs_close(h);
}
static int load_ma(void)
{
    if (idle_screen_dark()) return energy_saving() ? 8 : 20;
    return 70 + dial_ui_backlight_shown() * 8 / 10;
}

/* % x 10 from the compensated mV: LiPo at light load, 3.0 V cut-off of the
 * protection; the top point is the learnt "full". */
static int curve10(int mv)
{
    int pts[][2] = {{3300, 0}, {3500, 50}, {3600, 100}, {3680, 200}, {3740, 300}, {3790, 450},
                    {3850, 550}, {3920, 650}, {4000, 770}, {0, 880}, {0, 1000}};
    const int n = sizeof(pts) / sizeof(pts[0]);
    pts[n - 1][0] = s_vfull;
    pts[n - 2][0] = (4000 + s_vfull) / 2;
    if (mv <= pts[0][0]) return 0;
    for (int i = 1; i < n; i++) {
        if (mv <= pts[i][0])
            return pts[i - 1][1] + (mv - pts[i - 1][0]) * (pts[i][1] - pts[i - 1][1]) / (pts[i][0] - pts[i - 1][0]);
    }
    return 1000;
}

static int curve(int mv)
{
    return curve10(mv) / 10;
}

/* Minutes on the RTC timer: it keeps counting through deep sleep and does not
 * jump when SNTP sets the clock (it restarts with the log on a power loss). */
uint32_t power_now_min(void)
{
    return (uint32_t)(esp_rtc_get_time_us() / 60000000ULL);
}

static uint8_t flags_now(void)
{
    uint8_t f = 0;
    if (energy_saving()) f |= POWER_F_SAVING;
    if (energy_sleeping()) f |= POWER_F_SLEEPING;
    if (energy_radio_off()) f |= POWER_F_RADIO_OFF;
    if (link_low_power()) f |= POWER_F_CORE_LOW;
    if (comp_active()) f |= POWER_F_BLE;
    for (int i = 0; i < HA_HOUSES; i++) {
        ha_stats_t st;
        ha_stats(i, &st);
        if (st.conn == HA_ONLINE) f |= POWER_F_HA;
    }
    if (idle_screen_off()) f |= POWER_F_SCREEN_OFF;
    return f;
}

static void log_add(int mv, int pct10, int dark_pct, int sleep_pct, uint8_t flags)
{
    power_log_t *e = &s_log[s_log_head];
    e->min = (int32_t)power_now_min();
    e->mv = (uint16_t)mv;
    e->pct10 = (int16_t)pct10;
    e->dark = (uint8_t)dark_pct;
    e->sleep = (uint8_t)sleep_pct;
    e->flags = flags;
    e->wake = 0;
    s_log_head = (s_log_head + 1) % POWER_LOG_N;
    if (s_log_n < POWER_LOG_N) s_log_n++;
}

int power_log(power_log_t *out, int max)
{
    int n = s_log_n < max ? s_log_n : max;
    for (int i = 0; i < n; i++) out[i] = s_log[(s_log_head - n + i + POWER_LOG_N) % POWER_LOG_N];
    return n;
}

/* Mean current from the charge spent over the last 3 h of the log (at least
 * 30 min of it), on battery only. */
static int mean_ma(void)
{
    if (s_log_n < 2) return -1;
    const power_log_t *last = &s_log[(s_log_head - 1 + POWER_LOG_N) % POWER_LOG_N];
    const power_log_t *first = NULL;
    /* up to 3 h back: one % step is a big share of an hour. Boots (a wake
       from hibernation) are skipped, so the time asleep counts too; USB ends it. */
    for (int k = 2; k <= s_log_n && k <= 37; k++) {
        const power_log_t *e = &s_log[(s_log_head - k + POWER_LOG_N) % POWER_LOG_N];
        if (e->flags & POWER_F_BOOT) continue;
        if (e->pct10 < 0) break; /* USB in between */
        first = e;
    }
    if (!first || last->pct10 < 0 || (last->flags & POWER_F_BOOT)) return -1;
    int mins = last->min - first->min;
    if (mins < 30) return -1;
    int d10 = first->pct10 - last->pct10;
    if (d10 < 0) d10 = 0;
    return d10 * BATT_MAH * 60 / 1000 / mins; /* (d10 / 10) % of BATT_MAH over mins */
}

static void go_to_sleep(void)
{
    ESP_LOGW(TAG, "battery empty: sleeping, checking for USB every 5 min");
    log_save();
    dial_lcd_backlight(0);
    esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_ALL);
    esp_sleep_enable_timer_wakeup(WAKE_CHECK_US);
    esp_deep_sleep_start();
}

void power_hibernate(void)
{
    /* Wake: a knob pulse or a touch (both pull their line low). The RTC
     * domain keeps the pull-ups on while the rest sleeps. */
    /* the touch only if its INT rests high (else it would wake at once) */
    /* only lines resting high: one held low (a knob stopped between detents,
     * the touch INT stuck) would wake it at once, again and again */
    const int pins[] = {DIAL_PIN_KNOB_CW, DIAL_PIN_KNOB_CCW, DIAL_PIN_TP_INT};
    bool arm[3] = {gpio_get_level(DIAL_PIN_KNOB_CW), gpio_get_level(DIAL_PIN_KNOB_CCW),
                   dial_input_touch_wakes() && gpio_get_level(DIAL_PIN_TP_INT)};
    if (!arm[0] && !arm[1] && !arm[2]) arm[0] = arm[1] = true; /* nothing high: as before, never unwakeable */
    uint64_t mask = 0;
    for (int i = 0; i < 3; i++) {
        if (!arm[i]) continue;
        mask |= 1ULL << pins[i];
        rtc_gpio_init(pins[i]);
        rtc_gpio_set_direction(pins[i], RTC_GPIO_MODE_INPUT_ONLY);
        rtc_gpio_pulldown_dis(pins[i]);
        rtc_gpio_pullup_en(pins[i]);
    }
    dial_lcd_backlight(0);
    dial_lcd_sleep(true);
    ESP_LOGW(TAG, "hibernating: the knob or a touch wakes it");
    /* No automatic light sleep from here on: each one arms a timer wakeup,
     * and a timer left armed woke the hibernation a minute later, all night
     * (0.34.0 log: a boot every ~21 min). */
    esp_pm_config_t pm = {.max_freq_mhz = 160, .min_freq_mhz = 160, .light_sleep_enable = false};
    esp_pm_configure(&pm);
    vTaskDelay(pdMS_TO_TICKS(50));
    esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_ALL);
    esp_sleep_pd_config(ESP_PD_DOMAIN_RTC_PERIPH, ESP_PD_OPTION_ON);
    esp_sleep_enable_ext1_wakeup_io(mask, ESP_EXT1_WAKEUP_ANY_LOW);
    esp_deep_sleep_start();
}

void power_boot_check(void)
{
    if (esp_reset_reason() != ESP_RST_DEEPSLEEP) return;
    if (!(esp_sleep_get_wakeup_causes() & BIT(ESP_SLEEP_WAKEUP_TIMER))) return; /* hibernation: the user woke it */
    int mv = dial_power_rail_mv();
    if (mv > 0 && mv < USB_MV && curve(mv) <= SLEEP_PCT + 2) go_to_sleep(); /* still no charger */
}

static void toast(const char *t, uint8_t h)
{
    bus_post_text(BUS_POWER, BUS_POWER_WARN, h, t); /* ui_shell shows it */
}

static void task(void *arg)
{
    int ema = -1, usb_n = 0, bat_n = 0, warned = 100;
    bool known = false; /* source not decided yet (s_p.usb starts as a guess) */
    int64_t minute_t = 0, usb_since = 0, unplug_t = 0, log_t = 0, empty_t = 0, last_t = 0;
    int64_t dark_us = 0, sleep_us = 0, secs_us = 0;
    int saves = 0;
    /* a boot: its reason and the rail as read now (a brownout shows up here) */
    log_add(dial_power_rail_mv(), -1, (int)esp_reset_reason(), 0, POWER_F_BOOT);
    if (esp_reset_reason() == ESP_RST_DEEPSLEEP) { /* what woke it from hibernation */
        uint32_t c = esp_sleep_get_wakeup_causes();
        uint64_t pins = (c & BIT(ESP_SLEEP_WAKEUP_EXT1)) ? esp_sleep_get_ext1_wakeup_status() : 0;
        s_log[(s_log_head - 1 + POWER_LOG_N) % POWER_LOG_N].wake =
            (c & BIT(ESP_SLEEP_WAKEUP_TIMER))                                              ? POWER_W_TIMER
            : pins & ((1ULL << DIAL_PIN_KNOB_CW) | (1ULL << DIAL_PIN_KNOB_CCW)) ? POWER_W_KNOB
            : pins & (1ULL << DIAL_PIN_TP_INT)                                  ? POWER_W_TOUCH
                                                                                : POWER_W_OTHER;
    }
    log_save();
    uint8_t vf = settings_get_u8("vfull", 75);
    if (vf <= 100) s_vfull = 4000 + vf * 2;
    for (int i = 0; i < 31; i++) s_hist[i] = -1;
    for (;;) {
        int raw = dial_power_rail_mv();
        int64_t now = esp_timer_get_time();
        if (raw > 0) {
            /* Debounced source: two samples in a row. */
            if (raw > USB_MV) usb_n++, bat_n = 0;
            else bat_n++, usb_n = 0;
            bool usb = s_p.usb;
            if (usb_n >= 2) usb = true;
            if (bat_n >= 2) usb = false;
            if (!known && (usb_n >= 2 || bat_n >= 2)) {
                known = true;
                if (usb) usb_since = now; /* booted on USB: a charge window starts now */
            } else if (known && usb != s_p.usb) {
                ESP_LOGI(TAG, "%s", usb ? "USB" : "battery");
                ema = -1;
                warned = 100;
                for (int i = 0; i < 31; i++) s_hist[i] = -1;
                if (usb) {
                    dial_haptic_play(DIAL_HAPTIC_SOFT);
                    usb_since = now;
                }
                /* unplugged after 3 h or more on USB: the cell is full */
                unplug_t = !usb && usb_since && now - usb_since > 3LL * 3600 * 1000000 ? now : 0;
            }
            s_p.usb = usb;
            if (usb) {
                s_p.mv = raw;
                s_p.pct = -1;
                s_p.minutes_left = -1;
                s_p.ma = -1;
                s_p.low = false;
            } else {
                int comp = raw + load_ma() * R_MOHM / 1000;
                ema = ema < 0 ? comp * 16 : ema + comp - ema / 16;
                s_p.mv = ema / 16;
                if (unplug_t && now - unplug_t > 20000000) {
                    /* 20 s after unplugging a full cell: that reading is "100 %" */
                    unplug_t = 0;
                    int v = s_p.mv < 4060 ? 4060 : s_p.mv > 4200 ? 4200 : s_p.mv;
                    s_vfull = v;
                    settings_set_u8("vfull", (uint8_t)((v - 4000) / 2));
                    s_p.pct = -1;
                    ESP_LOGI(TAG, "full cell reads %d mV", v);
                }
                int pct = curve(s_p.mv);
                if (s_p.pct < 0 || pct < s_p.pct || pct >= s_p.pct + 3) s_p.pct = pct;
                if (s_p.pct <= 20) s_p.low = true;
                if (s_p.pct >= 30) s_p.low = false;

                if (now - minute_t >= 60000000) {
                    minute_t = now;
                    memmove(&s_hist[1], &s_hist[0], 30 * sizeof(int));
                    s_hist[0] = s_p.pct;
                    int ma = mean_ma();
                    s_p.ma = ma;
                    if (ma > 0) {
                        s_p.minutes_left = s_p.pct * BATT_MAH * 60 / 100 / ma; /* from the measured current */
                    } else {
                        int old = -1, mins = 0;
                        for (int i = 30; i >= 10 && old < 0; i--) {
                            if (s_hist[i] >= 0) old = s_hist[i], mins = i;
                        }
                        s_p.minutes_left = old > s_p.pct ? s_p.pct * mins / (old - s_p.pct) : -1;
                    }
                }

                if (s_p.pct <= 20 && warned > 20) {
                    warned = 20;
                    toast("Bateria em 20%: brilho e tela economizando", DIAL_HAPTIC_BUZZ);
                } else if (s_p.pct <= 10 && warned > 10) {
                    warned = 10;
                    toast("Bateria em 10%: ligue no USB", DIAL_HAPTIC_BUZZ);
                }
                /* empty for 30 s of real time (the sampling period varies) */
                if (s_p.pct > SLEEP_PCT) empty_t = 0;
                else if (!empty_t) {
                    empty_t = now;
                    toast("Bateria acabando: desligando", DIAL_HAPTIC_BUZZ);
                } else if (now - empty_t >= 30000000) go_to_sleep();
            }
            dial_ui_set_backlight_cap(s_p.low ? 50 : 100);
        }
        /* the log: every 5 min, with how much of it the screen was dark */
        bool dark = idle_screen_dark();
        int step = dark ? 5 : 1; /* dark: every 5 s, the chip sleeps in between */
        int64_t dt = last_t ? now - last_t : 0; /* real time since the last pass */
        last_t = now;
        secs_us += dt;
        if (dark) dark_us += dt;
        if (dark && energy_sleeping()) sleep_us += dt; /* really in light sleep, not just dark */
        if (!log_t) log_t = now;
        if (now - log_t >= 300000000LL) {
            log_t = now;
            log_add(s_p.mv, s_p.usb ? -1 : curve10(s_p.mv), secs_us ? (int)(dark_us * 100 / secs_us) : 0,
                    secs_us ? (int)(sleep_us * 100 / secs_us) : 0, flags_now());
            secs_us = dark_us = sleep_us = 0;
            if (++saves % 6 == 0) log_save(); /* every 30 min to flash */
        }
        vTaskDelay(pdMS_TO_TICKS(step * 1000));
    }
}

void power_start(void)
{
    log_restore();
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
