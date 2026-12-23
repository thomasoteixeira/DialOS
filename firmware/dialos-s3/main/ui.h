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
    int (*depth)(void);         /* optional: screens deep (1 = the app's first); dots by the ‹ */
} dial_app_t;

extern const dial_app_t app_casa_araruama, app_casa_sp, app_zprobe, app_mesa, app_timer, app_lanterna;
extern const dial_app_t app_settings;

/* Knob sensitivity setting (Ajustes): level 1..5 and the matching divisor. */
uint8_t ajustes_knob_level(void);
int ajustes_knob_divisor(uint8_t level);
uint8_t ajustes_knob_accel(void);   /* 0..3 */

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
/* A one-line label that ends in "..." when too long: once its text has stayed
 * the same for 1 s it scrolls instead (back to "..." when the text changes).
 * Set its text only when it changes, or the scroll starts over. */
void ui_marquee(lv_obj_t *label);
/* Set only on a real change (a restyle restarts a scroll). */
void ui_text_color(lv_obj_t *o, lv_color_t c);
void ui_text_font(lv_obj_t *o, const lv_font_t *f);
void ui_width(lv_obj_t *o, int32_t w);
lv_obj_t *ui_button(lv_obj_t *parent, const char *text, lv_color_t bg, lv_event_cb_t cb);
void ui_toast(const char *text);

/* Ring menus (ui_ring.c, docs/13): choices as cards around the border, the
   focused one in the centre. The pattern for every menu. LVGL angles: 0° = 3 o'clock, clockwise; the ring runs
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

/* The centre band (docs/13 §1.5): hints and status, below the core, shown only
   while the ring is collapsed. */
#define UI_BAND_Y 118
#define UI_BAND_W 172
#define UI_RING_COLLAPSE_MS 2500

typedef struct {
    lv_obj_t *root, *icon[UI_RING_MAX], *hero, *title, *sub, *status_row, *dot, *status;
    ui_ring_item_t items[UI_RING_MAX];
    int n, focus, gear_at; /* gear_at: index of the "Opções" card, -1 none */
    int t;                 /* 0 collapsed .. 1000 open */
    bool status_on;
    lv_timer_t *collapse;
    void (*on_open)(int i);
    void (*on_gear)(void);
} ui_ring_menu_t;

/* Build into `parent`: cards around the edge (icon inside), the focused one in
   the centre. The ring opens on input and collapses to a line 1.2 s later; a
   tap on a collapsed card only opens it. on_gear != NULL adds an "Opções" card
   at the end. */
void ui_ring_menu(ui_ring_menu_t *m, lv_obj_t *parent, const ui_ring_item_t *items, int n, int focus,
                  void (*on_open)(int i), void (*on_gear)(void));
bool ui_ring_menu_knob(ui_ring_menu_t *m, int steps); /* true if the focus moved */
void ui_ring_menu_focus(ui_ring_menu_t *m, int i);
bool ui_ring_menu_on_gear(const ui_ring_menu_t *m);
void ui_ring_menu_set_color(ui_ring_menu_t *m, int i, uint32_t color); /* a card's state changed */ /* the focus is on the "Opções" card */
void ui_ring_menu_sub(ui_ring_menu_t *m, const char *text, lv_color_t c);
void ui_ring_menu_status(ui_ring_menu_t *m, lv_color_t dot, const char *text); /* NULL/"" hides it; band only */
void ui_ring_menu_status_text(ui_ring_menu_t *m, const char *text); /* the same without the dot */

/* Reading block (docs/13 §1.5): a scrolling column of text, UI_READ_W wide,
   between the back button and the bottom, fading at both ends. Children are
   labels at most UI_READ_W wide; end with ui_reading_end() (room to scroll). */
#define UI_READ_W 216
lv_obj_t *ui_reading(lv_obj_t *parent, int pad_row);
void ui_reading_end(lv_obj_t *l);

/* Lower level, for views whose ring shows data (Interferência, Ao vivo...). */
void ui_ring_angles(int i, int n, int *a0, int *a1);
lv_obj_t *ui_ring_seg(lv_obj_t *parent, int i, int n, int width, lv_color_t c, lv_opa_t opa);
void ui_ring_seg_style(lv_obj_t *seg, int width, lv_color_t c, lv_opa_t opa);
int ui_ring_hit(lv_obj_t *obj, int n); /* segment under the last touch, -1 = centre or gap */
lv_obj_t *ui_hero(lv_obj_t *parent, int size, uint32_t color, const lv_font_t *font, const char *icon);
void ui_hero_set(lv_obj_t *hero, uint32_t color, const char *icon);
lv_obj_t *ui_round_button(lv_obj_t *parent, int size, const lv_font_t *font, const char *icon);
