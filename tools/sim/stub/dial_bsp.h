/* Host stand-in for the board support (tools/sim). */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#define DIAL_LCD_W 360
#define DIAL_LCD_H 360
enum { DIAL_HAPTIC_CLICK = 1, DIAL_HAPTIC_TICK = 24, DIAL_HAPTIC_SOFT = 10, DIAL_HAPTIC_BUZZ = 47 };
void dial_haptic_play(uint8_t effect);
