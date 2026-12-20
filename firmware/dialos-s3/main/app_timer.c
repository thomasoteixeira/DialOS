/*
 * Timer: the time left around the ring (one segment per 1/30), mm:ss in the
 * centre. Stopped: knob = minutes (1..99), tap = start. Running: tap = pause.
 * Paused: tap = resume, ↺ = back to the set time. It keeps counting with the
 * app closed (timer.c) and wakes the screen and buzzes at the end.
 */
#include "timer.h"
#include "knob_dyn.h"
#include "ui.h"

#define C_TIMER 0xFBBF24
#define SEGS 30

static lv_obj_t *s_seg[SEGS], *s_time, *s_state, *s_hint, *s_play, *s_reset;
static tmr_state_t s_drawn = (tmr_state_t)-1;
static int s_drawn_lit = -1, s_drawn_left = -1;

static void draw(void)
{
    if (!s_time) return;
    tmr_state_t st = tmr_state();
    int left = tmr_left(), dur = tmr_duration();
    int lit = st == TMR_STOPPED || st == TMR_RINGING ? SEGS : (left * SEGS + dur - 1) / dur;
    if (lit != s_drawn_lit || st != s_drawn) {
        for (int i = 0; i < SEGS; i++) {
            bool on = i < lit;
            lv_color_t c = st == TMR_RINGING ? DIAL_COLOR_BAD : on ? lv_color_hex(C_TIMER) : DIAL_COLOR_SURFACE;
            ui_ring_seg_style(s_seg[i], on ? 10 : 6, c,
                              on && st == TMR_STOPPED ? LV_OPA_50 : LV_OPA_COVER);
        }
        s_drawn_lit = lit;
    }
    if (left != s_drawn_left) {
        lv_label_set_text_fmt(s_time, "%02d:%02d", left / 60, left % 60);
        s_drawn_left = left;
    }
    if (st != s_drawn) {
        lv_obj_set_hidden(s_hint, st != TMR_STOPPED);
        lv_obj_set_hidden(s_state, st == TMR_STOPPED);
        lv_label_set_text(s_state, st == TMR_PAUSED ? "pausado" : st == TMR_RINGING ? "acabou" : "");
        lv_obj_set_style_text_color(s_state, st == TMR_RINGING ? DIAL_COLOR_BAD : DIAL_COLOR_MUTED, 0);
        lv_label_set_text(lv_obj_get_child(s_play, 0),
                          st == TMR_RUNNING ? LV_SYMBOL_PAUSE : st == TMR_RINGING ? LV_SYMBOL_STOP : LV_SYMBOL_PLAY);
        lv_obj_set_hidden(s_reset, st != TMR_PAUSED);
        s_drawn = st;
    }
}

static void play_cb(lv_event_t *e)
{
    tmr_toggle();
    dial_haptic_play(DIAL_HAPTIC_CLICK);
    draw();
}

static void reset_cb(lv_event_t *e)
{
    tmr_reset();
    dial_haptic_play(DIAL_HAPTIC_CLICK);
    draw();
}

static void timer_open(lv_obj_t *scr)
{
    dial_ui_set_knob_mode(KD_VALUE); /* minutes: faster when turned fast, no coast */
    lv_obj_t *v = lv_obj_create(scr);
    lv_obj_remove_style_all(v);
    lv_obj_set_size(v, 360, 360);
    lv_obj_center(v);
    lv_obj_move_to_index(v, 0); /* under the back button */
    lv_obj_set_scrollable(v, false);
    for (int i = 0; i < SEGS; i++) s_seg[i] = ui_ring_seg(v, i, SEGS, 6, DIAL_COLOR_SURFACE, LV_OPA_COVER);
    s_time = ui_label(v, &dial_font_56, DIAL_COLOR_TEXT, "");
    lv_obj_align(s_time, LV_ALIGN_CENTER, 0, -30);
    /* stopped: what the knob does; else the state */
    s_hint = lv_obj_create(v);
    lv_obj_remove_style_all(s_hint);
    lv_obj_set_size(s_hint, 160, 26);
    lv_obj_align(s_hint, LV_ALIGN_CENTER, 0, -88);
    lv_obj_set_flex_flow(s_hint, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(s_hint, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(s_hint, 14, 0);
    ui_label(s_hint, &dial_font_20, DIAL_COLOR_MUTED, LV_SYMBOL_MINUS);
    ui_label(s_hint, &dial_font_16, lv_color_hex(0x3A4352), LV_SYMBOL_LOOP);
    ui_label(s_hint, &dial_font_20, DIAL_COLOR_MUTED, LV_SYMBOL_PLUS);
    s_state = ui_label(v, &dial_font_16, DIAL_COLOR_MUTED, "");
    lv_obj_align(s_state, LV_ALIGN_CENTER, 0, -88);
    s_play = ui_hero(v, 88, C_TIMER, &dial_font_28, LV_SYMBOL_PLAY);
    lv_obj_align(s_play, LV_ALIGN_CENTER, 0, 56);
    lv_obj_set_clickable(s_play, true);
    lv_obj_set_ext_click_area(s_play, 12);
    lv_obj_add_event_cb(s_play, play_cb, LV_EVENT_SHORT_CLICKED, NULL);
    s_reset = ui_round_button(v, 52, &dial_font_20, LV_SYMBOL_REFRESH);
    lv_obj_align(s_reset, LV_ALIGN_CENTER, 86, 56);
    lv_obj_add_event_cb(s_reset, reset_cb, LV_EVENT_SHORT_CLICKED, NULL);
    s_drawn = (tmr_state_t)-1;
    s_drawn_lit = s_drawn_left = -1;
    draw();
}

static void timer_knob(int steps)
{
    if (tmr_state() != TMR_STOPPED || !steps) return;
    int m = tmr_duration() / 60 + steps; /* a fast turn: the knob acceleration (Ajustes) */
    if (m < 1) m = 1;
    if (m > 99) m = 99;
    if (m * 60 == tmr_duration()) return;
    tmr_set(m * 60);
    dial_haptic_play(DIAL_HAPTIC_TICK);
    draw();
}

static void timer_tick(void)
{
    draw();
}

static void timer_close(void)
{
    s_time = NULL;
}

const dial_app_t app_timer = {.name = "Timer",
                              .subtitle = "conta mesmo fora do app",
                              .icon = DIAL_ICON_TIMER,
                              .color = C_TIMER,
                              .open = timer_open,
                              .on_knob = timer_knob,
                              .tick = timer_tick,
                              .close = timer_close};
