/*
 * DialOS shell: launcher, app lifecycle, OTA overlay.
 * All functions run in the UI task with the LVGL lock held.
 */
#pragma once
#include "dial_bsp.h"
#include "dial_ui.h"

typedef struct {
    const char *name;
    const char *subtitle;
    const char *icon;
    uint32_t color;
    /* Build the app into `scr` (a fresh screen with the back button). */
    void (*open)(lv_obj_t *scr);
    void (*on_knob)(int steps); /* optional */
    void (*tick)(void);         /* optional, every 500 ms while open */
    void (*close)(void);        /* optional, before the screen is deleted */
} dial_app_t;

extern const dial_app_t app_casa_araruama, app_casa_sp, app_zprobe, app_survey, app_thnow;
extern const dial_app_t app_dialcore, app_system, app_settings;

void ui_shell_build(void);  /* creates the launcher (dial_ui_start build hook) */
void ui_shell_back(void);   /* close the open app, back to the launcher */

/* Helpers shared by apps. */
lv_obj_t *ui_label(lv_obj_t *parent, const lv_font_t *font, lv_color_t color, const char *text);
lv_obj_t *ui_button(lv_obj_t *parent, const char *text, lv_color_t bg, lv_event_cb_t cb);
void ui_toast(const char *text);
