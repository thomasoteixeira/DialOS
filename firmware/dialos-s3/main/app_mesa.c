/*
 * Mesa: the Dial as a desk companion for the iPad / iPhone over Bluetooth
 * (BLE HID on DialCore, comp.c / link.c). No app on the iPad: it sees a
 * mouse, a keyboard and media keys called "Dial".
 *
 *   mode (tap the name to change)   knob                     tap in the middle
 *   Rolar                           scroll wheel             -
 *   Volume                          volume - / +             play / pause
 *   Faixas                          previous / next track    play / pause
 *   Slides                          ← / →                    →
 *   Apps                            ⌘Tab / ⌘⇧Tab (⌘ held)    choose (release ⌘)
 *   Desfazer                        ⌘Z / ⇧⌘Z                 -
 *
 * The status line at the bottom opens the options: Bluetooth on/off, the
 * knob feel (dentado: a tick per step; liso: none while scrolling) and
 * forgetting the paired devices.
 */
#include <stdio.h>
#include <string.h>

#include "bus.h"
#include "comp.h"
#include "esp_timer.h"
#include "link.h"
#include "settings.h"
#include "ui.h"

#define C_MESA 0x38BDF8

enum { M_SCROLL, M_VOLUME, M_TRACKS, M_SLIDES, M_APPS, M_UNDO, M_N };
static const char *const s_mode_name[M_N] = {"Rolar", "Volume", "Faixas", "Slides", "Apps", "Desfazer"};
static const char *const s_mode_hint[M_N] = {
    "gire para rolar",
    "gire: volume\ntoque: play/pausa",
    "gire: faixa\ntoque: play/pausa",
    "gire: ← →\ntoque: próximo",
    "gire: trocar de app\ntoque: escolher",
    "gire ←: desfaz\ngire →: refaz",
};

/* HID usages */
#define K_TAB 0x2B
#define K_RIGHT 0x4F
#define K_LEFT 0x50
#define K_Z 0x1D
#define MOD_SHIFT 0x02
#define MOD_GUI 0x08
#define CC_PLAY 0x00CD
#define CC_NEXT 0x00B5
#define CC_PREV 0x00B6
#define CC_VOL_UP 0x00E9
#define CC_VOL_DOWN 0x00EA

static lv_obj_t *s_scr, *s_main, *s_opts;
static lv_obj_t *s_mode, *s_title, *s_hint, *s_status, *s_status_dot;
static lv_obj_t *s_v_bt, *s_v_feel;
static int s_m;
static bool s_smooth;
static int64_t s_cmd_t; /* Apps: last ⌘Tab, ⌘ is released after a pause */
static bool s_cmd_held;
static bus_sub_t s_sub;

static void release_cmd(void)
{
    if (!s_cmd_held) return;
    s_cmd_held = false;
    link_hid_key(0, 0, false);
}

static bool ready(void)
{
    return comp_enabled() && link_hid_state().state == DL_HID_READY;
}

static void refresh(void)
{
    if (!s_main) return;
    lv_label_set_text_fmt(s_mode, "%s  " LV_SYMBOL_RIGHT, s_mode_name[s_m]);
    lv_label_set_text(s_title, s_mode_name[s_m]);
    lv_label_set_text(s_hint, s_mode_hint[s_m]);
    dl_hid_state_t st = link_hid_state();
    const char *t;
    lv_color_t c;
    if (!link_alive()) {
        t = "DialCore não responde", c = DIAL_COLOR_BAD;
    } else if (!comp_enabled()) {
        t = "Bluetooth desligado: toque", c = DIAL_COLOR_MUTED;
    } else if (st.state == DL_HID_READY) {
        t = "Conectado", c = DIAL_COLOR_OK;
    } else if (st.state == DL_HID_CONNECTED) {
        t = "Pareando...", c = DIAL_COLOR_WARN;
    } else if (st.bonds) {
        t = "Esperando o iPad/iPhone", c = DIAL_COLOR_WARN;
    } else {
        t = "No iPad: Bluetooth > \"Dial\"", c = DIAL_COLOR_WARN;
    }
    lv_label_set_text(s_status, t);
    lv_obj_set_style_bg_color(s_status_dot, c, 0);
    if (s_v_bt) lv_label_set_text(s_v_bt, comp_enabled() ? "ligado" : "desligado");
    if (s_v_feel) lv_label_set_text(s_v_feel, s_smooth ? "liso" : "dentado");
}

static void tick_haptic(void)
{
    if (s_m == M_SCROLL && s_smooth) return;
    dial_haptic_play(DIAL_HAPTIC_TICK_60);
}

/* ------------------------------------------------------------ input */

