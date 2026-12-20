/*
 * Lanterna: the whole screen white (or red, which keeps the eyes used to
 * the dark). Knob = brightness (the level shows as segments around the
 * ring), tap = white / red. The screen stays on while it is open; leaving
 * gives the normal brightness back.
 */
#include "idle.h"
#include "settings.h"
#include "knob_dyn.h"
#include "ui.h"

#define C_LIGHT 0xFDE68A
#define SEGS 20

static lv_obj_t *s_scr, *s_seg[SEGS];
static int s_level; /* 5..100 */
static bool s_red;

static void paint(void)
{
    if (!s_scr) return;
    lv_obj_set_style_bg_color(s_scr, s_red ? lv_color_hex(0xFF1A1A) : lv_color_white(), 0);
    int lit = s_level * SEGS / 100;
    for (int i = 0; i < SEGS; i++)
        ui_ring_seg_style(s_seg[i], i < lit ? 10 : 6, s_red ? lv_color_hex(0x7F1010) : lv_color_hex(0xB8BEC8),
                          i < lit ? LV_OPA_COVER : LV_OPA_40);
    dial_ui_set_backlight_override(s_level, false);
}

static void tap_cb(lv_event_t *e)
{
    s_red = !s_red;
    settings_set_u8("lanr", s_red);
    dial_haptic_play(DIAL_HAPTIC_CLICK);
    paint();
}

static void light_open(lv_obj_t *scr)
{
    dial_ui_set_knob_mode(KD_VALUE); /* brightness: no coast */
    s_scr = scr;
    uint8_t l = settings_get_u8("lanb", 100);
    s_level = l >= 5 && l <= 100 ? l : 100;
    s_red = settings_get_u8("lanr", 0);
    lv_obj_t *v = lv_obj_create(scr);
    lv_obj_remove_style_all(v);
    lv_obj_set_size(v, 360, 360);
    lv_obj_center(v);
    lv_obj_move_to_index(v, 0); /* under the back button */
    lv_obj_set_scrollable(v, false);
    lv_obj_set_clickable(v, true);
    lv_obj_add_event_cb(v, tap_cb, LV_EVENT_SHORT_CLICKED, NULL);
    for (int i = 0; i < SEGS; i++) s_seg[i] = ui_ring_seg(v, i, SEGS, 6, DIAL_COLOR_SURFACE, LV_OPA_COVER);
    idle_keep_awake(true);
    paint();
}

static void light_knob(int steps)
{
    int l = s_level + steps * 5;
    if (l < 5) l = 5;
    if (l > 100) l = 100;
    if (l == s_level) return;
    s_level = l;
    dial_haptic_play(DIAL_HAPTIC_TICK_60);
    paint();
}

static void light_close(void)
{
    settings_set_u8("lanb", (uint8_t)s_level);
    idle_keep_awake(false);
    dial_ui_set_backlight_override(-1, false);
    s_scr = NULL;
}

const dial_app_t app_lanterna = {.name = "Lanterna",
                                 .subtitle = "branca ou vermelha",
                                 .icon = DIAL_ICON_BULB,
                                 .color = C_LIGHT,
                                 .open = light_open,
                                 .on_knob = light_knob,
                                 .close = light_close};
