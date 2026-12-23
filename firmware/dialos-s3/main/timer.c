#include "timer.h"
#include "alerts.h"

#include "esp_timer.h"
#include "idle.h"
#include "settings.h"
#include "ui.h"

#define RING_S 30

static volatile tmr_state_t s_st;
static int s_dur = 5 * 60;  /* seconds */
static int64_t s_end_us;    /* running: when it ends */
static int64_t s_left_us;   /* paused: time left, to the microsecond */
static int64_t s_ring_us, s_buzz_us;

/* While ringing a clear layer on top takes the touch that silences it, so
 * the screen under it does not also get that tap. */
static lv_obj_t *s_shield;

static void shield_set(bool on)
{
    if (on && !s_shield) {
        s_shield = lv_obj_create(lv_layer_top());
        lv_obj_remove_style_all(s_shield);
        lv_obj_set_size(s_shield, LV_PCT(100), LV_PCT(100));
        lv_obj_set_clickable(s_shield, true);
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
    if (dial_ui_last_input_us() > s_ring_us + 300000 || now - s_ring_us > RING_S * 1000000LL) {
        s_st = TMR_STOPPED;
        return;
    }
    if (now - s_buzz_us >= 1000000) {
        s_buzz_us = now;
        dial_haptic_play(DIAL_HAPTIC_BUZZ);
    }
}

void tmr_start_engine(void)
{
    int m = settings_get_u8("tmrm", 5);
    s_dur = (m ? m : 5) * 60;
    lv_timer_create(tick, 200, NULL);
}

void tmr_set(int seconds)
{
    if (seconds < 60) seconds = 60;
    if (seconds > 99 * 60) seconds = 99 * 60;
    s_dur = seconds;
    s_st = TMR_STOPPED;
    settings_set_u8("tmrm", (uint8_t)(seconds / 60));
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
