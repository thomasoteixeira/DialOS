/*
 * Cover with the hand: a palm held on the screen for half a second turns it
 * dark (clock or off, as the idle timeout would) and locks it, with a haptic;
 * the palm itself never reaches the app. The touch controller has no palm
 * flag: its signature is learnt once on the Dial (Ajustes → Tela → Cobrir com
 * a mão), and the raw ranges of that session go to GET /api/palm.
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>

void palm_init(void);              /* after dial_ui_start: loads the signature */
const char *palm_setting_text(void);
void palm_setting_tap(void);       /* not learnt yet: learn; else on/off (UI task) */
void palm_calibrate(void);         /* UI task */
void palm_report(char *out, size_t n); /* JSON for the WebUI */