static void mesa_knob(int steps)
{
    if (s_opts || !steps) return;
    if (!ready()) {
        ui_toast(comp_enabled() ? "iPad/iPhone não conectado" : "Bluetooth desligado");
        return;
    }
    int dir = steps > 0 ? 1 : -1;
    int n = steps * dir;
    switch (s_m) {
    case M_SCROLL: {
        /* clockwise = down the page; a quick turn scrolls further */
        int w = steps * (n >= 3 ? 3 : 1);
        if (w > 127) w = 127;
        if (w < -127) w = -127;
        link_hid_mouse((int8_t)-w, 0);
        break;
    }
    case M_VOLUME:
        for (int i = 0; i < n && i < 4; i++) link_hid_consumer(dir > 0 ? CC_VOL_UP : CC_VOL_DOWN);
        break;
    case M_TRACKS: link_hid_consumer(dir > 0 ? CC_NEXT : CC_PREV); break;
    case M_SLIDES: link_hid_key(0, dir > 0 ? K_RIGHT : K_LEFT, false); break;
    case M_APPS:
        for (int i = 0; i < n && i < 3; i++) link_hid_key(MOD_GUI | (dir < 0 ? MOD_SHIFT : 0), K_TAB, true);
        s_cmd_held = true;
        s_cmd_t = esp_timer_get_time();
        break;
    case M_UNDO: link_hid_key(MOD_GUI | (dir > 0 ? MOD_SHIFT : 0), K_Z, false); break;
    default: break;
    }
    tick_haptic();
}

static void center_tap(lv_event_t *e)
{
    if (!ready()) return;
    switch (s_m) {
    case M_VOLUME:
    case M_TRACKS: link_hid_consumer(CC_PLAY); break;
    case M_SLIDES: link_hid_key(0, K_RIGHT, false); break;
    case M_APPS: release_cmd(); break;
    default: return;
    }
    dial_haptic_play(DIAL_HAPTIC_CLICK);
}

static void mode_tap(lv_event_t *e)
{
    release_cmd();
    s_m = (s_m + 1) % M_N;
    settings_set_u8("mesam", (uint8_t)s_m);
    dial_haptic_play(DIAL_HAPTIC_TICK);
    refresh();
}

/* ------------------------------------------------------------ options */

static void build_main(void);

static void opts_close(void)
{
    if (s_opts) {
        lv_obj_delete(s_opts);
        s_opts = NULL;
        s_v_bt = s_v_feel = NULL;
    }
    lv_obj_set_hidden(s_main, false);
    refresh();
}

static void bt_cb(lv_event_t *e)
{
    comp_set(!comp_enabled());
    refresh();
}

static void feel_cb(lv_event_t *e)
{
    s_smooth = !s_smooth;
    settings_set_u8("mesal", s_smooth);
    refresh();
}

static void forget_cb(lv_event_t *e)
{
    comp_forget();
    ui_toast("Pareamentos apagados. No iPad: Esquecer \"Dial\"");
}

static void back_cb(lv_event_t *e)
{
    opts_close();
}

static lv_obj_t *opt_row(lv_obj_t *p, const char *key, lv_event_cb_t cb)
{
    lv_obj_t *b = lv_button_create(p);
    lv_obj_set_size(b, 250, 50);
    lv_obj_set_style_bg_color(b, DIAL_COLOR_SURFACE, 0);
    lv_obj_set_style_radius(b, 25, 0);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_set_style_pad_hor(b, 18, 0);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *k = ui_label(b, &dial_font_16, DIAL_COLOR_TEXT, key);
    lv_obj_align(k, LV_ALIGN_LEFT_MID, 0, 0);
    lv_obj_t *v = ui_label(b, &dial_font_16, lv_color_hex(C_MESA), "");
    lv_obj_align(v, LV_ALIGN_RIGHT_MID, 0, 0);
    return v;
}

