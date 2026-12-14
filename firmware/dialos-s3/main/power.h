/*
 * Battery management (docs/09, Fase 1). One sampler for everybody: the
 * launcher, the clock, the screen speed, Ajustes and the web UI read it.
 *
 * What the hardware lets us see (docs/01): BATT_ADC is the "5V" rail / 2.
 * On USB the rail is ~4.7 V and hides the battery (no charger status pin
 * known), so "on USB" means "plugged in, charging or full"; on battery the
 * rail is VBAT.
 *
 * On battery: VBAT filtered (EMA), compensated for the sag under the
 * backlight load, mapped to % with a LiPo curve; the % only goes down
 * (rises need +3 %, e.g. after a heavy load ends). Time left from the
 * slope of the last 30 min. 20 %: warning, backlight limited to 50 %,
 * screen at 40 MHz, no always-on clock. 10 %: warning again. 5 % for 30 s:
 * safe shutdown (deep sleep; it wakes every 5 min and stays off until USB).
 */
#pragma once
#include <stdbool.h>

typedef struct {
    bool usb;         /* plugged in (battery not observable) */
    int pct;          /* 0..100 on battery, -1 on USB */
    int mv;           /* filtered rail (VBAT on battery) */
    int minutes_left; /* -1 unknown */
    bool low;         /* <= 20 % (until 30 % or USB) */
} power_t;

void power_boot_check(void); /* first thing in app_main: back to sleep if still empty */
void power_start(void);      /* after the UI */
void power_get(power_t *out);
/* Status-bar icon for the state (LVGL symbol). */
const char *power_icon(const power_t *p);
