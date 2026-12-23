#include "timer.h"
#include "alerts.h"

#include "esp_timer.h"
#include "idle.h"
#include "settings.h"
#include "ui.h"

#define RING_S 60
#define C_TIMER 0xFBBF24

static volatile tmr_state_t s_st;
static int s_dur = 5 * 60;  /* seconds */
static int64_t s_end_us;    /* running: when it ends */
static int64_t s_left_us;   /* paused: time left, to the microsecond */
static int64_t s_ring_us, s_buzz_us;

/* The durations the knob goes through: 5 s steps to 1 min, 30 s to 10 min,
 * then whole minutes to 99. Saved as an index (one byte). */
static int step_secs(int i)
{
    if (i < 12) return 5 * (i + 1);        /* 5 .. 60 */
    if (i < 30) return 60 + 30 * (i - 11); /* 90 .. 600 */
    return 600 + 60 * (i - 29);            /* 660 .. 5940 */
}
#define N_STEPS 119

static int step_of(int secs)
{
    int best = 0;
    for (int i = 0; i < N_STEPS; i++) {
        if (step_secs(i) <= secs) best = i;
    }
    return best;
}

/* While ringing: the end screen, over everything; it also takes the touch
 * that silences it, so the app under it does not get that tap. */
static lv_obj_t *s_shield;
static bool s_blink;
static bool s_plus_down; /* the finger is on "+1 min": that touch does not stop it */

static void plus_down_cb(lv_event_t *e)
{
    s_plus_down = lv_event_get_code(e) == LV_EVENT_PRESSED;
}

static void plus1_cb(lv_event_t *e)
{
    tmr_start_for(60);
    dial_haptic_play(DIAL_HAPTIC_CLICK);
}

static void stop_cb(lv_event_t *e)
{
    if (s_st == TMR_RINGING) s_st = TMR_STOPPED;
}

static void shield_set(bool on)
{
    if (on && !s_shield) {
        s_shield = lv_obj_create(lv_layer_top());
        lv_obj_remove_style_all(s_shield);
        lv_obj_set_size(s_shield, LV_PCT(100), LV_PCT(100));
        lv_obj_set_style_bg_color(s_shield, lv_color_hex(C_TIMER), 0);
        lv_obj_set_style_bg_opa(s_shield, LV_OPA_COVER, 0);
        lv_obj_set_scrollable(s_shield, false);
        lv_obj_set_clickable(s_shield, true);
        lv_obj_add_event_cb(s_shield, stop_cb, LV_EVENT_SHORT_CLICKED, NULL);
        lv_obj_t *ic = ui_label(s_shield, &dial_icons_56, DIAL_COLOR_BG, DIAL_ICON_TIMER);
        lv_obj_align(ic, LV_ALIGN_CENTER, 0, -84);
        lv_obj_t *t = ui_label(s_shield, &dial_font_28, DIAL_COLOR_BG, "Acabou");
        lv_obj_align(t, LV_ALIGN_CENTER, 0, -14);
        lv_obj_t *h = ui_label(s_shield, &dial_font_16, DIAL_COLOR_BG, "toque ou gire para parar");
        lv_obj_align(h, LV_ALIGN_CENTER, 0, 28);
        lv_obj_t *b = ui_button(s_shield, "+1 min", DIAL_COLOR_BG, plus1_cb);
        lv_obj_align(b, LV_ALIGN_CENTER, 0, 88);
        lv_obj_add_event_cb(b, plus_down_cb, LV_EVENT_PRESSED, NULL);
        lv_obj_add_event_cb(b, plus_down_cb, LV_EVENT_PRESS_LOST, NULL);
        s_blink = false;
        s_plus_down = false;
    } else if (!on && s_shield) {
        lv_obj_delete(s_shield);
        s_shield = NULL;
    }
}

static void tick(lv_timer_t *t)
{
    int64_t now = esp_timer_get_time();
    if (s_st == TMR_RUNNING && now >= s_end_us) {
        s_st = TMR_RINGING;
        s_ring_us = now;
        s_buzz_us = 0;
        idle_wake();
        ui_toast("Timer: acabou");
        alerts_post(DIAL_ICON_TIMER, 0xFBBF24, "Timer", "acabou");
        shield_set(true);
    }
    if (s_st != TMR_RINGING) {
        shield_set(false);
        return;
    }
    /* a touch or a turn after it started ringing stops it */
    if ((!s_plus_down && dial_ui_last_input_us() > s_ring_us + 300000) || now - s_ring_us > RING_S * 1000000LL) {
        s_st = TMR_STOPPED;
        return;
    }
    if (now - s_buzz_us >= 1000000) {
        s_buzz_us = now;
        dial_haptic_play(DIAL_HAPTIC_BUZZ);
    }
    /* blinks: amber, dark, amber... twice a second */
    bool b = (now - s_ring_us) / 500000 % 2;
    if (s_shield && b != s_blink) {
        s_blink = b;
        lv_obj_set_style_bg_opa(s_shield, b ? LV_OPA_30 : LV_OPA_COVER, 0);
    }
}

void tmr_start_engine(void)
{
    uint8_t i = settings_get_u8("tmrs", 0xFF);
    if (i >= N_STEPS) { /* before 0.35: whole minutes under "tmrm" */
        int m = settings_get_u8("tmrm", 5);
        i = (uint8_t)step_of((m ? m : 5) * 60);
    }
    s_dur = step_secs(i);
    lv_timer_create(tick, 200, NULL);
}

void tmr_set(int seconds)
{
    int i = step_of(seconds);
    s_dur = step_secs(i);
    s_st = TMR_STOPPED;
    settings_set_u8("tmrs", (uint8_t)i);
}

void tmr_step(int steps)
{
    int i = step_of(s_dur) + steps;
    if (i < 0) i = 0;
    if (i >= N_STEPS) i = N_STEPS - 1;
    tmr_set(step_secs(i));
}

void tmr_start_for(int seconds)
{
    s_plus_down = false;
    s_end_us = esp_timer_get_time() + seconds * 1000000LL;
    s_st = TMR_RUNNING;
}

int tmr_duration(void)
{
    return s_dur;
}

void tmr_toggle(void)
{
    int64_t now = esp_timer_get_time();
    switch (s_st) {
    case TMR_STOPPED:
        s_end_us = now + s_dur * 1000000LL;
        s_st = TMR_RUNNING;
        break;
    case TMR_RUNNING:
        s_left_us = s_end_us - now;
        if (s_left_us < 0) s_left_us = 0;
        s_st = TMR_PAUSED;
        break;
    case TMR_PAUSED:
        s_end_us = now + s_left_us;
        s_st = TMR_RUNNING;
        break;
    case TMR_RINGING: s_st = TMR_STOPPED; break;
    }
}

void tmr_reset(void)
{
    s_st = TMR_STOPPED;
}

/* Read from the energy task too: a single enum, no lock needed. */
bool tmr_active(void)
{
    tmr_state_t st = s_st;
    return st != TMR_STOPPED;
}

tmr_state_t tmr_state(void)
{
    return s_st;
}

int tmr_left(void)
{
    switch (s_st) {
    case TMR_RUNNING: {
        int64_t l = s_end_us - esp_timer_get_time();
        return l > 0 ? (int)((l + 999999) / 1000000) : 0;
    }
    case TMR_PAUSED: return (int)((s_left_us + 999999) / 1000000);
    case TMR_RINGING: return 0;
    default: return s_dur;
    }
}
