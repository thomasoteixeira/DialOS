/*
 * Timer: counts in the background whatever app is open. When it ends it takes
 * the screen over any app (amber, blinking, "Acabou") and buzzes every second
 * until a touch or a turn (or 60 s); "+1 min" starts it again for a minute.
 * Durations from 5 s to 99 min, in steps (tmr_step). All functions run in the
 * UI task (LVGL lock held).
 */
#pragma once
#include <stdbool.h>

typedef enum { TMR_STOPPED, TMR_RUNNING, TMR_PAUSED, TMR_RINGING } tmr_state_t;

void tmr_start_engine(void); /* once, from the shell */
void tmr_set(int seconds);   /* stopped: the duration to start from */
void tmr_step(int steps);    /* stopped: the next / previous duration (5 s steps to 1 min, 30 s to 10, then 1 min) */
void tmr_start_for(int seconds); /* start now for this long (the "+1 min" of the end screen) */
int tmr_duration(void);
void tmr_toggle(void);       /* start / pause / resume; ringing: stop */
void tmr_reset(void);
tmr_state_t tmr_state(void);
bool tmr_active(void);       /* running, paused or ringing: no hibernation (any task) */
int tmr_left(void);          /* seconds left (the duration when stopped) */
