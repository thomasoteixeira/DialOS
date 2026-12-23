/*
 * Energy management (docs/09). The battery is small (500 mAh): everything
 * that is not in use is off.
 *
 *   Always      DialCore in low power whenever its radio is idle (80 MHz,
 *               light sleep, heartbeats every 5 s); Bluetooth (Mesa) off on
 *               battery 10 min after Mesa was last used; Home Assistant
 *               connected only while its app is open (ha_use).
 *   Screen lit  CPU 240 MHz on USB, 160 MHz on battery.
 *   Dark        (clock or off) CPU may drop to 80 MHz, Wi-Fi max modem sleep,
 *               touch polled at 20 Hz.
 *   Off         light sleep: the knob, the touch INT and DialCore's UART are
 *               the wake sources (dial_input_set_sleep, link_set_power).
 *   Off 1 min   Wi-Fi radio off (battery).
 *   Off longer  hibernation (deep sleep, Ajustes > Hibernar; battery): the knob
 *               or a touch boots it again.
 *
 * Ajustes > Economia: "na bateria" (default), "sempre" (to test on USB) or
 * "nunca".
 */
#pragma once
#include <stdbool.h>

void energy_start(void);       /* after power_start */
/* Work that must not be cut by a hibernation, held while it runs (any task).
 * The rest (OTA, ZProbe, Wi-Fi setup, Timer) is asked by energy.c itself. */
enum { ENERGY_HOLD_APPS = 1 << 0 };
void energy_hold(unsigned what, bool on);
bool energy_allowed(void);     /* the setting allows saving right now (battery/USB) */
bool energy_saving(void);      /* saving now (screen dark) */
bool energy_sleeping(void);
bool energy_radio_off(void); /* Wi-Fi turned off by the saving (screen off a while) */    /* light sleep allowed now (screen off) */
const char *energy_hibernate_text(void);
void energy_hibernate_next(void);
const char *energy_setting_text(void);
void energy_setting_next(void);
