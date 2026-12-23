/*
 * dial_ui — LVGL 9 on the Dial: display driver, touch, knob, theme and fonts.
 *
 * One task (core 1, priority 8) owns LVGL and renders every frame itself. Code running elsewhere must wrap LVGL calls in
 * dial_ui_lock()/dial_ui_unlock(). The knob is not an LVGL input device: its
 * steps go to the callback set with dial_ui_set_knob_cb(), called in the UI
 * task with the lock held, so screens decide what a turn means.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Fonts: Montserrat Medium (Latin-1 + LVGL symbols) and FontAwesome icons. */
LV_FONT_DECLARE(dial_font_16);
LV_FONT_DECLARE(dial_font_20);
LV_FONT_DECLARE(dial_font_28);
LV_FONT_DECLARE(dial_font_56); /* digits only */
LV_FONT_DECLARE(dial_font_clock); /* 112 px: digits, ":" and "-" (always-on clock) */
LV_FONT_DECLARE(dial_icons_64);
LV_FONT_DECLARE(dial_icons_56); /* hero icons of the ring menus (DIAL_I56_*) */
LV_FONT_DECLARE(dial_icons_22); /* the same icons inside the ring cards; falls back to dial_font_20 */

#define DIAL_ICON_HOME "\xEF\x80\x95"      /* F015 */
#define DIAL_ICON_PROBE "\xEF\x9F\x80"     /* F7C0 satellite dish */
#define DIAL_ICON_SETTINGS "\xEF\x80\x93"  /* F013 */
#define DIAL_ICON_CHIP "\xEF\x8B\x9B"      /* F2DB */
#define DIAL_ICON_LINK "\xEF\x83\x81"      /* F0C1 */
#define DIAL_ICON_CHART "\xEF\x82\x80"     /* F080 */
#define DIAL_ICON_DOWNLOAD "\xEF\x80\x99"  /* F019 */
#define DIAL_ICON_SYNC "\xEF\x80\xA1"      /* F021 */
#define DIAL_ICON_WIFI "\xEF\x87\xAB"      /* F1EB */
#define DIAL_ICON_POWER "\xEF\x80\x91"     /* F011 */
#define DIAL_ICON_INFO "\xEF\x81\x9A"      /* F05A */
#define DIAL_ICON_THERMO "\xEF\x8B\x89"    /* F2C9 */
#define DIAL_ICON_OK "\xEF\x80\x8C"        /* F00C */
#define DIAL_ICON_WARN "\xEF\x81\xB1"      /* F071 */
#define DIAL_ICON_KEYBOARD "\xEF\x84\x9C" /* F11C */
#define DIAL_ICON_BULB "\xEF\x83\xAB"     /* F0EB */
#define DIAL_ICON_TIMER "\xEF\x8B\xB2"    /* F2F2 stopwatch */
/* ring cards only (dial_icons_22) */
#define DIAL_ICON_MOON "\xEF\x86\x86"      /* F186 */
#define DIAL_ICON_SUN "\xEF\x86\x85"       /* F185 */
#define DIAL_ICON_BLUETOOTH "\xEF\x8A\x93" /* F293 */
#define DIAL_ICON_LOCK "\xEF\x80\xA3"      /* F023 */
#define DIAL_ICON_PHONE "\xEF\x82\x95"     /* F095 */
#define DIAL_ICON_CALENDAR "\xEF\x84\xB3"  /* F133 */
#define DIAL_ICON_MAIL "\xEF\x83\xA0"      /* F0E0 */
#define DIAL_ICON_CHAT "\xEF\x81\xB5"      /* F075 */
#define DIAL_ICON_TRASH "\xEF\x8B\xAD"     /* F2ED */
#define DIAL_ICON_BELL "\xEF\x83\xB3"      /* F0F3 */
#define DIAL_ICON_BATTERY "\xEF\x89\x80"   /* F240 */

