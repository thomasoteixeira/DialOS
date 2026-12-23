/*
 * Idle policy: dim, then always-on clock or screen off.
 *
 *   active --(Escurecer)--> dim --(Apagar)--> clock (always-on) or off
 *
 * On battery the clock stays for a few minutes (Ajustes: Relógio na bateria),
 * then the screen goes off; from off, the first touch or turn brings the clock
 * back for 15 s (and keeps going into the unlock if the hand goes on).
 *
 * From dim, any knob turn or touch wakes the screen. From the clock or a dark
 * screen it takes an unlock gesture, set in Ajustes (leve: any input; médio:
 * ~1/6 turn or 0.4 s hold; firme: ~1/3 turn or 0.8 s hold): a ring fills and
 * the backlight rises with it. Inputs that wake or unlock never reach the
 * app, so a touch on a dark screen never toggles a light. The clock is skipped (screen
 * off instead) when Ajustes says so, or on battery at 20 % or less (back at
 * 30 % or on USB). An OTA in progress or idle_keep_awake() keeps it active.
 * All functions run in the UI task (LVGL lock held).
 */
#pragma once
#include <stdbool.h>

enum { IDLE_SET_DIM, IDLE_SET_OFF, IDLE_SET_CLOCK, IDLE_SET_UNLOCK, IDLE_SET_CLOCK_BATT };

void idle_start(void);
void idle_keep_awake(bool on);
/* Wake the screen now (timer alarm): as if the user had unlocked it. */
void idle_wake(void);
/* Lock now (Central de controle > Bloquear tela; any task): dark and locked, with a haptic. */
void idle_cover(void);
/* Screen off or on the always-on clock (any task). */
bool idle_screen_dark(void);
/* Screen fully off (no clock, faded out, no unlock in progress). */
bool idle_screen_off(void);

/* Ajustes rows: current value as text, and tap = next option. */
const char *idle_setting_text(int which);
void idle_setting_next(int which);
/* Always-on clock brightness, 1..20 %. */
int idle_clock_brightness(void);
void idle_set_clock_brightness(int pct);