static void status_tap(lv_event_t *e)
{
    if (!comp_enabled()) { /* off: the tap turns it on */
        comp_set(true);
        refresh();
        return;
    }
    lv_obj_set_hidden(s_main, true);
    s_opts = lv_obj_create(s_scr);
    lv_obj_remove_style_all(s_opts);
    lv_obj_set_size(s_opts, 360, 360);
    lv_obj_center(s_opts);
    lv_obj_move_to_index(s_opts, 0);
    lv_obj_set_flex_flow(s_opts, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(s_opts, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(s_opts, 10, 0);
    s_v_bt = opt_row(s_opts, "Bluetooth", bt_cb);
    s_v_feel = opt_row(s_opts, "Knob", feel_cb);
    opt_row(s_opts, "Esquecer aparelhos", forget_cb);
    opt_row(s_opts, LV_SYMBOL_LEFT "  Voltar", back_cb);
    refresh();
}

/* ------------------------------------------------------------ screen */

static void build_main(void)
{
    s_main = lv_obj_create(s_scr);
    lv_obj_remove_style_all(s_main);
    lv_obj_set_size(s_main, 360, 360);
    lv_obj_center(s_main);
    lv_obj_move_to_index(s_main, 0); /* under the back button */
    lv_obj_set_scrollable(s_main, false);

    /* the middle: a big round pad for the tap action */
    lv_obj_t *pad = lv_button_create(s_main);
    lv_obj_set_size(pad, 190, 190);
    lv_obj_align(pad, LV_ALIGN_CENTER, 0, 16);
    lv_obj_set_style_radius(pad, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(pad, DIAL_COLOR_SURFACE, 0);
    lv_obj_set_style_shadow_width(pad, 0, 0);
    lv_obj_set_style_border_color(pad, lv_color_hex(C_MESA), 0);
    lv_obj_set_style_border_width(pad, 2, 0);
    lv_obj_set_style_border_opa(pad, LV_OPA_40, 0);
    lv_obj_add_event_cb(pad, center_tap, LV_EVENT_CLICKED, NULL);
    s_title = ui_label(pad, &dial_font_28, DIAL_COLOR_TEXT, "");
    lv_obj_align(s_title, LV_ALIGN_CENTER, 0, -16);
    s_hint = ui_label(pad, &dial_font_16, DIAL_COLOR_MUTED, "");
    lv_obj_set_width(s_hint, 170);
    lv_obj_set_style_text_align(s_hint, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(s_hint, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_align(s_hint, LV_ALIGN_CENTER, 0, 26);

    /* mode pill on top (under the back button row) */
    lv_obj_t *mb = lv_button_create(s_main);
    lv_obj_set_size(mb, LV_SIZE_CONTENT, 36);
    lv_obj_set_style_pad_hor(mb, 16, 0);
    lv_obj_set_style_radius(mb, 18, 0);
    lv_obj_set_style_bg_color(mb, lv_color_hex(C_MESA), 0);
    lv_obj_set_style_shadow_width(mb, 0, 0);
    lv_obj_align(mb, LV_ALIGN_TOP_MID, 0, 62);
    lv_obj_add_event_cb(mb, mode_tap, LV_EVENT_CLICKED, NULL);
    s_mode = ui_label(mb, &dial_font_16, DIAL_COLOR_BG, "");
    lv_obj_center(s_mode);

    /* status at the bottom: tap = options (or turn Bluetooth on) */
    lv_obj_t *sb = lv_button_create(s_main);
    lv_obj_set_size(sb, 250, 36);
    lv_obj_set_style_radius(sb, 18, 0);
    lv_obj_set_style_bg_opa(sb, LV_OPA_TRANSP, 0);
    lv_obj_set_style_shadow_width(sb, 0, 0);
    lv_obj_align(sb, LV_ALIGN_BOTTOM_MID, 0, -30);
    lv_obj_add_event_cb(sb, status_tap, LV_EVENT_CLICKED, NULL);
    s_status_dot = lv_obj_create(sb);
    lv_obj_remove_style_all(s_status_dot);
    lv_obj_set_size(s_status_dot, 10, 10);
    lv_obj_set_style_radius(s_status_dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(s_status_dot, LV_OPA_COVER, 0);
    s_status = ui_label(sb, &dial_font_16, DIAL_COLOR_TEXT, "");
    lv_obj_set_flex_flow(sb, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(sb, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(sb, 8, 0);
}

static void on_hid(uint8_t d, uint8_t id, const void *data, size_t len, void *arg)
{
    refresh();
}

static void mesa_open(lv_obj_t *scr)
{
    s_scr = scr;
    uint8_t m = settings_get_u8("mesam", M_SCROLL);
    s_m = m < M_N ? m : M_SCROLL;
    s_smooth = settings_get_u8("mesal", 0);
    s_opts = NULL;
    s_v_bt = s_v_feel = NULL;
    build_main();
    s_sub = bus_on_ui(BUS_LINK, 0, on_hid, NULL);
    refresh();
}

static void mesa_tick(void)
{
    /* Apps: ⌘ comes up a moment after the last turn, choosing that app */
    if (s_cmd_held && esp_timer_get_time() - s_cmd_t > 900000) release_cmd();
    refresh();
}

static bool mesa_back(void)
{
    if (!s_opts) return false;
    opts_close();
    return true;
}

static void mesa_close(void)
{
    release_cmd();
    bus_off(&s_sub);
    s_main = s_opts = NULL;
    s_v_bt = s_v_feel = NULL;
}

const dial_app_t app_mesa = {.name = "Mesa",
                             .subtitle = "iPad pelo Bluetooth",
                             .icon = DIAL_ICON_KEYBOARD,
                             .color = C_MESA,
                             .open = mesa_open,
                             .on_knob = mesa_knob,
                             .tick = mesa_tick,
                             .close = mesa_close,
                             .back = mesa_back};
