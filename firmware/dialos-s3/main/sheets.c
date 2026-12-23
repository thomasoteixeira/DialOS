/*
 * The two centres, over any screen (docs/13 §3):
 *
 *   swipe up from the bottom edge  -> Central de controle: cards for the
 *     flashlight, timer, Não perturbe, the Mesa's Bluetooth and locking the
 *     screen; the knob sets the brightness, shown in the centre.
 *   swipe down from the top edge   -> Central de avisos: one card per notice
 *     (the Dial's own and the iPhone's, newest first), the focused one read in
 *     the centre; a second tap on it clears it, the last card clears all.
 *
 * Either one closes with ‹, the opposite swipe or a swipe right. Both are
 * ui_ring_menu rings, so they open, collapse and take taps like every menu.
 * UI task only.
 */
#include "sheets.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

#include "alerts.h"
#include "comp.h"
#include "dial_bsp.h"
#include "idle.h"
#include "notif.h"
#include "settings.h"
#include "ui.h"

#define EDGE 72   /* px from the top / bottom where a centre swipe starts */
#define SWIPE 30  /* px of travel that opens it, while the finger is still down */
#define SIDE 40   /* px left out at each side of the edge */
#define CC_N 5

void ui_shell_switch(const dial_app_t *app);
bool ui_shell_busy(void);

static lv_obj_t *s_sheet;
static ui_ring_menu_t s_menu;
static int s_kind; /* SHEET_CONTROL / SHEET_NOTICES while open */
static lv_point_t s_p0;
static bool s_edge;

/* ------------------------------------------------------------ control */

static lv_obj_t *s_arc, *s_pct, *s_what;
static int s_bright;

enum { CC_LIGHT, CC_TIMER, CC_DND, CC_BT, CC_LOCK };

static uint32_t cc_color(int i)
{
    switch (i) {
    case CC_DND: return alerts_dnd() ? 0x8B5CF6 : 0x3A4352;
    case CC_BT: return comp_enabled() ? 0x3B82F6 : 0x3A4352;
    case CC_LIGHT: return 0xFDE68A;
    case CC_TIMER: return 0xFBBF24;
    default: return 0x8A94A6;
    }
}

static void cc_show(const char *what)
{
    lv_label_set_text(s_what, what);
}

static void cc_paint(void)
{
    for (int i = 0; i < CC_N; i++) ui_ring_menu_set_color(&s_menu, i, cc_color(i));
}

static void cc_open(int i)
{
    switch (i) {
    case CC_LIGHT: sheets_close(); ui_shell_switch(&app_lanterna); return;
    case CC_TIMER: sheets_close(); ui_shell_switch(&app_timer); return;
    case CC_DND:
        alerts_set_dnd(!alerts_dnd());
        cc_show(alerts_dnd() ? "Não perturbe: ligado" : "Não perturbe: desligado");
        break;
    case CC_BT:
        comp_set(!comp_enabled());
        cc_show(comp_enabled() ? "Bluetooth da Mesa: ligado" : "Bluetooth da Mesa: desligado");
        break;
    case CC_LOCK: sheets_close(); idle_cover(); return;
    }
    cc_paint();
}

static void cc_bright(int v)
{
    if (v < 5) v = 5;
    if (v > 100) v = 100;
    s_bright = v;
    lv_arc_set_value(s_arc, v);
    lv_label_set_text_fmt(s_pct, "%d", v);
}

