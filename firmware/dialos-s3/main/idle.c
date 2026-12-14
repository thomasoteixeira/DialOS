/* Idle policy and the always-on clock (see idle.h). */
#include "idle.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

#include "dial_bsp.h"
#include "esp_timer.h"
#include "ha.h"
#include "net.h"
#include "settings.h"
#include "ui.h"

typedef enum { ST_ACTIVE, ST_DIM, ST_CLOCK, ST_OFF } state_t;

static const int s_dim_opts[] = {15, 30, 60, 120, 300, 0};     /* seconds, 0 = never */
static const int s_off_opts[] = {60, 120, 300, 600, 1800, 0};  /* seconds since the last input */
static const char *const s_clock_names[] = {"sempre", "só no USB", "não"};
#define N_DIM (sizeof(s_dim_opts) / sizeof(s_dim_opts[0]))
#define N_OFF (sizeof(s_off_opts) / sizeof(s_off_opts[0]))

static state_t s_state = ST_ACTIVE;
static lv_timer_t *s_timer;
static bool s_keep, s_low_batt, s_wake;
static int64_t s_batt_t;
static bool s_usb = true;
static int s_batt = 100;

/* clock layer */
static lv_obj_t *s_clock, *s_time, *s_date, *s_status, *s_alarm[HA_HOUSES];
static char s_last_time[16];

/* ------------------------------------------------------------ settings */

static int dim_idx(void)
{
    uint8_t i = settings_get_u8("dim", 1); /* 30 s */
    return i < N_DIM ? i : 1;
}

static int off_idx(void)
{
    uint8_t i = settings_get_u8("off", 1); /* 2 min */
    return i < N_OFF ? i : 1;
}

static int clock_mode(void)
{
    uint8_t m = settings_get_u8("aod", 0); /* sempre */
    return m < 3 ? m : 0;
}

int idle_clock_brightness(void)
{
    uint8_t b = settings_get_u8("aodb", 6);
    return b < 1 ? 1 : b > 20 ? 20 : b;
}

void idle_set_clock_brightness(int pct)
{
    settings_set_u8("aodb", (uint8_t)pct);
    if (s_state == ST_CLOCK) dial_ui_set_backlight_override(pct, false);
}

static const char *secs_text(int s)
{
    static char b[16];
    if (!s) return "nunca";
    if (s < 60) snprintf(b, sizeof(b), "%d s", s);
    else snprintf(b, sizeof(b), "%d min", s / 60);
    return b;
}

const char *idle_setting_text(int which)
{
    switch (which) {
    case IDLE_SET_DIM: return secs_text(s_dim_opts[dim_idx()]);
    case IDLE_SET_OFF: return secs_text(s_off_opts[off_idx()]);
    default: return s_clock_names[clock_mode()];
    }
}

void idle_setting_next(int which)
{
    switch (which) {
    case IDLE_SET_DIM: settings_set_u8("dim", (uint8_t)((dim_idx() + 1) % N_DIM)); break;
    case IDLE_SET_OFF: settings_set_u8("off", (uint8_t)((off_idx() + 1) % N_OFF)); break;
    default: settings_set_u8("aod", (uint8_t)((clock_mode() + 1) % 3)); break;
    }
}

void idle_keep_awake(bool on)
{
    s_keep = on;
}

/* ------------------------------------------------------------ clock screen */

static lv_obj_t *small(lv_obj_t *p, const lv_font_t *f, lv_color_t c)
{
    lv_obj_t *l = ui_label(p, f, c, "");
    lv_obj_set_width(l, 280);
    lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_DOTS);
    return l;
}