/* dial_icons_56 glyphs (also DIAL_ICON_SETTINGS/WIFI/LINK/SYNC/OK/BULB/TIMER) */
#define DIAL_I56_SCROLL "\xEF\x8C\xB8"  /* F338 */
#define DIAL_I56_MUSIC "\xEF\x80\x81"   /* F001 */
#define DIAL_I56_SLIDES "\xEF\x94\x9B"  /* F51B */
#define DIAL_I56_APPS "\xEF\x80\x8A"    /* F00A */
#define DIAL_I56_UNDO "\xEF\x83\xA2"    /* F0E2 */
#define DIAL_I56_REDO "\xEF\x80\x9E"    /* F01E */
#define DIAL_I56_PLAY "\xEF\x81\x8B"    /* F04B */
#define DIAL_I56_PAUSE "\xEF\x81\x8C"   /* F04C */
#define DIAL_I56_LEFT "\xEF\x81\x93"    /* F053 */
#define DIAL_I56_RIGHT "\xEF\x81\x94"   /* F054 */
#define DIAL_I56_BT "\xEF\x8A\x93"      /* F293 */
#define DIAL_I56_TRASH "\xEF\x8B\xAD"   /* F2ED */
#define DIAL_I56_LIST "\xEF\x80\xBA"    /* F03A */
#define DIAL_I56_PIN "\xEF\x8F\x85"     /* F3C5 */
#define DIAL_I56_BOLT "\xEF\x83\xA7"    /* F0E7 */
#define DIAL_I56_SEARCH "\xEF\x80\x82"  /* F002 */
#define DIAL_I56_SLIDERS "\xEF\x87\x9E" /* F1DE */
#define DIAL_I56_BELL "\xEF\x83\xB3"    /* F0F3 */
#define DIAL_I56_PHONE "\xEF\x82\x95"   /* F095 */
#define DIAL_I56_CLOSE "\xEF\x80\x8D"   /* F00D */
#define DIAL_I56_SUN "\xEF\x86\x85"      /* F185 */
#define DIAL_I56_CLOCK "\xEF\x80\x97"    /* F017 */
#define DIAL_I56_BATTERY "\xEF\x89\x80"  /* F240 */
#define DIAL_I56_CHIP "\xEF\x8B\x9B"     /* F2DB */
#define DIAL_I56_MOON "\xEF\x86\x86"     /* F186 */
#define DIAL_I56_POWER "\xEF\x80\x91"    /* F011 */
#define DIAL_I56_UNLOCK "\xEF\x82\x9C"   /* F09C */
#define DIAL_I56_SPEED "\xEF\x8F\xBD"    /* F3FD */
#define DIAL_I56_LEAF "\xEF\x81\xAC"     /* F06C */
#define DIAL_I56_BED "\xEF\x88\xB6"      /* F236 */
#define DIAL_I56_INFO "\xEF\x81\x9A"     /* F05A */
#define DIAL_I56_DOWNLOAD "\xEF\x80\x99" /* F019 */
#define DIAL_I56_CHART "\xEF\x82\x80"    /* F080 */
#define DIAL_I56_SHIELD "\xEF\x8F\xAD"   /* F3ED */
#define DIAL_I56_ROTATE "\xEF\x8B\xB1"   /* F2F1 */
#define DIAL_I56_HAND "\xEF\x89\x96"     /* F256 */

/* Small glyphs in dial_font_20 (besides the LV_SYMBOL_* set). */
#define DIAL_SYM_BULB "\xEF\x83\xAB"   /* F0EB lightbulb */
#define DIAL_SYM_THERMO "\xEF\x8B\x89" /* F2C9 thermometer */
#define DIAL_SYM_LOCK "\xEF\x80\xA3"   /* F023 lock */
#define DIAL_SYM_SHIELD "\xEF\x8F\xAD" /* F3ED shield */
#define DIAL_SYM_PLUG "\xEF\x87\xA6"   /* F1E6 plug */
#define DIAL_SYM_DOOR "\xEF\x94\xAB"   /* F52B door open */
#define DIAL_SYM_MAGIC "\xEF\x83\x90"  /* F0D0 magic (scene) */
#define DIAL_SYM_DROP "\xEF\x81\x83"   /* F043 tint (water) */

/* Palette (dark, high contrast for a small round screen). */
#define DIAL_COLOR_BG lv_color_hex(0x07090D)
#define DIAL_COLOR_SURFACE lv_color_hex(0x161B24)
#define DIAL_COLOR_TEXT lv_color_hex(0xF2F5FA)
#define DIAL_COLOR_MUTED lv_color_hex(0x8A94A6)
#define DIAL_COLOR_ACCENT lv_color_hex(0x4AA3FF)
#define DIAL_COLOR_OK lv_color_hex(0x3DDC97)
#define DIAL_COLOR_WARN lv_color_hex(0xFFB547)
#define DIAL_COLOR_BAD lv_color_hex(0xFF5D6C)

