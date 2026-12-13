/* Ajustes: brilho no knob (anel em volta da tela), salvo ao sair. */
#include "settings.h"
#include "ui.h"

static lv_obj_t *s_arc, *s_val;

static void refresh(void)
{
    uint8_t b = dial_ui_brightness();
    lv_arc_set_value(s_arc, b);
    lv_label_set_text_fmt(s_val, "%u", b);
}

static void on_knob(int steps)
{
    int b = dial_ui_brightness() + steps * 3;
    if (b < 3) b = 3;
    if (b > 100) b = 100;
    if (b != dial_ui_brightness()) dial_haptic_play(DIAL_HAPTIC_TICK);
    dial_ui_set_brightness((uint8_t)b);
    refresh();
}

static void arc_cb(lv_event_t *e)
{
    int v = lv_arc_get_value(s_arc);
    dial_ui_set_brightness((uint8_t)(v < 3 ? 3 : v));
    refresh();
}

static void open(lv_obj_t *scr)
{
    s_arc = lv_arc_create(scr);
    lv_obj_set_size(s_arc, 330, 330);
    lv_obj_center(s_arc);
    lv_arc_set_range(s_arc, 0, 100);
    /* Open at the top, where the back button is; fills clockwise like the knob. */
    lv_arc_set_rotation(s_arc, 270);
    lv_arc_set_bg_angles(s_arc, 32, 328);
    lv_obj_set_style_arc_width(s_arc, 16, LV_PART_MAIN);
    lv_obj_set_style_arc_width(s_arc, 16, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(s_arc, DIAL_COLOR_SURFACE, LV_PART_MAIN);
    lv_obj_set_style_arc_color(s_arc, DIAL_COLOR_WARN, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(s_arc, DIAL_COLOR_TEXT, LV_PART_KNOB);
    lv_obj_set_style_pad_all(s_arc, 2, LV_PART_KNOB);
    lv_obj_add_event_cb(s_arc, arc_cb, LV_EVENT_VALUE_CHANGED, NULL);

    lv_obj_t *t = ui_label(scr, &dial_font_20, DIAL_COLOR_MUTED, "Brilho");
    lv_obj_align(t, LV_ALIGN_CENTER, 0, -62);
    s_val = ui_label(scr, &dial_font_56, DIAL_COLOR_TEXT, "");
    lv_obj_align(s_val, LV_ALIGN_CENTER, 0, 0);
    lv_obj_t *h = ui_label(scr, &dial_font_16, DIAL_COLOR_MUTED, "gire o knob");
    lv_obj_align(h, LV_ALIGN_CENTER, 0, 56);
    refresh();
}

static void close(void)
{
    settings_set_u8("bright", dial_ui_brightness());
}

const dial_app_t app_settings = {.name = "Ajustes", .subtitle = "brilho", .icon = DIAL_ICON_SETTINGS,
                                 .color = 0x64748B, .open = open, .on_knob = on_knob, .close = close};