static void clock_build(void)
{
    /* On the system layer: covers apps, toasts and the OTA ring alike. */
    s_clock = lv_obj_create(lv_layer_sys());
    lv_obj_remove_style_all(s_clock);
    lv_obj_set_size(s_clock, DIAL_LCD_W, DIAL_LCD_H);
    lv_obj_set_style_bg_color(s_clock, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(s_clock, LV_OPA_COVER, 0);
    lv_obj_set_hidden(s_clock, true);

    s_status = small(s_clock, &dial_font_20, DIAL_COLOR_MUTED);
    lv_obj_align(s_status, LV_ALIGN_CENTER, 0, -92);
    s_time = ui_label(s_clock, &dial_font_56, lv_color_white(), "");
    lv_obj_align(s_time, LV_ALIGN_CENTER, 0, -22);
    s_date = small(s_clock, &dial_font_20, DIAL_COLOR_MUTED);
    lv_obj_align(s_date, LV_ALIGN_CENTER, 0, 30);
    for (int i = 0; i < HA_HOUSES; i++) {
        s_alarm[i] = small(s_clock, &dial_font_16, DIAL_COLOR_MUTED);
        lv_obj_set_width(s_alarm[i], 250);
        lv_obj_align(s_alarm[i], LV_ALIGN_CENTER, 0, 76 + i * 24);
    }
}

static void set_if_changed(lv_obj_t *l, const char *t)
{
    if (strcmp(lv_label_get_text(l), t)) lv_label_set_text(l, t);
}

static const char *alarm_word(const char *s)
{
    static const char *const map[][2] = {
        {"disarmed", "desarmado"},       {"armed_away", "armado fora"},     {"armed_home", "armado casa"},
        {"armed_night", "armado noite"}, {"armed_vacation", "armado férias"}, {"armed_custom_bypass", "armado"},
        {"arming", "armando"},           {"pending", "aguardando"},         {"triggered", "DISPARADO"},
        {"unavailable", "indisponível"},
    };
    for (size_t i = 0; i < sizeof(map) / sizeof(map[0]); i++) {
        if (!strcmp(s, map[i][0])) return map[i][1];
    }
    return s;
}

static void clock_update(void)
{
    static const char *const wd[] = {"dom", "seg", "ter", "qua", "qui", "sex", "sáb"};
    static const char *const mo[] = {"jan", "fev", "mar", "abr", "mai", "jun",
                                     "jul", "ago", "set", "out", "nov", "dez"};
    char b[64];
    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    bool valid = tm.tm_year >= 124;
    char t[16];
    if (valid) snprintf(t, sizeof(t), "%02d:%02d", tm.tm_hour, tm.tm_min);
    else snprintf(t, sizeof(t), "--:--");
    if (strcmp(t, s_last_time)) {
        memcpy(s_last_time, t, sizeof(t));
        lv_label_set_text(s_time, t);
    }
    if (valid) snprintf(b, sizeof(b), "%s, %d de %s", wd[tm.tm_wday], tm.tm_mday, mo[tm.tm_mon]);
    else b[0] = 0;
    set_if_changed(s_date, b);

    net_state_t n;
    net_get_state(&n);
    const char *bat = s_usb ? LV_SYMBOL_CHARGE : s_batt > 80 ? LV_SYMBOL_BATTERY_FULL
                                               : s_batt > 55 ? LV_SYMBOL_BATTERY_3
                                               : s_batt > 30 ? LV_SYMBOL_BATTERY_2
                                               : s_batt > 10 ? LV_SYMBOL_BATTERY_1
                                                             : LV_SYMBOL_BATTERY_EMPTY;
    if (s_usb) snprintf(b, sizeof(b), "%s   %s", n.connected ? LV_SYMBOL_WIFI : "", bat);
    else snprintf(b, sizeof(b), "%s   %s %d%%", n.connected ? LV_SYMBOL_WIFI : "", bat, s_batt);
    set_if_changed(s_status, b);
    lv_obj_set_style_text_color(s_status, !s_usb && s_batt <= 20 ? DIAL_COLOR_BAD : DIAL_COLOR_MUTED, 0);

    /* The alarm of each house, if the panel lists one: the thing worth a glance. */
    static ha_entity_t e[HA_MAX_ENT];
    for (int h = 0; h < HA_HOUSES; h++) {
        b[0] = 0;
        bool alert = false;
        if (ha_status(h, NULL, 0) == HA_ONLINE) {
            int cnt = ha_entities(h, e, HA_MAX_ENT);
            for (int i = 0; i < cnt; i++) {
                if (strncmp(e[i].id, "alarm_control_panel.", 20) || !e[i].state[0]) continue;
                snprintf(b, sizeof(b), "%s %s: %s", DIAL_SYM_SHIELD, h ? "São Paulo" : "Araruama",
                         alarm_word(e[i].state));
                alert = !strcmp(e[i].state, "triggered");
                break;
            }
        }
        set_if_changed(s_alarm[h], b);
        lv_obj_set_style_text_color(s_alarm[h], alert ? DIAL_COLOR_BAD : DIAL_COLOR_MUTED, 0);
    }
}

/* ------------------------------------------------------------ policy */

static void wake_cb(void)
{
    s_wake = true;
    if (s_timer) lv_timer_ready(s_timer);
}

static void enter(state_t st)
{
    if (st == s_state) return;
    state_t was = s_state;
    s_state = st;
    lv_obj_set_hidden(s_clock, st != ST_CLOCK);
    switch (st) {
    case ST_ACTIVE:
        dial_ui_disarm_wake_gate();
        dial_ui_set_backlight_override(-1, was == ST_DIM); /* from dark: instant */
        break;
    case ST_DIM: {
        int b = dial_ui_brightness() / 4;
        dial_ui_set_backlight_override(b < 3 ? 3 : b, true);
        dial_ui_arm_wake_gate(wake_cb);
        break;
    }
    case ST_CLOCK:
        s_last_time[0] = 0;
        clock_update();
        dial_ui_set_backlight_override(idle_clock_brightness(), true);
        dial_ui_arm_wake_gate(wake_cb);
        break;
    case ST_OFF:
        dial_ui_set_backlight_override(0, true);
        dial_ui_arm_wake_gate(wake_cb);
        break;
    }
}

static bool clock_allowed(void)
{
    int m = clock_mode();
    if (m == 2) return false;
    if (m == 1 && !s_usb) return false;
    return !s_low_batt;
}

static void tick(lv_timer_t *t)
{
    int64_t now = esp_timer_get_time();
    if (now - s_batt_t > 5000000 || !s_batt_t) {
        s_batt_t = now;
        s_usb = dial_power_on_usb();
        s_batt = dial_power_battery_pct();
        if (s_usb || s_batt >= 30) s_low_batt = false;
        else if (s_batt <= 20) s_low_batt = true;
    }

    int64_t idle_s = (now - dial_ui_last_input_us()) / 1000000;
    int dim = s_dim_opts[dim_idx()], off = s_off_opts[off_idx()];
    state_t want = ST_ACTIVE;
    if (s_wake) {
        s_wake = false; /* the input that woke us also reset the idle time */
    } else if (s_keep || ui_shell_busy()) {
        want = ST_ACTIVE;
    } else if (off && idle_s >= off) {
        want = clock_allowed() ? ST_CLOCK : ST_OFF;
    } else if (dim && idle_s >= dim) {
        want = ST_DIM;
    }
    enter(want);
    if (s_state == ST_CLOCK) clock_update();
}

void idle_start(void)
{
    clock_build();
    s_timer = lv_timer_create(tick, 250, NULL);
}
