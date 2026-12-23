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
    int32_t min;    /* power_now_min() when logged; < 0: before a power loss (relative) */
    uint16_t mv;    /* compensated */
    int16_t pct10;  /* % x 10, -1 on USB */
    uint8_t dark;   /* % of the 5 min with the screen dark; a boot: esp_reset_reason() */
    uint8_t sleep;  /* % of the 5 min in light sleep */
    uint8_t flags;  /* POWER_F_*: what was on when logged */
    uint8_t wake;   /* a boot from hibernation: POWER_W_* (what woke it) */
} power_log_t;
#define POWER_W_TIMER 1
#define POWER_W_KNOB 2
#define POWER_W_TOUCH 3
#define POWER_W_OTHER 4
#define POWER_F_SAVING 0x01   /* CPU slow, Wi-Fi power save */
#define POWER_F_SLEEPING 0x02 /* light sleep allowed */
#define POWER_F_RADIO_OFF 0x04
#define POWER_F_CORE_LOW 0x08 /* DialCore said it is in low power */
#define POWER_F_BLE 0x10      /* Bluetooth (Mesa) on */
#define POWER_F_HA 0x20       /* a house online */
#define POWER_F_SCREEN_OFF 0x40
#define POWER_F_BOOT 0x80     /* a boot: dark = reset reason, mv = what was read then */
uint32_t power_now_min(void); /* monotonic minutes, the log's time base */
int power_log(power_log_t *out, int max);

void power_boot_check(void); /* first thing in app_main: back to sleep if still empty */
/* Deep sleep until the knob turns or the screen is touched (then a normal boot). */
void power_hibernate(void);
void power_start(void);      /* after the UI */
void power_get(power_t *out);
/* Status-bar icon for the state (LVGL symbol). */
const char *power_icon(const power_t *p);
