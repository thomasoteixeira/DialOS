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
#include <stdint.h>

typedef struct {
    bool usb;         /* plugged in (battery not observable) */
    int pct;          /* 0..100 on battery, -1 on USB */
    int mv;           /* filtered rail (VBAT on battery) */
    int minutes_left; /* -1 unknown */
    bool low;         /* <= 20 % (until 30 % or USB) */
    int ma;           /* mean current over the last hour, from the charge spent (-1 unknown) */
} power_t;

/* The battery log: one sample every 5 min, the last 24 h (web UI). */
#define POWER_LOG_N 288
typedef struct {
    uint32_t min;   /* power_now_min() when logged */
    uint16_t mv;    /* compensated */
    int16_t pct10;  /* % x 10, -1 on USB */
    uint8_t dark;   /* % of the 5 min with the screen dark */
    uint8_t sleep;  /* % of the 5 min saving */
} power_log_t;
uint32_t power_now_min(void); /* monotonic minutes, the log's time base */
int power_log(power_log_t *out, int max);

void power_boot_check(void); /* first thing in app_main: back to sleep if still empty */
/* Deep sleep until the knob turns or the screen is touched (then a normal boot). */
void power_hibernate(void);
void power_start(void);      /* after the UI */
void power_get(power_t *out);
/* Status-bar icon for the state (LVGL symbol). */
const char *power_icon(const power_t *p);
