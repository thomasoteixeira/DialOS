/*
 * Energy saving with the screen dark (docs/09, Fase 4).
 *
 * When the screen is off or showing the always-on clock, and nothing needs
 * full speed (an update, the ZProbe, the Wi-Fi setup), the Dial:
 *   - lets the S3 CPU drop to 80 MHz (DFS; it is held at 240 MHz otherwise);
 *   - puts the Wi-Fi in maximum modem sleep (Home Assistant stays connected);
 *   - polls the touch at 20 Hz instead of 100 Hz;
 *   - puts the panel to sleep (screen off only, after the fade);
 *   - puts DialCore in low power: 80 MHz and light sleep between heartbeats.
 * The S3 itself does not light-sleep: its touch has no usable interrupt line
 * and the knob is read by edge interrupts, both lost in light sleep.
 *
 * Ajustes > Economia: "na bateria" (default), "sempre" (to test on USB) or
 * "nunca".
 */
#pragma once
#include <stdbool.h>

void energy_start(void);       /* after power_start */
bool energy_allowed(void);     /* the setting allows saving right now (battery/USB) */
bool energy_saving(void);      /* saving now */
const char *energy_setting_text(void);
void energy_setting_next(void);
