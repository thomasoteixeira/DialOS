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
    bool (*back)(void);         /* optional: true = handled inside the app (e.g. close an editor) */
} dial_app_t;

extern const dial_app_t app_casa_araruama, app_casa_sp, app_zprobe, app_survey, app_thnow;
extern const dial_app_t app_settings;

/* Knob sensitivity setting (Ajustes): level 1..5 and the matching divisor. */
uint8_t ajustes_knob_level(void);
int ajustes_knob_divisor(uint8_t level);

void ui_shell_build(void);  /* creates the launcher (dial_ui_start build hook) */
void ui_shell_back(void);   /* close the open app, back to the launcher */
void ui_shell_close(void);  /* close the open app now (its back handler is not asked) */
const dial_app_t *ui_shell_app(void); /* the open app, or NULL */
bool ui_shell_busy(void);   /* an update is on screen: keep it awake */

/* Wi-Fi setup screen (QR code for the iPhone), ui_wifi.c */
void ui_wifi_build(void);
void ui_wifi_open(void); /* Ajustes > Wi-Fi: open the setup network now */
bool ui_wifi_visible(void);

/* Helpers shared by apps. */
lv_obj_t *ui_label(lv_obj_t *parent, const lv_font_t *font, lv_color_t color, const char *text);
lv_obj_t *ui_button(lv_obj_t *parent, const char *text, lv_color_t bg, lv_event_cb_t cb);
void ui_toast(const char *text);
