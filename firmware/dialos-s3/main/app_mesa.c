/*
 * Mesa: the Dial as a desk companion for the iPad / iPhone over Bluetooth
 * (BLE HID on DialCore, comp.c / link.c). No app on the iPad: it sees a
 * mouse, a keyboard and media keys called "Dial".
 *
 * Home: the modes as segments around the ring (ui_ring.c); knob = focus,
 * tap = open the mode in full screen; the gear pill opens the options.
 *
 *   mode       knob                     taps
 *   Rolar      scroll wheel             -
 *   Mídia      volume - / +             play/pausa (centre) · faixa ◀ ▶
 *   Slides     ← / →                    → (centre) · ←
 *   Apps       ⌘Tab / ⌘⇧Tab (⌘ held)    choose (release ⌘)
 *   Desfazer   ⌘Z / ⇧⌘Z                 desfaz (centre) · refaz
 *   Avisos     choose a notification    ✓ accept/open · ✕ decline/clear (ANCS)
 *
 * Mídia also shows what is playing (AMS). Options (also a ring): Bluetooth
 * on/off, the knob feel (dentado: a tick per step; liso: none while
 * scrolling), which notifications show up, and forgetting the paired devices.
 */
#include <stdio.h>
#include <string.h>

#include "bus.h"
#include "comp.h"
#include "esp_timer.h"
#include "link.h"
#include "notif.h"
#include "settings.h"
#include "knob_dyn.h"
#include "ui.h"

#define C_MESA 0x38BDF8

