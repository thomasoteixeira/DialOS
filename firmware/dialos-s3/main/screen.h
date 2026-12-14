/*
 * LCD speed policy: 40 MHz, 80 MHz, or Auto (80, back to 40 on battery below
 * 20 %). Choosing a faster setting is a trial: unless "Manter" is tapped
 * within 10 s, it goes back to the previous one, so a panel that cannot take
 * 80 MHz never leaves the screen unreadable.
 */
#pragma once

enum { SCREEN_AUTO = 0, SCREEN_40 = 40, SCREEN_80 = 80 };

int screen_mode(void);
const char *screen_mode_name(int mode);
/* LCD clock the policy wants right now (used at boot and by the timer). */
int screen_wanted_mhz(void);
void screen_set_mode(int mode); /* UI task only (LVGL lock held) */
void screen_policy_start(void); /* UI task only */
