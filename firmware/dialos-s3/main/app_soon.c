/* Apps that arrive in later phases: shown in the launcher with what is coming. */
#include "ui.h"

typedef struct {
    const char *when;
    const char *what;
} soon_t;

static void soon_open(lv_obj_t *scr, const dial_app_t *a, const soon_t *s)
{
    lv_color_t c = lv_color_hex(a->color);
    lv_obj_t *icon = ui_label(scr, &dial_icons_64, c, a->icon);
    lv_obj_align(icon, LV_ALIGN_CENTER, 0, -64);
    lv_obj_t *name = ui_label(scr, &dial_font_28, DIAL_COLOR_TEXT, a->name);
    lv_obj_align(name, LV_ALIGN_CENTER, 0, 8);
    lv_obj_t *when = ui_label(scr, &dial_font_20, c, s->when);
    lv_obj_align(when, LV_ALIGN_CENTER, 0, 44);
    lv_obj_t *what = ui_label(scr, &dial_font_16, DIAL_COLOR_MUTED, s->what);
    lv_obj_set_width(what, 250);
    lv_label_set_long_mode(what, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_align(what, LV_ALIGN_CENTER, 0, 92);
}

#define SOON_APP(id, nm, sub, ic, col, when_, what_)                                   \
    static const soon_t id##_soon = {when_, what_};                                    \
    static void id##_open(lv_obj_t *scr);                                              \
    const dial_app_t id = {.name = nm, .subtitle = sub, .icon = ic, .color = col,      \
                           .open = id##_open};                                         \
    static void id##_open(lv_obj_t *scr) { soon_open(scr, &id, &id##_soon); }

SOON_APP(app_casa_araruama, "Casa Araruama", "Home Assistant", DIAL_ICON_HOME, 0xF59E0B,
         "Em breve - Fase 2", "Luzes, clima, cenas e alarme com confirmação.")
SOON_APP(app_casa_sp, "Casa São Paulo", "Home Assistant", DIAL_ICON_HOME, 0x14B8A6,
         "Em breve - Fase 2", "Mesmo motor HA, outra casa e outro token.")
SOON_APP(app_zprobe, "ZProbe", "Zigbee sniffer", DIAL_ICON_PROBE, 0x8B5CF6,
         "Em breve - Fase 3", "O ZigProbe do Cardputer, no Dial, via ESP-NOW.")
SOON_APP(app_survey, "Dual Survey", "com o Cardputer", DIAL_ICON_CHART, 0xEC4899,
         "Em breve - Fase 4", "Varredura de RF em dupla com o Cardputer.")
SOON_APP(app_thnow, "TH-NOW", "sensores ESP-NOW", DIAL_ICON_THERMO, 0x06B6D4,
         "Em breve - Fase 4", "Temperatura e umidade dos sensores ESP-NOW.")
