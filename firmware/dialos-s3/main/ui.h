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

extern const dial_app_t app_casa_araruama, app_casa_sp, app_zprobe, app_mesa, app_timer, app_lanterna;
extern const dial_app_t app_settings;

/* Knob sensitivity setting (Ajustes): level 1..5 and the matching divisor. */
uint8_t ajustes_knob_level(void);
int ajustes_knob_divisor(uint8_t level);
uint8_t ajustes_knob_accel(void);   /* 0..3 */
uint8_t ajustes_knob_inertia(void); /* 0..3 */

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

/* Ring menus (ui_ring.c): choices as square segments around the border, the
   focused one grown, its icon/name/line in the centre. The pattern for app
   menus and sub-menus. LVGL angles: 0° = 3 o'clock, clockwise; the ring runs
   from 300° over 300°, leaving the top for the back button. */
#define UI_RING_START 300
#define UI_RING_SPAN 300
#define UI_RING_SIZE 344
#define UI_RING_MAX 24

typedef struct {
    const char *icon; /* a DIAL_I56_* / dial_icons_56 glyph */
    const char *name;
    uint32_t color;
} ui_ring_item_t;

typedef struct {
    lv_obj_t *root, *seg[UI_RING_MAX], *hero, *title, *sub, *status_row, *dot, *status, *gear;
    const ui_ring_item_t *items;
    int n, focus;
    void (*on_open)(int i);
    void (*on_gear)(void);
} ui_ring_menu_t;

/* Build into `parent`. on_gear != NULL adds the settings pill at the bottom;
   then the status row takes the place of the sub line. */
void ui_ring_menu(ui_ring_menu_t *m, lv_obj_t *parent, const ui_ring_item_t *items, int n, int focus,
                  void (*on_open)(int i), void (*on_gear)(void));
bool ui_ring_menu_knob(ui_ring_menu_t *m, int steps); /* true if the focus moved */
void ui_ring_menu_focus(ui_ring_menu_t *m, int i);
void ui_ring_menu_sub(ui_ring_menu_t *m, const char *text, lv_color_t c);
void ui_ring_menu_status(ui_ring_menu_t *m, lv_color_t dot, const char *text); /* NULL/"" hides it */

/* Lower level, for views whose ring shows data (Interferência, Ao vivo...). */
void ui_ring_angles(int i, int n, int *a0, int *a1);
lv_obj_t *ui_ring_seg(lv_obj_t *parent, int i, int n, int width, lv_color_t c, lv_opa_t opa);
void ui_ring_seg_style(lv_obj_t *seg, int width, lv_color_t c, lv_opa_t opa);
int ui_ring_hit(lv_obj_t *obj, int n); /* segment under the last touch, -1 = centre or gap */
lv_obj_t *ui_hero(lv_obj_t *parent, int size, uint32_t color, const lv_font_t *font, const char *icon);
void ui_hero_set(lv_obj_t *hero, uint32_t color, const char *icon);
lv_obj_t *ui_round_button(lv_obj_t *parent, int size, const lv_font_t *font, const char *icon);
