/* Idle policy and the always-on clock (see idle.h). */
#include "idle.h"
#include "power.h"
#include "energy.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

#include "dial_bsp.h"
#include "esp_timer.h"
#include "net.h"
#include "settings.h"
#include "ui.h"

typedef enum { ST_ACTIVE, ST_DIM, ST_CLOCK, ST_OFF } state_t;

/* before 0.34.3 (keys dim / off / aodt): read once to carry the choice over */
static const int s_dim_old[] = {15, 30, 60, 120, 300, 0};
static const int s_off_old[] = {60, 120, 300, 600, 1800, 0};
static const int s_cbatt_old[] = {60, 180, 300, 600, 1800, 0};
static const int s_dim_opts[] = {5, 10, 15, 30, 60, 120, 300, 0};      /* seconds, 0 = never */
static const int s_off_opts[] = {15, 30, 60, 120, 300, 600, 1800, 0}; /* seconds since the last input */
static const char *const s_clock_names[] = {"sempre", "só no USB", "não"};
static const char *const s_unlock_names[] = {"leve", "médio", "firme"};
static const int s_cbatt_opts[] = {15, 30, 60, 180, 300, 600, 1800, 0}; /* clock on battery, s; 0 = all the time */
#define N_OLD(a) (int)(sizeof(a) / sizeof(a[0]))
#define N_CBATT (sizeof(s_cbatt_opts) / sizeof(s_cbatt_opts[0]))
#define PEEK_US 15000000 /* from off, a touch shows the clock this long */
#define N_DIM (sizeof(s_dim_opts) / sizeof(s_dim_opts[0]))
#define N_OFF (sizeof(s_off_opts) / sizeof(s_off_opts[0]))

static state_t s_state = ST_ACTIVE;
static lv_timer_t *s_timer;
static bool s_keep, s_low_batt, s_wake;
static volatile bool s_cover_req; /* idle_cover(), from the touch task */
static bool s_covered;
static int64_t s_cover_t;
static int64_t s_active_since; /* last unlock: counts as input */
/* unlock attempt */
static bool s_attempt, s_touching, s_unlock_anim;
static int s_prog, s_touch_from, s_last_quarter; /* progress 0..1000 */
static int64_t s_knob_t, s_touch_t0;
static int64_t s_batt_t, s_peek_until;
static bool s_usb = true;
static int s_batt = 100;

/* clock layer */
static lv_obj_t *s_clock, *s_time, *s_date, *s_status, *s_ring;
static char s_last_time[16];

/* ------------------------------------------------------------ settings */

static int dim_idx(void)
{
    return settings_opt("dim2", "dim", s_dim_old, N_OLD(s_dim_old), 1, s_dim_opts, N_DIM, 3); /* 30 s */
}

static int off_idx(void)
{
    return settings_opt("off2", "off", s_off_old, N_OLD(s_off_old), 1, s_off_opts, N_OFF, 3); /* 2 min */
}

static int clock_mode(void)
{
    uint8_t m = settings_get_u8("aod", 0); /* sempre */
    return m < 3 ? m : 0;
}

static int cbatt_idx(void)
{
    return settings_opt("aodt2", "aodt", s_cbatt_old, N_OLD(s_cbatt_old), 2, s_cbatt_opts, N_CBATT, 4); /* 5 min */
}

static int unlock_level(void)
{
    uint8_t l = settings_get_u8("unlk", 1); /* médio */
    return l < 3 ? l : 1;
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
    case IDLE_SET_UNLOCK: return s_unlock_names[unlock_level()];
    case IDLE_SET_CLOCK_BATT: return s_cbatt_opts[cbatt_idx()] ? secs_text(s_cbatt_opts[cbatt_idx()]) : "sempre";
    default: return s_clock_names[clock_mode()];
    }
}

void idle_setting_next(int which)
{
    switch (which) {
    case IDLE_SET_DIM: settings_set_u8("dim2", (uint8_t)((dim_idx() + 1) % N_DIM)); break;
    case IDLE_SET_OFF: settings_set_u8("off2", (uint8_t)((off_idx() + 1) % N_OFF)); break;
    case IDLE_SET_UNLOCK: settings_set_u8("unlk", (uint8_t)((unlock_level() + 1) % 3)); break;
    case IDLE_SET_CLOCK_BATT: settings_set_u8("aodt2", (uint8_t)((cbatt_idx() + 1) % N_CBATT)); break;
    default: settings_set_u8("aod", (uint8_t)((clock_mode() + 1) % 3)); break;
    }
}

bool idle_screen_dark(void)
{
    return s_state == ST_CLOCK || s_state == ST_OFF;
}

bool idle_screen_off(void)
{
    return s_state == ST_OFF && !s_attempt && dial_ui_backlight_shown() == 0;
}

void idle_keep_awake(bool on)
{
    s_keep = on;
}

void idle_cover(void)
{
    s_cover_req = true;
    if (s_timer) lv_timer_ready(s_timer);
}

