/*
 * Timer: counts in the background whatever app is open. When it ends the
 * screen wakes and the Dial buzzes every second until a touch or a turn (or
 * 30 s). All functions run in the UI task (LVGL lock held).
 */
#pragma once
#include <stdbool.h>

typedef enum { TMR_STOPPED, TMR_RUNNING, TMR_PAUSED, TMR_RINGING } tmr_state_t;

void tmr_start_engine(void); /* once, from the shell */
void tmr_set(int seconds);   /* stopped: the duration to start from */
int tmr_duration(void);
void tmr_toggle(void);       /* start / pause / resume; ringing: stop */
void tmr_reset(void);
tmr_state_t tmr_state(void);
bool tmr_active(void);       /* running, paused or ringing: no hibernation (any task) */
int tmr_left(void);          /* seconds left (the duration when stopped) */