enum { M_SCROLL, M_MEDIA, M_SLIDES, M_APPS, M_UNDO, M_NOTIF, M_N };
static const ui_ring_item_t s_modes[M_N] = {
    {DIAL_I56_SCROLL, "Rolar", 0x38BDF8},  {DIAL_I56_MUSIC, "Mídia", 0x34D399},
    {DIAL_I56_SLIDES, "Slides", 0xFBBF24}, {DIAL_I56_APPS, "Apps", 0xA78BFA},
    {DIAL_I56_UNDO, "Desfazer", 0xFB923C}, {DIAL_I56_BELL, "Avisos", 0xF472B6},
};
enum { O_BT, O_FEEL, O_ALERTS, O_FORGET, O_N };
static const ui_ring_item_t s_opts_items[O_N] = {
    {DIAL_I56_BT, "Bluetooth", 0x38BDF8},
    {DIAL_I56_SLIDERS, "Knob", 0xA78BFA},
    {DIAL_I56_BELL, "Avisos", 0xF472B6},
    {DIAL_I56_TRASH, "Esquecer", 0xFF5D6C},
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

typedef enum { V_HOME, V_MODE, V_OPTS } view_t;

static lv_obj_t *s_scr, *s_view;
static view_t s_v;
static ui_ring_menu_t s_menu;              /* home and options */
static lv_obj_t *s_hint, *s_mstat, *s_mdot; /* mode screen */
static lv_obj_t *s_hero, *s_np_title, *s_np_artist; /* Mídia: what is playing */
static lv_obj_t *s_nseg[NOTIF_MAX], *s_n_app, *s_n_title, *s_n_msg, *s_n_ok, *s_n_no, *s_n_empty; /* Avisos */
static dl_notif_t s_nl[NOTIF_MAX];
static int s_nn, s_nsel;
static int s_m;
static bool s_smooth;
static int64_t s_cmd_t; /* Apps: last ⌘Tab, ⌘ is released after a pause */
static bool s_cmd_held;
static int64_t s_forget_t; /* Esquecer: tap twice */
static bus_sub_t s_sub;

static void show(view_t v);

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

static const char *state_text(lv_color_t *c)
{
    dl_hid_state_t st = link_hid_state();
    if (!link_alive()) return *c = DIAL_COLOR_BAD, "DialCore não responde";
    if (!comp_enabled()) return *c = DIAL_COLOR_MUTED, "Bluetooth desligado";
    if (st.state == DL_HID_READY) return *c = DIAL_COLOR_OK, "conectado";
    if (st.state == DL_HID_CONNECTED) return *c = DIAL_COLOR_WARN, "pareando...";
    if (st.bonds) return *c = DIAL_COLOR_WARN, "aguardando o celular";
    return *c = DIAL_COLOR_WARN, "no celular: Bluetooth > Dial";
}

static void media_draw(void);
static void notif_draw(void);

static void refresh(void)
{
    if (!s_view) return;
    lv_color_t c;
    const char *t = state_text(&c);
    if (s_v == V_HOME) {
        ui_ring_menu_status(&s_menu, c, t);
    } else if (s_v == V_MODE) {
        if (s_m == M_NOTIF) {
            notif_draw();
            return;
        }
        bool ok = ready();
        if (s_m == M_MEDIA) media_draw();
        lv_obj_set_hidden(s_hint, !ok);
        lv_obj_set_hidden(lv_obj_get_parent(s_mstat), ok);
        lv_label_set_text(s_mstat, t);
        lv_obj_set_style_bg_color(s_mdot, c, 0);
    } else {
        switch (s_menu.focus) {
        case O_BT: ui_ring_menu_sub(&s_menu, comp_enabled() ? "ligado" : "desligado", DIAL_COLOR_MUTED); break;
        case O_FEEL: ui_ring_menu_sub(&s_menu, s_smooth ? "liso" : "dentado", DIAL_COLOR_MUTED); break;
        case O_ALERTS: ui_ring_menu_sub(&s_menu, notif_filter_text(), DIAL_COLOR_MUTED); break;
        default:
            if (s_forget_t && esp_timer_get_time() - s_forget_t < 3000000)
                ui_ring_menu_sub(&s_menu, "toque de novo para apagar", DIAL_COLOR_BAD);
            else
                ui_ring_menu_sub(&s_menu, "apagar pareamentos", DIAL_COLOR_MUTED);
            break;
        }
        ui_ring_menu_status(&s_menu, c, t);
    }
}

static void tick_haptic(void)
{
    if (s_m == M_SCROLL && s_smooth) return;
    dial_haptic_play(DIAL_HAPTIC_TICK_60);
}

static bool need_ready(void)
{
    comp_touch(); /* every tap and turn counts as use: Bluetooth stays on */
    if (ready()) return true;
    ui_toast(!comp_enabled() ? "Bluetooth desligado" : !comp_active() ? "Ligando o Bluetooth…" : "celular não conectado");
    return false;
}

/* ------------------------------------------------------------ input */

static void mode_knob(int steps)
{
    if (!need_ready()) return;
    int dir = steps > 0 ? 1 : -1;
    int n = steps * dir;
    switch (s_m) {
    case M_SCROLL: {
        /* clockwise = down the page; a quick turn scrolls further (knob acceleration, Ajustes) */
        int w = steps;
        if (w > 127) w = 127;
        if (w < -127) w = -127;
        link_hid_mouse((int8_t)-w, 0);
        break;
    }
    case M_MEDIA:
        for (int i = 0; i < n && i < 4; i++) link_hid_consumer(dir > 0 ? CC_VOL_UP : CC_VOL_DOWN);
        break;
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

static void mesa_knob(int steps)
{
    if (!steps) return;
    comp_touch();
    if (s_v == V_MODE && s_m == M_NOTIF) {
        int k = s_nsel + steps;
        if (k < 0) k = 0;
        if (k >= s_nn) k = s_nn - 1;
        if (k >= 0 && k != s_nsel) {
            s_nsel = k;
            dial_haptic_play(DIAL_HAPTIC_TICK);
            notif_draw();
        }
    } else if (s_v == V_MODE) {
        mode_knob(steps);
    } else if (ui_ring_menu_knob(&s_menu, steps)) {
        refresh();
    }
}

/* taps on the mode screen: user data = what */
enum { T_MAIN, T_PREV, T_NEXT, T_LEFT, T_REDO };

static void tap_cb(lv_event_t *e)
{
    int what = (int)(intptr_t)lv_event_get_user_data(e);
    if (!need_ready()) return;
    switch (what) {
    case T_MAIN:
        switch (s_m) {
        case M_MEDIA: link_hid_consumer(CC_PLAY); break;
        case M_SLIDES: link_hid_key(0, K_RIGHT, false); break;
        case M_APPS: release_cmd(); break;
        case M_UNDO: link_hid_key(MOD_GUI, K_Z, false); break;
        default: return;
        }
        break;
    case T_PREV: link_hid_consumer(CC_PREV); break;
    case T_NEXT: link_hid_consumer(CC_NEXT); break;
    case T_LEFT: link_hid_key(0, K_LEFT, false); break;
    case T_REDO: link_hid_key(MOD_GUI | MOD_SHIFT, K_Z, false); break;
    }
    dial_haptic_play(DIAL_HAPTIC_CLICK);
}

/* ------------------------------------------------------------ views */

static lv_obj_t *new_view(void)
{
    if (s_view) lv_obj_delete(s_view);
    s_view = lv_obj_create(s_scr);
    lv_obj_remove_style_all(s_view);
    lv_obj_set_size(s_view, 360, 360);
    lv_obj_center(s_view);
    lv_obj_move_to_index(s_view, 0); /* under the back button */
    lv_obj_set_scrollable(s_view, false);
    memset(&s_menu, 0, sizeof(s_menu));
    s_hint = s_mstat = s_mdot = NULL;
    s_hero = s_np_title = s_np_artist = s_n_app = NULL;
    return s_view;
}

static void home_open(int i)
{
    release_cmd();
    s_m = i;
    settings_set_u8("mesam", (uint8_t)i);
    show(V_MODE);
}

static void home_gear(void)
{
    show(V_OPTS);
}

static void opts_open(int i)
{
    switch (i) {
    case O_BT: comp_set(!comp_enabled()); break;
    case O_FEEL:
        s_smooth = !s_smooth;
        settings_set_u8("mesal", s_smooth);
        break;
    case O_ALERTS: notif_filter_next(); break;
    default:
        if (s_forget_t && esp_timer_get_time() - s_forget_t < 3000000) {
            s_forget_t = 0;
            comp_forget();
            ui_toast("Pareamentos apagados. No celular: Esquecer \"Dial\"");
        } else {
            s_forget_t = esp_timer_get_time();
        }
        break;
    }
    refresh();
}

static lv_obj_t *side_button(lv_obj_t *p, int size, const lv_font_t *f, const char *icon, int x, int y, int what)
{
    lv_obj_t *b = ui_round_button(p, size, f, icon);
    lv_obj_align(b, LV_ALIGN_CENTER, x, y);
    lv_obj_add_event_cb(b, tap_cb, LV_EVENT_SHORT_CLICKED, (void *)(intptr_t)what);
    return b;
}

static void media_draw(void)
{
    if (!s_hero) return;
    dl_media_t m;
    bool ok = notif_media(&m);
    bool playing = ok && (m.state == DL_MEDIA_PLAYING || m.state == DL_MEDIA_FORWARDING);
    lv_label_set_text(lv_obj_get_child(s_hero, 0), playing ? DIAL_I56_PAUSE : DIAL_I56_PLAY);
    if (ok && m.title[0]) {
        if (strcmp(lv_label_get_text(s_np_title), m.title)) lv_label_set_text(s_np_title, m.title);
        const char *a = m.artist[0] ? m.artist : m.player;
        if (strcmp(lv_label_get_text(s_np_artist), a)) lv_label_set_text(s_np_artist, a);
    } else {
        lv_label_set_text(s_np_title, "");
        lv_label_set_text(s_np_artist, "");
    }
}

static void notif_btn_cb(lv_event_t *e)
{
    bool positive = (bool)(intptr_t)lv_event_get_user_data(e);
    if (s_nsel < 0 || s_nsel >= s_nn) return;
    if (!notif_act(s_nl[s_nsel].uid, positive)) {
        ui_toast("Sem conexão com o iPhone");
        dial_haptic_play(DIAL_HAPTIC_BUZZ);
        return;
    }
    dial_haptic_play(DIAL_HAPTIC_CLICK);
    notif_draw();
}

static void notif_draw(void)
{
    if (!s_n_app) return;
    if (notif_take_failed()) ui_toast("O iPhone não confirmou: tente de novo");
    uint32_t sel_uid = s_nsel >= 0 && s_nsel < s_nn ? s_nl[s_nsel].uid : 0;
    s_nn = notif_list(s_nl, NOTIF_MAX);
    s_nsel = 0; /* keep the one in focus if it is still there */
    for (int i = 0; i < s_nn; i++)
        if (s_nl[i].uid == sel_uid) s_nsel = i;
    for (int i = 0; i < NOTIF_MAX; i++) {
        if (i >= s_nn) {
            ui_ring_seg_style(s_nseg[i], 6, DIAL_COLOR_SURFACE, LV_OPA_COVER);
            continue;
        }
        ui_ring_seg_style(s_nseg[i], i == s_nsel ? 30 : 8, lv_color_hex(notif_color(s_nl[i].category)),
                          i == s_nsel ? LV_OPA_COVER : LV_OPA_50);
    }
    lv_obj_set_hidden(s_n_empty, s_nn > 0);
    lv_obj_align(s_n_title, LV_ALIGN_CENTER, 0, s_nn ? -66 : 66);
    if (!s_nn) {
        lv_label_set_text(s_n_app, "");
        lv_label_set_text(s_n_title, notif_filter() == 2 ? "avisos desligados" : "sem avisos");
        lv_label_set_text(s_n_msg, "");
        lv_obj_set_hidden(s_n_ok, true);
        lv_obj_set_hidden(s_n_no, true);
        return;
    }
    const dl_notif_t *n = &s_nl[s_nsel];
    lv_label_set_text(s_n_app, notif_app_name(n->app));
    lv_obj_set_style_text_color(s_n_app, lv_color_hex(notif_color(n->category)), 0);
    lv_label_set_text(s_n_title, n->title[0] ? n->title : notif_app_name(n->app));
    lv_label_set_text(s_n_msg, n->msg);
    bool pos = n->flags & DL_NOTIF_F_POSITIVE, neg = n->flags & DL_NOTIF_F_NEGATIVE;
    lv_obj_set_hidden(s_n_ok, !pos);
    lv_obj_set_hidden(s_n_no, !neg);
    lv_obj_align(s_n_ok, LV_ALIGN_CENTER, neg ? -40 : 0, 96);
    lv_obj_align(s_n_no, LV_ALIGN_CENTER, pos ? 40 : 0, 96);
}

static void build_notif(lv_obj_t *v)
{
    for (int i = 0; i < NOTIF_MAX; i++) s_nseg[i] = ui_ring_seg(v, i, NOTIF_MAX, 6, DIAL_COLOR_SURFACE, LV_OPA_COVER);
    s_n_app = ui_label(v, &dial_font_16, DIAL_COLOR_MUTED, "");
    lv_obj_set_width(s_n_app, 200);
    lv_label_set_long_mode(s_n_app, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_align(s_n_app, LV_ALIGN_CENTER, 0, -96);
    s_n_title = ui_label(v, &dial_font_20, DIAL_COLOR_TEXT, "");
    lv_obj_set_width(s_n_title, 236);
    lv_label_set_long_mode(s_n_title, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_align(s_n_title, LV_ALIGN_CENTER, 0, -66);
    s_n_msg = ui_label(v, &dial_font_16, DIAL_COLOR_MUTED, "");
    lv_obj_set_size(s_n_msg, 244, 84); /* up to four lines */
    lv_label_set_long_mode(s_n_msg, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_align(s_n_msg, LV_ALIGN_CENTER, 0, 0);
    s_n_empty = ui_hero(v, 116, 0x3A4352, &dial_icons_56, DIAL_I56_BELL);
    lv_obj_set_style_shadow_width(s_n_empty, 0, 0);
    lv_obj_align(s_n_empty, LV_ALIGN_CENTER, 0, -20);
    s_n_ok = ui_hero(v, 64, 0x3DDC97, &dial_font_28, LV_SYMBOL_OK);
    lv_obj_set_clickable(s_n_ok, true);
    lv_obj_add_event_cb(s_n_ok, notif_btn_cb, LV_EVENT_SHORT_CLICKED, (void *)(intptr_t)1);
    s_n_no = ui_round_button(v, 64, &dial_font_28, LV_SYMBOL_CLOSE);
    lv_obj_add_event_cb(s_n_no, notif_btn_cb, LV_EVENT_SHORT_CLICKED, (void *)(intptr_t)0);
    s_nsel = 0;
    s_nn = 0;
    notif_draw();
}

static void build_mode(void)
{
    lv_obj_t *v = new_view();
    if (s_m == M_NOTIF) { /* its ring shows the notifications */
        build_notif(v);
        return;
    }
    const ui_ring_item_t *it = &s_modes[s_m];
    /* the ring keeps the home's places: this mode's segment lit */
    for (int k = 0; k < M_N; k++)
        ui_ring_seg(v, k, M_N, k == s_m ? 8 : 4, k == s_m ? lv_color_hex(it->color) : DIAL_COLOR_SURFACE,
                    LV_OPA_COVER);
    const int y = -14;
    lv_obj_t *h;
    switch (s_m) {
    case M_MEDIA:
        h = s_hero = ui_hero(v, 120, it->color, &dial_icons_56, DIAL_I56_PLAY);
        lv_obj_align(h, LV_ALIGN_CENTER, 0, y - 16);
        side_button(v, 60, &dial_font_28, LV_SYMBOL_PREV, -112, y - 16, T_PREV);
        side_button(v, 60, &dial_font_28, LV_SYMBOL_NEXT, 112, y - 16, T_NEXT);
        /* what is playing (AMS), between the button and the knob hint */
        s_np_title = ui_label(v, &dial_font_20, DIAL_COLOR_TEXT, "");
        lv_obj_set_width(s_np_title, 230);
        lv_label_set_long_mode(s_np_title, LV_LABEL_LONG_MODE_DOTS);
        lv_obj_align(s_np_title, LV_ALIGN_CENTER, 0, 60);
        s_np_artist = ui_label(v, &dial_font_16, DIAL_COLOR_MUTED, "");
        lv_obj_set_width(s_np_artist, 220);
        lv_label_set_long_mode(s_np_artist, LV_LABEL_LONG_MODE_DOTS);
        lv_obj_align(s_np_artist, LV_ALIGN_CENTER, 0, 84);
        break;

    case M_SLIDES:
        h = ui_hero(v, 136, it->color, &dial_icons_56, DIAL_I56_RIGHT);
        lv_obj_align(h, LV_ALIGN_CENTER, 18, y);
        side_button(v, 60, &dial_font_28, LV_SYMBOL_LEFT, -100, y, T_LEFT);
        break;
    case M_APPS:
        h = ui_hero(v, 136, it->color, &dial_icons_56, DIAL_ICON_OK);
        lv_obj_align(h, LV_ALIGN_CENTER, 0, y);
        break;
    case M_UNDO:
        h = ui_hero(v, 110, it->color, &dial_icons_56, DIAL_I56_UNDO);
        lv_obj_align(h, LV_ALIGN_CENTER, -62, y);
        side_button(v, 110, &dial_icons_56, DIAL_I56_REDO, 62, y, T_REDO);
        break;
    default:
        h = ui_hero(v, 136, it->color, &dial_icons_56, DIAL_I56_SCROLL);
        lv_obj_align(h, LV_ALIGN_CENTER, 0, y);
        break;
    }
    if (s_m != M_SCROLL) {
        lv_obj_set_clickable(h, true);
        lv_obj_set_style_transform_scale(h, 240, LV_STATE_PRESSED);
        lv_obj_set_style_transform_pivot_x(h, LV_PCT(50), 0);
        lv_obj_set_style_transform_pivot_y(h, LV_PCT(50), 0);
        lv_obj_add_event_cb(h, tap_cb, LV_EVENT_SHORT_CLICKED, (void *)(intptr_t)T_MAIN);
    }
    /* what the knob does: ccw icon · loop · cw icon */
    static const char *const lo[M_N] = {LV_SYMBOL_UP, LV_SYMBOL_VOLUME_MID, LV_SYMBOL_LEFT, LV_SYMBOL_LEFT,
                                        LV_SYMBOL_LEFT};
    static const char *const hi[M_N] = {LV_SYMBOL_DOWN, LV_SYMBOL_VOLUME_MAX, LV_SYMBOL_RIGHT, LV_SYMBOL_RIGHT,
                                        LV_SYMBOL_RIGHT};
    s_hint = lv_obj_create(v);
    lv_obj_remove_style_all(s_hint);
    lv_obj_set_size(s_hint, 160, 30);
    lv_obj_align(s_hint, LV_ALIGN_CENTER, 0, s_m == M_MEDIA ? UI_BAND_Y : 96);
    lv_obj_set_flex_flow(s_hint, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(s_hint, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(s_hint, 14, 0);
    ui_label(s_hint, &dial_font_20, DIAL_COLOR_MUTED, lo[s_m]);
    ui_label(s_hint, &dial_font_16, lv_color_hex(0x3A4352), LV_SYMBOL_LOOP);
    ui_label(s_hint, &dial_font_20, DIAL_COLOR_MUTED, hi[s_m]);
    /* or, while not connected, the state */
    lv_obj_t *st = lv_obj_create(v);
    lv_obj_remove_style_all(st);
    lv_obj_set_size(st, UI_BAND_W, 24); /* the band: inside the ring (docs/13) */
    lv_obj_align(st, LV_ALIGN_CENTER, 0, s_m == M_MEDIA ? UI_BAND_Y : 96);
    lv_obj_set_flex_flow(st, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(st, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(st, 8, 0);
    s_mdot = lv_obj_create(st);
    lv_obj_remove_style_all(s_mdot);
    lv_obj_set_size(s_mdot, 10, 10);
    lv_obj_set_style_radius(s_mdot, 5, 0);
    lv_obj_set_style_bg_opa(s_mdot, LV_OPA_COVER, 0);
    s_mstat = ui_label(st, &dial_font_16, DIAL_COLOR_MUTED, "");
    lv_obj_set_size(s_mstat, UI_BAND_W - 18, lv_font_get_line_height(&dial_font_16));
    lv_label_set_long_mode(s_mstat, LV_LABEL_LONG_MODE_DOTS);
}

static void show(view_t v)
{
    if (v != s_v) dial_ui_knob_stop();
    s_v = v;
    /* Rolar and the lists: free; volume: a value; slides, apps, undo: one per detent */
    int km = KD_FREE;
    if (v == V_MODE && s_m == M_MEDIA) km = KD_VALUE;
    else if (v == V_MODE && (s_m == M_SLIDES || s_m == M_APPS || s_m == M_UNDO)) km = KD_PRECISE;
    dial_ui_set_knob_mode(km);
    lv_obj_t *p = new_view();
    if (v == V_HOME) ui_ring_menu(&s_menu, p, s_modes, M_N, s_m, home_open, home_gear);
    else if (v == V_OPTS) ui_ring_menu(&s_menu, p, s_opts_items, O_N, O_BT, opts_open, NULL);
    else build_mode();
    refresh();
}

static void on_hid(uint8_t d, uint8_t id, const void *data, size_t len, void *arg)
{
    refresh();
}

static void mesa_open(lv_obj_t *scr)
{
    comp_touch(); /* Bluetooth back on if it went off on battery */
    s_scr = scr;
    s_view = NULL;
    uint8_t m = settings_get_u8("mesam", M_SCROLL);
    s_m = m < M_N ? m : M_SCROLL;
    s_smooth = settings_get_u8("mesal", 0);
    s_forget_t = 0;
    show(V_HOME);
    s_sub = bus_on_ui(BUS_LINK, 0, on_hid, NULL);
}

static void mesa_tick(void)
{
    /* Apps: ⌘ comes up a moment after the last turn, choosing that app */
    if (s_cmd_held && esp_timer_get_time() - s_cmd_t > 900000) release_cmd();
    refresh();
}

static bool mesa_back(void)
{
    if (s_v == V_HOME) return false;
    release_cmd();
    show(V_HOME);
    return true;
}

static void mesa_close(void)
{
    release_cmd();
    bus_off(&s_sub);
    s_view = NULL;
}

const dial_app_t app_mesa = {.name = "Mesa",
                             .subtitle = "celular pelo Bluetooth",
                             .icon = DIAL_ICON_KEYBOARD,
                             .color = C_MESA,
                             .open = mesa_open,
                             .on_knob = mesa_knob,
                             .tick = mesa_tick,
                             .close = mesa_close,
                             .back = mesa_back};