void idle_wake(void)
{
    s_active_since = esp_timer_get_time();
    s_wake = true;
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

    /* Big clock in the middle; status above, date below, both quiet. */
    s_time = ui_label(s_clock, &dial_font_clock, lv_color_white(), "");
    lv_obj_align(s_time, LV_ALIGN_CENTER, 0, 0);
    s_status = small(s_clock, &dial_font_20, DIAL_COLOR_MUTED);
    lv_obj_align(s_status, LV_ALIGN_CENTER, 0, -92);
    s_date = small(s_clock, &dial_font_20, DIAL_COLOR_MUTED);
    lv_obj_align(s_date, LV_ALIGN_CENTER, 0, 88);

    /* Unlock ring along the bezel, filled by the knob or a held finger. */
    s_ring = lv_arc_create(s_clock);
    lv_obj_set_size(s_ring, 352, 352);
    lv_obj_center(s_ring);
    lv_arc_set_rotation(s_ring, 270);
    lv_arc_set_bg_angles(s_ring, 0, 360);
    lv_arc_set_range(s_ring, 0, 1000);
    lv_obj_remove_style(s_ring, NULL, LV_PART_KNOB);
    lv_obj_set_clickable(s_ring, false);
    lv_obj_set_style_arc_width(s_ring, 6, LV_PART_MAIN);
    lv_obj_set_style_arc_width(s_ring, 6, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(s_ring, DIAL_COLOR_SURFACE, LV_PART_MAIN);
    lv_obj_set_style_arc_color(s_ring, DIAL_COLOR_ACCENT, LV_PART_INDICATOR);
    lv_obj_set_hidden(s_ring, true);
}

static void set_if_changed(lv_obj_t *l, const char *t)
{
    if (strcmp(lv_label_get_text(l), t)) lv_label_set_text(l, t);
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
    power_t pw = {.usb = s_usb, .pct = s_batt};
    const char *bat = power_icon(&pw);
    if (s_usb) snprintf(b, sizeof(b), "%s   %s", n.connected ? LV_SYMBOL_WIFI : "", bat);
    else snprintf(b, sizeof(b), "%s   %s %d%%", n.connected ? LV_SYMBOL_WIFI : "", bat, s_batt);
    set_if_changed(s_status, b);
    lv_obj_set_style_text_color(s_status, !s_usb && s_batt <= 20 ? DIAL_COLOR_BAD : DIAL_COLOR_MUTED, 0);
}

/* ------------------------------------------------------------ policy */

static bool clock_allowed(void)
{
    int m = clock_mode();
    if (m == 2) return false;
    if (m == 1 && !s_usb) return false;
    return !s_low_batt;
}

static void wake_cb(dial_wake_ev_t ev, int pulses);

static void enter(state_t st)
{
    if (st == s_state) return;
    state_t was = s_state;
    s_state = st;
    if (!s_unlock_anim) lv_obj_set_hidden(s_clock, st != ST_CLOCK);
    switch (st) {
    case ST_ACTIVE:
        s_covered = false;
        s_peek_until = 0;
        dial_ui_disarm_wake_gate();
        s_active_since = esp_timer_get_time();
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

/* ---- unlock: turn the knob or hold a finger; the ring fills and the screen
 * brightens with it. Letting go before the end fades it back. */

static const int s_unlock_pulses[] = {1, 6, 12};  /* knob pulses (~40 per turn) */
static const int s_unlock_hold_ms[] = {0, 400, 800};

static int base_backlight(void)
{
    return s_state == ST_CLOCK ? idle_clock_brightness() : 0;
}

static void attempt_start(void)
{
    if (s_attempt) return;
    s_attempt = true;
    s_prog = 0;
    s_last_quarter = 0;
    dial_ui_set_panel_sleep(false); /* the ring and the clock must show */
    if (s_state == ST_OFF) {
        s_last_time[0] = 0;
        clock_update();
        lv_obj_set_hidden(s_clock, false); /* from black: show the clock as it lights up */
    }
    lv_arc_set_value(s_ring, 0);
    lv_obj_set_hidden(s_ring, false);
    lv_timer_set_period(s_timer, 30);
}

static void attempt_end(void)
{
    s_attempt = false;
    s_touching = false;
    lv_obj_set_hidden(s_ring, true);
    lv_timer_set_period(s_timer, 250);
}

static void fade_exec(void *obj, int32_t v)
{
    lv_obj_set_style_opa(obj, (lv_opa_t)v, 0);
}

static void fade_done(lv_anim_t *a)
{
    s_unlock_anim = false;
    lv_obj_set_hidden(s_clock, s_state != ST_CLOCK);
    lv_obj_set_style_opa(s_clock, LV_OPA_COVER, 0);
}

static void unlock(void)
{
    attempt_end();
    dial_haptic_play(DIAL_HAPTIC_SOFT); /* double click: "open" */
    /* The clock dissolves into the screen underneath, already at full brightness. */
    s_unlock_anim = true;
    lv_obj_set_hidden(s_clock, false);
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, s_clock);
    lv_anim_set_exec_cb(&a, fade_exec);
    lv_anim_set_values(&a, LV_OPA_COVER, LV_OPA_TRANSP);
    lv_anim_set_duration(&a, 220);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_set_completed_cb(&a, fade_done);
    lv_anim_start(&a);
    enter(ST_ACTIVE);
}

static void wake_cb(dial_wake_ev_t ev, int pulses)
{
    int64_t now = esp_timer_get_time();
    int lvl = unlock_level();
    if (s_state == ST_ACTIVE) return;
    if (s_state == ST_DIM || lvl == 0) {
        /* still in use (dim) or "leve": any touch or turn wakes */
        if (ev != DIAL_WAKE_TOUCH_UP) {
            s_wake = true;
            lv_timer_ready(s_timer);
        }
        return;
    }
    switch (ev) {
    case DIAL_WAKE_KNOB:
        attempt_start();
        s_prog += (pulses < 0 ? -pulses : pulses) * 1000 / s_unlock_pulses[lvl];
        s_knob_t = now;
        break;
    case DIAL_WAKE_TOUCH_DOWN:
        attempt_start();
        s_touching = true;
        s_touch_t0 = now;
        s_touch_from = s_prog;
        break;
    case DIAL_WAKE_TOUCH_UP:
        s_touching = false;
        s_knob_t = now; /* a short grace before it fades back */
        break;
    }
    lv_timer_ready(s_timer);
}

static void attempt_tick(int64_t now)
{
    int lvl = unlock_level();
    if (s_touching) {
        int p = s_touch_from + (int)((now - s_touch_t0) / 1000 * 1000 / s_unlock_hold_ms[lvl]);
        if (p > s_prog) s_prog = p;
    } else if (now - s_knob_t > 500000) {
        s_prog -= 70; /* back to dark in ~0.4 s */
    }
    if (s_prog >= 1000) {
        unlock();
        return;
    }
    if (s_prog <= 0) {
        s_prog = 0;
        attempt_end();
        dial_haptic_play(DIAL_HAPTIC_BUMP_LOW); /* gave up: locked again */
        if (s_state == ST_OFF && clock_mode() != 2) {
            /* from off, a touch or a turn brings the clock up for a while */
            s_peek_until = now + PEEK_US;
            enter(ST_CLOCK);
            return;
        }
        if (s_state == ST_OFF) lv_obj_set_hidden(s_clock, true);
        dial_ui_set_backlight_override(base_backlight(), false);
        return;
    }
    /* Eight detents on the way, getting firmer (sharp tick 60 % -> 80 % ->
     * 100 %), so the hand feels the lock giving way. */
    int q = s_prog / 125;
    if (q > s_last_quarter) dial_haptic_play(q < 3 ? DIAL_HAPTIC_TICK_60 : q < 6 ? DIAL_HAPTIC_TICK_80 : DIAL_HAPTIC_TICK);
    s_last_quarter = q;
    lv_arc_set_value(s_ring, s_prog);
    int base = base_backlight(), full = dial_ui_brightness();
    dial_ui_set_backlight_override(base + (full - base) * s_prog / 1000, false);
}

static void tick(lv_timer_t *t)
{
    int64_t now = esp_timer_get_time();
    if (s_attempt) {
        attempt_tick(now);
        return;
    }
    if (now - s_batt_t > 5000000 || !s_batt_t) {
        s_batt_t = now;
        power_t p;
        power_get(&p);
        s_usb = p.usb;
        s_batt = p.pct;
        s_low_batt = p.low;
    }

    int64_t last = dial_ui_last_input_us();
    if (s_active_since > last) last = s_active_since;
    int64_t idle_s = (now - last) / 1000000;
    int dim = s_dim_opts[dim_idx()], off = s_off_opts[off_idx()];
    if (s_cover_req) {
        s_cover_req = false;
        if ((s_state == ST_ACTIVE || s_state == ST_DIM) && !s_keep && !ui_shell_busy() && !s_wake) {
            s_covered = true;
            s_cover_t = now;
            dial_haptic_play(DIAL_HAPTIC_SOFT);
        }
    }
    state_t want = ST_ACTIVE;
    bool idle_off = off && idle_s >= off;
    if (s_wake) {
        s_wake = false;
    } else if (s_keep || ui_shell_busy()) {
        want = ST_ACTIVE;
    } else if (idle_off || s_covered) {
        /* on battery the clock stays only a few minutes (Ajustes), then off */
        int cb = s_cbatt_opts[cbatt_idx()];
        int64_t dark_s = idle_off ? idle_s - off : 0;
        if (s_covered && (now - s_cover_t) / 1000000 > dark_s) dark_s = (now - s_cover_t) / 1000000;
        bool clock_time = s_usb || !cb || dark_s < cb;
        want = clock_allowed() && clock_time ? ST_CLOCK : ST_OFF;
        if (want == ST_OFF && now < s_peek_until && !s_low_batt) want = ST_CLOCK;
    } else if (dim && idle_s >= dim) {
        want = ST_DIM;
    }
    enter(want);
    if (s_state == ST_CLOCK) clock_update();
    /* Panel asleep once the screen is off and faded out (energy.h). */
    dial_ui_set_panel_sleep(s_state == ST_OFF && dial_ui_backlight_shown() == 0 && energy_allowed());
}

void idle_start(void)
{
    clock_build();
    s_timer = lv_timer_create(tick, 250, NULL);
}