static void build_control(void)
{
    static const ui_ring_item_t items[CC_N] = {
        {DIAL_ICON_BULB, "Lanterna", 0xFDE68A},  {DIAL_ICON_TIMER, "Timer", 0xFBBF24},
        {DIAL_ICON_MOON, "Não perturbe", 0x3A4352}, {DIAL_ICON_BLUETOOTH, "Bluetooth da Mesa", 0x3A4352},
        {DIAL_ICON_LOCK, "Bloquear tela", 0x8A94A6},
    };
    ui_ring_menu(&s_menu, s_sheet, items, CC_N, CC_DND, cc_open, NULL);
    /* the centre is the brightness, not the focused card */
    lv_obj_set_hidden(s_menu.hero, true);
    lv_obj_set_hidden(s_menu.title, true);
    lv_obj_set_hidden(s_menu.sub, true);
    s_arc = lv_arc_create(s_menu.root);
    lv_obj_set_size(s_arc, 200, 200);
    lv_obj_center(s_arc);
    lv_arc_set_rotation(s_arc, 135);
    lv_arc_set_bg_angles(s_arc, 0, 270);
    lv_arc_set_range(s_arc, 0, 100);
    lv_obj_remove_style(s_arc, NULL, LV_PART_KNOB);
    lv_obj_set_style_arc_width(s_arc, 12, LV_PART_MAIN);
    lv_obj_set_style_arc_width(s_arc, 12, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(s_arc, DIAL_COLOR_SURFACE, LV_PART_MAIN);
    lv_obj_set_style_arc_color(s_arc, lv_color_hex(0xFDE68A), LV_PART_INDICATOR);
    lv_obj_set_clickable(s_arc, false);
    lv_obj_t *ic = ui_label(s_menu.root, &dial_icons_22, DIAL_COLOR_MUTED, DIAL_ICON_SUN);
    lv_obj_align(ic, LV_ALIGN_CENTER, 0, -44);
    s_pct = ui_label(s_menu.root, &dial_font_56, DIAL_COLOR_TEXT, "");
    lv_obj_align(s_pct, LV_ALIGN_CENTER, 0, 2);
    s_what = ui_label(s_menu.root, &dial_font_16, DIAL_COLOR_MUTED, "brilho · gire");
    lv_obj_set_size(s_what, 150, 40);
    lv_label_set_long_mode(s_what, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_align(s_what, LV_ALIGN_CENTER, 0, 52);
    cc_bright(settings_get_u8("bright", 70));
    cc_paint();
}

/* ------------------------------------------------------------ notices */

typedef struct {
    bool phone;
    uint32_t id;
} nc_ref_t;

static nc_ref_t s_refs[UI_RING_MAX];
static int s_nc_n, s_nc_last;
static lv_obj_t *s_k, *s_t, *s_m;
static dl_notif_t s_phone[NOTIF_MAX];
static alert_t s_own[ALERTS_MAX];
static char s_when[UI_RING_MAX][8];

static void nc_build(int focus);

static const char *phone_icon(uint8_t cat)
{
    switch (cat) {
    case DL_NCAT_CALL:
    case DL_NCAT_MISSED_CALL:
    case DL_NCAT_VOICEMAIL: return DIAL_ICON_PHONE;
    case DL_NCAT_SCHEDULE: return DIAL_ICON_CALENDAR;
    case DL_NCAT_EMAIL: return DIAL_ICON_MAIL;
    default: return DIAL_ICON_CHAT;
    }
}

static void nc_read(int i)
{
    s_nc_last = i;
    if (i >= s_nc_n) { /* the "Limpar" card, or nothing */
        lv_label_set_text(s_k, "");
        lv_label_set_text(s_t, s_nc_n ? "Limpar tudo" : "Sem avisos");
        lv_label_set_text(s_m, s_nc_n ? "toque de novo para apagar todos" : "");
        return;
    }
    const nc_ref_t *r = &s_refs[i];
    if (r->phone) {
        for (int k = 0; k < NOTIF_MAX; k++) {
            if (s_phone[k].uid != r->id) continue;
            lv_label_set_text_fmt(s_k, "%s", notif_app_name(s_phone[k].app));
            lv_label_set_text(s_t, s_phone[k].title[0] ? s_phone[k].title : notif_app_name(s_phone[k].app));
            lv_label_set_text(s_m, s_phone[k].msg);
            return;
        }
    } else {
        for (int k = 0; k < ALERTS_MAX; k++) {
            if (s_own[k].id != r->id) continue;
            lv_label_set_text_fmt(s_k, "Dial · %s", s_when[i]);
            lv_label_set_text(s_t, s_own[k].title);
            lv_label_set_text(s_m, s_own[k].msg);
            return;
        }
    }
}

static void nc_open(int i)
{
    if (i != s_nc_last) { /* the first tap reads it, the second clears it */
        nc_read(i);
        return;
    }
    if (i >= s_nc_n) {
        if (!s_nc_n) return;
        alerts_clear_all();
        for (int k = 0; k < s_nc_n; k++) {
            if (s_refs[k].phone) notif_act(s_refs[k].id, false);
        }
        sheets_close();
        return;
    }
    if (s_refs[i].phone) notif_act(s_refs[i].id, false);
    else alerts_clear(s_refs[i].id);
    nc_build(i);
}

static void nc_build(int focus)
{
    if (s_menu.root) lv_obj_delete(s_menu.root);
    ui_ring_item_t items[UI_RING_MAX];
    int np = notif_list(s_phone, NOTIF_MAX), no = alerts_list(s_own, ALERTS_MAX), n = 0;
    /* newest first across both: the Dial's own carry a time, the iPhone's come newest first */
    int a = 0, b = 0;
    while ((a < np || b < no) && n < UI_RING_MAX - 2) {
        bool own = b < no && (a >= np || b <= a);
        if (own) {
            items[n] = (ui_ring_item_t){s_own[b].icon, s_own[b].title, s_own[b].color};
            s_refs[n] = (nc_ref_t){false, s_own[b].id};
            struct tm tm;
            localtime_r(&s_own[b].at, &tm);
            snprintf(s_when[n], sizeof(s_when[n]), "%02d:%02d", tm.tm_hour % 100, tm.tm_min % 100);
            b++;
        } else {
            items[n] = (ui_ring_item_t){phone_icon(s_phone[a].category), notif_app_name(s_phone[a].app),
                                        notif_color(s_phone[a].category)};
            s_refs[n] = (nc_ref_t){true, s_phone[a].uid};
            a++;
        }
        n++;
    }
    s_nc_n = n;
    items[n] = n ? (ui_ring_item_t){DIAL_ICON_TRASH, "Limpar tudo", 0x8A94A6}
                 : (ui_ring_item_t){DIAL_ICON_OK, "Sem avisos", 0x3A4352};
    n++;
    if (focus >= n) focus = n - 1;
    ui_ring_menu(&s_menu, s_sheet, items, n, focus, nc_open, NULL);
    lv_obj_move_to_index(s_menu.root, 0); /* under the ‹ */
    lv_obj_set_hidden(s_menu.hero, true);
    lv_obj_set_hidden(s_menu.title, true);
    lv_obj_set_hidden(s_menu.sub, true);
    /* the centre: who, what, and the text, inside r 124 (docs/13 §1.5) */
    lv_obj_t *col = lv_obj_create(s_menu.root);
    lv_obj_remove_style_all(col);
    lv_obj_set_size(col, 200, 180);
    lv_obj_align(col, LV_ALIGN_CENTER, 0, 4);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(col, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(col, 6, 0);
    lv_obj_set_clickable(col, false);
    lv_obj_set_scrollable(col, false);
    s_k = ui_label(col, &dial_font_16, DIAL_COLOR_MUTED, "");
    lv_obj_set_size(s_k, 150, 20);
    lv_label_set_long_mode(s_k, LV_LABEL_LONG_MODE_DOTS);
    s_t = ui_label(col, &dial_font_20, DIAL_COLOR_TEXT, "");
    lv_obj_set_width(s_t, 196);
    lv_obj_set_style_max_height(s_t, 52, 0);
    lv_label_set_long_mode(s_t, LV_LABEL_LONG_MODE_DOTS);
    s_m = ui_label(col, &dial_font_16, DIAL_COLOR_MUTED, "");
    lv_obj_set_width(s_m, 188);
    lv_obj_set_style_max_height(s_m, 84, 0);
    lv_label_set_long_mode(s_m, LV_LABEL_LONG_MODE_DOTS);
    s_nc_last = -1;
    nc_read(s_menu.focus);
    alerts_seen();
}

/* ------------------------------------------------------------ sheet */

static void back_cb(lv_event_t *e)
{
    sheets_close();
}

static void gesture_cb(lv_event_t *e)
{
    lv_dir_t d = lv_indev_get_gesture_dir(lv_indev_active());
    if (d == LV_DIR_RIGHT || (s_kind == SHEET_CONTROL && d == LV_DIR_BOTTOM) ||
        (s_kind == SHEET_NOTICES && d == LV_DIR_TOP))
        sheets_close();
}

void sheets_open(int kind)
{
    if (s_sheet) sheets_close();
    dial_haptic_play(DIAL_HAPTIC_CLICK);
    s_kind = kind;
    s_sheet = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(s_sheet);
    lv_obj_set_size(s_sheet, DIAL_LCD_W, DIAL_LCD_H);
    lv_obj_set_style_bg_color(s_sheet, DIAL_COLOR_BG, 0);
    lv_obj_set_style_bg_opa(s_sheet, LV_OPA_COVER, 0);
    lv_obj_set_scrollable(s_sheet, false);
    lv_obj_set_clickable(s_sheet, true);
    lv_obj_add_event_cb(s_sheet, gesture_cb, LV_EVENT_GESTURE, NULL);
    lv_obj_move_to_index(s_sheet, 0); /* under the toast */
    memset(&s_menu, 0, sizeof(s_menu));
    if (kind == SHEET_CONTROL) build_control();
    else nc_build(0);
    /* ‹ in the top gap, like every second-level screen */
    lv_obj_t *back = lv_button_create(s_sheet);
    lv_obj_set_size(back, 76, 40);
    lv_obj_align(back, LV_ALIGN_TOP_MID, 0, 14);
    lv_obj_set_style_bg_color(back, DIAL_COLOR_SURFACE, 0);
    lv_obj_set_style_radius(back, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_shadow_width(back, 0, 0);
    lv_obj_set_ext_click_area(back, 12);
    lv_obj_add_event_cb(back, back_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *bl = ui_label(back, &dial_font_20, DIAL_COLOR_MUTED, kind == SHEET_CONTROL ? LV_SYMBOL_DOWN : LV_SYMBOL_UP);
    lv_obj_center(bl);
}

void sheets_close(void)
{
    if (!s_sheet) return;
    if (s_kind == SHEET_CONTROL && s_bright != settings_get_u8("bright", 70)) settings_set_u8("bright", (uint8_t)s_bright);
    lv_obj_t *s = s_sheet;
    s_sheet = NULL;
    lv_obj_delete(s);
    memset(&s_menu, 0, sizeof(s_menu));
    s_kind = 0;
}

bool sheets_visible(void)
{
    return s_sheet != NULL;
}

bool sheets_on_knob(int steps)
{
    if (!s_sheet) return false;
    if (s_kind == SHEET_CONTROL) {
        int v = s_bright + steps * 5;
        cc_bright(v);
        dial_ui_set_brightness((uint8_t)s_bright);
        dial_haptic_play(DIAL_HAPTIC_TICK);
        cc_show("brilho · gire");
    } else if (ui_ring_menu_knob(&s_menu, steps)) {
        nc_read(s_menu.focus);
    }
    return true;
}

/* A new notice while the centre is open: shown at once. */
void sheets_refresh(void)
{
    if (s_sheet && s_kind == SHEET_NOTICES) nc_build(s_menu.focus);
}

/* ------------------------------------------------------------ edge swipes */

static lv_timer_t *s_track;
static lv_indev_t *s_in;

/* the kind a travel from s_p0 to p asks for, 0 none yet */
static int swipe_kind(lv_point_t p)
{
    int dx = p.x - s_p0.x, dy = p.y - s_p0.y, adx = dx < 0 ? -dx : dx;
    if (s_p0.y < EDGE && dy >= SWIPE && adx < dy) return SHEET_NOTICES;
    if (s_p0.y > DIAL_LCD_H - EDGE && -dy >= SWIPE && adx < -dy) return SHEET_CONTROL;
    return 0;
}

static void track_stop(void)
{
    if (s_track) lv_timer_delete(s_track);
    s_track = NULL;
    s_edge = false;
}

static void fire(lv_indev_t *in, int kind)
{
    track_stop();
    lv_indev_reset(in, NULL); /* the object under the finger gets no click */
    lv_indev_wait_release(in);
    sheets_open(kind);
}

/* follows the finger: opens as soon as it has travelled SWIPE, no need to lift */
static void track_cb(lv_timer_t *t)
{
    if (!s_edge || lv_indev_get_state(s_in) != LV_INDEV_STATE_PRESSED) {
        track_stop();
        return;
    }
    lv_point_t p;
    lv_indev_get_point(s_in, &p);
    int kind = swipe_kind(p);
    if (kind) fire(s_in, kind);
}

static void open_async(void *arg)
{
    sheets_open((int)(intptr_t)arg);
}

static void indev_cb(lv_event_t *e)
{
    lv_indev_t *in = lv_event_get_target(e);
    lv_point_t p;
    lv_indev_get_point(in, &p);
    if (lv_event_get_code(e) == LV_EVENT_PRESSED) {
        track_stop();
        s_p0 = p;
        s_in = in;
        s_edge = !s_sheet && !ui_shell_busy() && !idle_screen_dark() && (p.y < EDGE || p.y > DIAL_LCD_H - EDGE) &&
                 p.x > SIDE && p.x < DIAL_LCD_W - SIDE;
        if (s_edge) s_track = lv_timer_create(track_cb, 20, NULL);
        return;
    }
    /* lifted before the next look (a quick flick) */
    if (!s_edge) return;
    int kind = swipe_kind(p);
    track_stop();
    if (!kind) return;
    lv_indev_reset(in, NULL);
    lv_async_call(open_async, (void *)(intptr_t)kind);
}

void sheets_init(void)
{
    for (lv_indev_t *in = lv_indev_get_next(NULL); in; in = lv_indev_get_next(in)) {
        if (lv_indev_get_type(in) != LV_INDEV_TYPE_POINTER) continue;
        lv_indev_add_event_cb(in, indev_cb, LV_EVENT_PRESSED, NULL);
        lv_indev_add_event_cb(in, indev_cb, LV_EVENT_RELEASED, NULL);
    }
}