typedef struct {
    int lcd_pclk_mhz;   /* 40 measured on the bench */
    bool rotate180;
    uint8_t brightness; /* 0..100, faded in after the first frame */
    uint8_t knob_divisor; /* knob pulses per UI step (sensitivity), 0 = 1 */
} dial_ui_cfg_t;

/* Starts display, touch, knob, haptics and the UI task. `build` runs once in
 * the UI task (lock held) to create the first screen. */
esp_err_t dial_ui_start(const dial_ui_cfg_t *cfg, void (*build)(void));

void dial_ui_lock(void);
void dial_ui_unlock(void);

typedef void (*dial_knob_cb_t)(int steps);
void dial_ui_set_knob_cb(dial_knob_cb_t cb);

void dial_ui_set_brightness(uint8_t pct);
/* Knob sensitivity: how many knob pulses make one UI step (1 = most sensitive). */
void dial_ui_set_knob_divisor(int pulses_per_step);
/* Knob feel (0 off .. 3 forte): a fast turn spins a flywheel that speeds the
 * list up and keeps it going after the hand lets go; a slow turn stays exact. */
void dial_ui_set_knob_accel(int accel);
/* What the knob drives now (knob_dyn.h kd_mode_t): KD_FREE lists and menus,
 * KD_VALUE a value being set (no coast), KD_PRECISE one step per detent.
 * The shell sets KD_FREE on every app change. UI task only. */
void dial_ui_set_knob_mode(int mode);
/* Stop a coast now (screen change). UI task only. */
void dial_ui_knob_stop(void);
/* Turn display and touch upside down (applied before the next frame). */
void dial_ui_set_rotate180(bool on);
/* LCD pixel clock, 40 or 80 MHz, switched between frames. */
void dial_ui_set_lcd_mhz(int mhz);
int dial_ui_lcd_mhz(void);
bool dial_ui_rotate180(void);
/* Panel sleep while the screen is off (applied between frames; waking takes ~10 ms). */
void dial_ui_set_panel_sleep(bool on);
uint8_t dial_ui_brightness(void);

/* Idle handling (the policy lives in the app):
 *  - last input: time of the last knob pulse or touch press (esp_timer us);
 *  - backlight override: -1 = the user brightness, else 0..100 (dim, clock,
 *    off), faded unless `fade` is false (waking up is instant);
 *  - wake gate: while armed, every knob pulse and touch goes to `cb` (in the
 *    UI task, lock held) instead of the UI, and does not count as input;
 *    the app disarms it once the screen is unlocked. A touch held across the
 *    unlock stays hidden from the UI until the finger lifts. */
typedef enum { DIAL_WAKE_KNOB, DIAL_WAKE_TOUCH_DOWN, DIAL_WAKE_TOUCH_UP } dial_wake_ev_t;
typedef void (*dial_wake_cb_t)(dial_wake_ev_t ev, int pulses);
int64_t dial_ui_last_input_us(void);
/* Upper limit for the backlight whatever asks (low battery); 100 = none. */
void dial_ui_set_backlight_cap(uint8_t pct);
/* Backlight level on the panel right now, 0..100 (fades included). */
uint8_t dial_ui_backlight_shown(void);
void dial_ui_set_backlight_override(int pct, bool fade);
void dial_ui_arm_wake_gate(dial_wake_cb_t cb);
void dial_ui_disarm_wake_gate(void);

/* True once the first frame reached the panel (used by the OTA health check). */
bool dial_ui_frame_ok(void);
/* Frames flushed and average render+flush time of the last second. */
void dial_ui_perf(uint32_t *fps, uint32_t *frame_ms);
/* Knob step -> end of the flush that shows it, over the last 32 turns.
 * Returns false until the knob has been turned. */
bool dial_ui_knob_latency(uint32_t *p50_us, uint32_t *p95_us);
/* Event -> pixel: an app that just drew an outside event (a Home Assistant
 * change) passes the time the event arrived (esp_timer µs, UI lock held);
 * the end of the next flush closes the sample. Last 64 samples. */
void dial_ui_mark_event(int64_t t_us);
bool dial_ui_event_latency(uint32_t *p50_us, uint32_t *p95_us, uint32_t *count);
/* esp_timer time (µs since the app started) when the first frame reached the panel; 0 before. */
int64_t dial_ui_first_frame_us(void);

#ifdef __cplusplus
}
#endif
