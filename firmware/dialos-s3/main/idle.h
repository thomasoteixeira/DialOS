/*
 * Idle policy: dim, then always-on clock or screen off.
 *
 *   active --(Escurecer)--> dim --(Apagar)--> clock (always-on) or off
 *
 * Any knob turn or touch wakes the screen; that first input is consumed, so
 * a touch on a dark screen never toggles a light. The clock is skipped (screen
 * off instead) when Ajustes says so, or on battery at 20 % or less (back at
 * 30 % or on USB). An OTA in progress or idle_keep_awake() keeps it active.
 * All functions run in the UI task (LVGL lock held).
 */
#pragma once
#include <stdbool.h>

enum { IDLE_SET_DIM, IDLE_SET_OFF, IDLE_SET_CLOCK };

void idle_start(void);
void idle_keep_awake(bool on);

/* Ajustes rows: current value as text, and tap = next option. */
const char *idle_setting_text(int which);
void idle_setting_next(int which);
/* Always-on clock brightness, 1..20 %. */
int idle_clock_brightness(void);
void idle_set_clock_brightness(int pct);
