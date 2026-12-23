/*
 * Shell: owns the launcher screen, opens and closes apps, and draws the OTA
 * overlay on the top layer so an update is visible whatever app is open.
 */
#include <stdio.h>
#include <string.h>
#include "esp_timer.h"

#include "bus.h"
#include "dcota.h"
#include "dial_bsp.h"
#include "net.h"
#include "screen.h"
#include "idle.h"
#include "knob_dyn.h"
#include "ui.h"
#include "timer.h"
#include "notif.h"
#include "zp.h"
#include "alerts.h"
#include "sheets.h"

static lv_obj_t *s_launcher;
void ui_shell_open(const dial_app_t *app);
static const dial_app_t *s_app;
static lv_obj_t *s_app_scr;
static lv_timer_t *s_app_timer;

void ui_launcher_build(lv_obj_t *scr);
void ui_launcher_on_knob(int steps);

/* ------------------------------------------------------------ helpers */

/* ------------------------------------------------------------ marquee */

#define MQ_MAX 16
#define MQ_WAIT_US 1000000
static struct {
    lv_obj_t *l;
    uint32_t hash;
    int64_t at;
} s_mq[MQ_MAX];
static lv_timer_t *s_mq_timer;

static uint32_t mq_hash(const char *t)
{
    uint32_t h = 5381;
    while (t && *t) h = h * 33 + (uint8_t)*t++;
    return h;
}

static bool mq_dotted(lv_obj_t *l)
{
    const char *t = lv_label_get_text(l);
    size_t n = t ? strlen(t) : 0;
    return n >= 3 && !strcmp(t + n - 3, "...");
}

static void mq_tick(lv_timer_t *tm)
{
    int64_t now = esp_timer_get_time();
    for (int i = 0; i < MQ_MAX; i++) {
        lv_obj_t *l = s_mq[i].l;
        if (!l) continue;
        uint32_t h = mq_hash(lv_label_get_text(l));
        bool scrolling = lv_label_get_long_mode(l) == LV_LABEL_LONG_MODE_SCROLL;
        if (h != s_mq[i].hash) { /* new text: "..." again, wait */
            if (scrolling) lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_DOTS);
            s_mq[i].hash = mq_hash(lv_label_get_text(l));
            s_mq[i].at = now;
            continue;
        }
        if (scrolling || now - s_mq[i].at < MQ_WAIT_US || lv_obj_is_hidden(l) || !mq_dotted(l)) continue;
        lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_SCROLL);
        s_mq[i].hash = mq_hash(lv_label_get_text(l)); /* the whole text again */
    }
}

static void mq_deleted(lv_event_t *e)
{
    lv_obj_t *l = lv_event_get_target_obj(e);
    for (int i = 0; i < MQ_MAX; i++) {
        if (s_mq[i].l == l) s_mq[i].l = NULL;
    }
}

void ui_marquee(lv_obj_t *l)
{
    lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_DOTS);
    /* back and forth at 25 px/s (LVGL's default is 40), pausing at each end */
    lv_obj_set_style_anim_duration(l, lv_anim_speed_clamped(25, 600, 20000), 0);
    for (int i = 0; i < MQ_MAX; i++) {
        if (s_mq[i].l) continue;
        s_mq[i].l = l;
        s_mq[i].hash = mq_hash(lv_label_get_text(l));
        s_mq[i].at = esp_timer_get_time();
        lv_obj_add_event_cb(l, mq_deleted, LV_EVENT_DELETE, NULL);
        if (!s_mq_timer) s_mq_timer = lv_timer_create(mq_tick, 250, NULL);
        return;
    }
}

/* Style setters that change nothing still restyle the label, and a label
 * restyled starts its scroll over: these only touch it on a real change. */
void ui_text_color(lv_obj_t *o, lv_color_t c)
{
    if (lv_color_to_u32(lv_obj_get_style_text_color(o, 0)) != lv_color_to_u32(c)) lv_obj_set_style_text_color(o, c, 0);
}

void ui_text_font(lv_obj_t *o, const lv_font_t *f)
{
    if (lv_obj_get_style_text_font(o, 0) != f) lv_obj_set_style_text_font(o, f, 0);
}

void ui_width(lv_obj_t *o, int32_t w)
{
    if (lv_obj_get_style_width(o, 0) != w) lv_obj_set_width(o, w);
}

lv_obj_t *ui_label(lv_obj_t *parent, const lv_font_t *font, lv_color_t color, const char *text)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, color, 0);
    lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_text(l, text ? text : "");
    return l;
}

lv_obj_t *ui_button(lv_obj_t *parent, const char *text, lv_color_t bg, lv_event_cb_t cb)
{
    lv_obj_t *b = lv_button_create(parent);
    lv_obj_set_style_bg_color(b, bg, 0);
    lv_obj_set_style_radius(b, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_set_style_pad_hor(b, 22, 0);
    lv_obj_set_style_pad_ver(b, 12, 0);
    lv_obj_t *l = ui_label(b, &dial_font_20, DIAL_COLOR_TEXT, text);
    lv_obj_center(l);
    if (cb) lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, NULL);
    return b;
}

static lv_obj_t *s_toast;

static void toast_hide(lv_timer_t *t)
{
    if (s_toast) lv_obj_set_hidden(s_toast, true);
}

void ui_toast(const char *text)
{
    if (!s_toast) {
        s_toast = lv_label_create(lv_layer_top());
        lv_obj_set_style_text_font(s_toast, &dial_font_16, 0);
        lv_obj_set_style_text_color(s_toast, DIAL_COLOR_TEXT, 0);
        lv_obj_set_style_bg_color(s_toast, DIAL_COLOR_SURFACE, 0);
        lv_obj_set_style_bg_opa(s_toast, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(s_toast, 16, 0);
        lv_obj_set_style_pad_hor(s_toast, 14, 0);
        lv_obj_set_style_pad_ver(s_toast, 8, 0);
        /* top of the core (docs/13 §1.7): never over the cards at the bottom */
        lv_obj_set_style_max_width(s_toast, 180, 0);
        lv_obj_set_style_text_align(s_toast, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_align(s_toast, LV_ALIGN_CENTER, 0, -60);
    }
    lv_label_set_text(s_toast, text);
    lv_obj_set_hidden(s_toast, false);
    /* one restartable timer: an older toast's timer must not hide this one early */
    static lv_timer_t *t;
    if (!t) {
        t = lv_timer_create(toast_hide, 2200, NULL);
        lv_timer_set_auto_delete(t, false);
    }
    lv_timer_set_repeat_count(t, 1);
    lv_timer_reset(t);
    lv_timer_resume(t);
    dial_haptic_play(DIAL_HAPTIC_SOFT);
}

/* ------------------------------------------------------------ app lifecycle */

static void app_tick(lv_timer_t *t)
{
    if (s_app && s_app->tick) s_app->tick();
}

static void knob_router(int steps)
{
    if (sheets_on_knob(steps)) return;
    if (s_app) {
        if (s_app->on_knob) s_app->on_knob(steps);
    } else {
        ui_launcher_on_knob(steps);
    }
}

static void back_cb(lv_event_t *e)
{
    ui_shell_back();
}

/* Hold ‹: straight to the Launcher, however deep. */
static void back_hold_cb(lv_event_t *e)
{
    dial_haptic_play(DIAL_HAPTIC_CLICK);
    ui_shell_close();
}

/* Back is ‹ or a swipe right; up and down from the edges are the centres (sheets.c). */
static void gesture_cb(lv_event_t *e)
{
    if (lv_indev_get_gesture_dir(lv_indev_active()) == LV_DIR_RIGHT) ui_shell_back();
}

/* Depth dots above the ‹: one per screen past the app's first. */
static lv_obj_t *s_dots;
static int s_dots_n = -1;

static void dots_update(void)
{
    if (!s_dots || !s_app || !s_app->depth) return;
    int n = s_app->depth() - 1;
    if (n < 0) n = 0;
    if (n > 4) n = 4;
    if (n == s_dots_n) return;
    s_dots_n = n;
    lv_obj_clean(s_dots);
    for (int i = 0; i < n; i++) {
        lv_obj_t *d = lv_obj_create(s_dots);
        lv_obj_remove_style_all(d);
        lv_obj_set_size(d, 4, 4);
        lv_obj_set_style_radius(d, 2, 0);
        lv_obj_set_style_bg_color(d, DIAL_COLOR_MUTED, 0);
        lv_obj_set_style_bg_opa(d, LV_OPA_COVER, 0);
    }
}

static void dots_tick(lv_timer_t *t)
{
    dots_update();
}

static void dots_del_cb(lv_event_t *e)
{
    lv_timer_delete(lv_event_get_user_data(e));
    s_dots = NULL;
}

void ui_shell_switch(const dial_app_t *app)
{
    if (s_app == app) return;
    if (s_app) ui_shell_close();
    ui_shell_open(app);
}

void ui_shell_open(const dial_app_t *app)
{
    if (s_app) return;
    dial_haptic_play(DIAL_HAPTIC_CLICK);
    s_app = app;
    dial_ui_knob_stop(); /* no coast carried into the app */
    dial_ui_set_knob_mode(KD_FREE); /* each app starts free; editors narrow it */
    s_app_scr = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(s_app_scr, DIAL_COLOR_BG, 0);
    lv_obj_set_scrollable(s_app_scr, false);
    lv_obj_add_event_cb(s_app_scr, gesture_cb, LV_EVENT_GESTURE, NULL);
    app->open(s_app_scr);

    /* Back pill at the top: always in the same place, big enough for a thumb. */
    lv_obj_t *back = lv_button_create(s_app_scr);
    lv_obj_set_size(back, 76, 40);
    lv_obj_align(back, LV_ALIGN_TOP_MID, 0, 14);
    lv_obj_set_style_bg_color(back, DIAL_COLOR_SURFACE, 0);
    lv_obj_set_style_radius(back, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_shadow_width(back, 0, 0);
    lv_obj_set_ext_click_area(back, 12);
    lv_obj_add_event_cb(back, back_cb, LV_EVENT_SHORT_CLICKED, NULL);
    lv_obj_add_event_cb(back, back_hold_cb, LV_EVENT_LONG_PRESSED, NULL);
    lv_obj_t *bl = ui_label(back, &dial_font_20, DIAL_COLOR_MUTED, LV_SYMBOL_LEFT);
    lv_obj_center(bl);
    /* depth: small dots above the ‹ (an app that tells its depth) */
    s_dots_n = -1;
    s_dots = NULL;
    if (app->depth) {
        s_dots = lv_obj_create(s_app_scr);
        lv_obj_remove_style_all(s_dots);
        lv_obj_set_size(s_dots, 40, 4);
        lv_obj_align_to(s_dots, back, LV_ALIGN_OUT_TOP_MID, 0, -3);
        lv_obj_set_flex_flow(s_dots, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(s_dots, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_column(s_dots, 3, 0);
        lv_obj_set_clickable(s_dots, false);
        dots_update();
        lv_timer_t *dt = lv_timer_create(dots_tick, 150, NULL);
        lv_obj_add_event_cb(s_dots, dots_del_cb, LV_EVENT_DELETE, dt);
    }

    if (app->tick) {
        app->tick();
        s_app_timer = lv_timer_create(app_tick, 500, NULL);
    }
    lv_screen_load_anim(s_app_scr, LV_SCREEN_LOAD_ANIM_FADE_IN, 160, 0, false);
}

const dial_app_t *ui_shell_app(void)
{
    return s_app;
}

void ui_shell_close(void)
{
    if (!s_app) return;
    if (s_app_timer) {
        lv_timer_delete(s_app_timer);
        s_app_timer = NULL;
    }
    if (s_app->close) s_app->close();
    s_app = NULL;
    sheets_close();
    dial_ui_knob_stop();
    dial_ui_set_knob_mode(KD_FREE);
    lv_screen_load_anim(s_launcher, LV_SCREEN_LOAD_ANIM_FADE_IN, 160, 0, true); /* deletes the app screen */
    s_app_scr = NULL;
}

void ui_shell_back(void)
{
    if (!s_app) return;
    dial_haptic_play(DIAL_HAPTIC_TICK);
    if (s_app->back && s_app->back()) return;
    ui_shell_close();
}

/* ------------------------------------------------------------ OTA overlay */

static lv_obj_t *s_ota, *s_ota_arc, *s_ota_pct, *s_ota_msg, *s_ota_title;

/* Safety net under the workers' own timeouts: a screen with no change for
 * 2 min can be closed with a tap (the update itself is not cancelled). */
static uint32_t s_ota_sig, s_ota_sig_at, s_ota_dismissed;
static bool s_ota_stuck;

static void ota_tap(lv_event_t *e)
{
    if (!s_ota_stuck) return;
    s_ota_dismissed = s_ota_sig;
    lv_obj_set_hidden(s_ota, true);
}

static void ota_overlay_build(void)
{
    s_ota = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(s_ota);
    lv_obj_set_size(s_ota, DIAL_LCD_W, DIAL_LCD_H);
    lv_obj_set_style_bg_color(s_ota, DIAL_COLOR_BG, 0);
    lv_obj_set_style_bg_opa(s_ota, LV_OPA_COVER, 0);
    lv_obj_set_clickable(s_ota, true); /* swallow touches during an update */
    lv_obj_add_event_cb(s_ota, ota_tap, LV_EVENT_CLICKED, NULL);
    lv_obj_set_hidden(s_ota, true);

    s_ota_arc = lv_arc_create(s_ota);
    lv_obj_set_size(s_ota_arc, 340, 340);
    lv_obj_center(s_ota_arc);
    lv_arc_set_bg_angles(s_ota_arc, 0, 360);
    lv_arc_set_rotation(s_ota_arc, 270);
    lv_arc_set_range(s_ota_arc, 0, 100);
    lv_obj_remove_style(s_ota_arc, NULL, LV_PART_KNOB);
    lv_obj_set_clickable(s_ota_arc, false);
    lv_obj_set_style_arc_width(s_ota_arc, 14, LV_PART_MAIN);
    lv_obj_set_style_arc_width(s_ota_arc, 14, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(s_ota_arc, DIAL_COLOR_SURFACE, LV_PART_MAIN);
    lv_obj_set_style_arc_color(s_ota_arc, DIAL_COLOR_ACCENT, LV_PART_INDICATOR);

    lv_obj_t *icon = ui_label(s_ota, &dial_icons_64, DIAL_COLOR_ACCENT, DIAL_ICON_DOWNLOAD);
    lv_obj_align(icon, LV_ALIGN_CENTER, 0, -84);
    s_ota_title = ui_label(s_ota, &dial_font_16, DIAL_COLOR_MUTED, "");
    lv_obj_align(s_ota_title, LV_ALIGN_CENTER, 0, -38);
    s_ota_pct = ui_label(s_ota, &dial_font_56, DIAL_COLOR_TEXT, "0%");
    lv_obj_align(s_ota_pct, LV_ALIGN_CENTER, 0, 6);
    s_ota_msg = ui_label(s_ota, &dial_font_20, DIAL_COLOR_MUTED, "");
    lv_obj_set_width(s_ota_msg, 240);
    lv_label_set_long_mode(s_ota_msg, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_align(s_ota_msg, LV_ALIGN_CENTER, 0, 74);
}

static bool ota_active(ota_phase_t p)
{
    return p == OTA_RECEIVING || p == OTA_VERIFYING || p == OTA_REBOOTING;
}

static void ota_overlay_tick(lv_timer_t *t)
{
    static int src;             /* 0 none, 1 DialOS, 2 DialCore */
    static bool failing;
    static uint32_t failed_at;
    const char *m1, *v1, *m2, *v2;
    int pct2;
    ota_phase_t p1 = ota_phase(&m1, &v1);
    ota_phase_t p2 = dcota_phase(&pct2, &m2, &v2);
    /* DialOS's own update wins; otherwise DialCore's (relayed over DialLink). */
    if (!failing) {
        ota_phase_t ps = src == 1 ? p1 : p2;
        bool ended = ps == OTA_FAILED || ps == OTA_UPTODATE;
        src = ota_active(p1) ? 1 : ota_active(p2) ? 2 : (src && ended) ? src : 0;
    }
    if (!src) {
        lv_obj_set_hidden(s_ota, true);
        return;
    }
    bool dc = src == 2;
    ota_phase_t p = dc ? p2 : p1;
    const char *msg = dc ? m2 : m1, *ver = dc ? v2 : v1;
    int pct = dc ? pct2 : ota_progress();
    if (p == OTA_FAILED || p == OTA_UPTODATE) {
        bool ok = p == OTA_UPTODATE;
        if (!failing) {
            failing = true;
            failed_at = lv_tick_get();
            dial_haptic_play(ok ? DIAL_HAPTIC_SOFT : DIAL_HAPTIC_BUZZ);
            lv_obj_set_style_arc_color(s_ota_arc, ok ? DIAL_COLOR_OK : DIAL_COLOR_BAD, LV_PART_INDICATOR);
            lv_arc_set_value(s_ota_arc, 100);
            bool ch = dc && dcota_chained();
            lv_label_set_text(s_ota_title, ch ? "Dial · 2 de 2" : dc ? "DialCore" : "DialOS");
            lv_label_set_text(s_ota_pct, ok ? ver : "!");
            if (ok) lv_label_set_text(s_ota_msg, ch ? "Tudo atualizado: DialOS e DialCore" : "Já está na versão mais recente");
            else lv_label_set_text_fmt(s_ota_msg, ch ? "DialOS ok. DialCore falhou: %s" : "Falhou: %s", msg);
            lv_obj_set_hidden(s_ota, false);
            lv_obj_move_foreground(s_ota);
        }
        if (lv_tick_elaps(failed_at) > (ok ? 2500u : 6000u)) {
            failing = false;
            src = 0; /* the source stays FAILED until the next attempt */
            lv_obj_set_hidden(s_ota, true);
        }
        return;
    }
    if (p == OTA_IDLE && dc && dcota_chained()) return; /* between DialCore's reboot and "tudo atualizado" */
    if (p == OTA_IDLE) {
        if (dc && failing == false) dial_haptic_play(DIAL_HAPTIC_SOFT); /* DialCore back with the new version */
        src = 0;
        lv_obj_set_hidden(s_ota, true);
        return;
    }
    uint32_t sig = (uint32_t)src * 0x9E3779B1u ^ (uint32_t)p * 0x85EBCA6Bu ^ (uint32_t)(pct + 7) * 0xC2B2AE35u;
    for (const char *c = msg; *c; c++) sig = sig * 31 + (uint8_t)*c;
    if (sig != s_ota_sig) {
        s_ota_sig = sig;
        s_ota_sig_at = lv_tick_get();
        s_ota_stuck = false;
        s_ota_dismissed = 0;
    } else if (lv_tick_elaps(s_ota_sig_at) > 120000) {
        s_ota_stuck = true;
    }
    if (s_ota_dismissed && s_ota_dismissed == sig) return;
    if (lv_obj_is_hidden(s_ota)) {
        lv_obj_set_style_arc_color(s_ota_arc, DIAL_COLOR_ACCENT, LV_PART_INDICATOR);
        lv_obj_set_hidden(s_ota, false);
        lv_obj_move_foreground(s_ota);
    }
    /* One update in two steps: DialOS is the first half of the ring, DialCore
       (right after the reboot) the second. */
    bool two = !dc || dcota_chained();
    lv_label_set_text(s_ota_title, !two ? "DialCore" : dc ? "Dial · 2 de 2: DialCore" : "Dial · 1 de 2: DialOS");
    if (pct < 0) pct = 0;
    if (two) pct = dc ? 50 + pct / 2 : pct / 2;
    lv_arc_set_value(s_ota_arc, pct);
    lv_label_set_text_fmt(s_ota_pct, "%d%%", pct);
    switch (p) {
    case OTA_RECEIVING:
        if (dc) lv_label_set_text(s_ota_msg, msg);
        else lv_label_set_text_fmt(s_ota_msg, "Atualizando%s%s", ver[0] ? " para " : "...", ver);
        break;
    case OTA_VERIFYING: lv_label_set_text(s_ota_msg, dc ? msg : "Verificando imagem"); break;
    case OTA_REBOOTING:
        lv_label_set_text(s_ota_msg, dc ? "DialCore reiniciando" : "Reiniciando; depois vem o DialCore");
        break;
    default: break;
    }
    if (s_ota_stuck) lv_label_set_text(s_ota_msg, "Sem progresso há 2 min. Toque para fechar");
}

/* ------------------------------------------------------------ boot */

bool ui_shell_busy(void)
{
    return (s_ota && !lv_obj_is_hidden(s_ota)) || ui_wifi_visible() || zp_busy();
}

/* Battery warnings (power.c): toast + haptic, in the UI task. */
static void on_power(uint8_t d, uint8_t id, const void *data, size_t len, void *arg)
{
    const bus_text_t *t = data;
    if (len < sizeof(*t)) return;
    ui_toast(t->text);
    if (t->haptic) dial_haptic_play(t->haptic);
    alerts_post(DIAL_ICON_BATTERY, 0xEF4444, "Bateria", t->text);
    sheets_refresh();
}

/* A new notification from the iPad/iPhone (ANCS): a toast; a call also wakes the screen. */
static void on_notif(uint8_t d, uint8_t id, const void *data, size_t len, void *arg)
{
    const bus_notif_t *e = data;
    if (len < sizeof(*e)) return;
    sheets_refresh();
    if (e->event != DL_NOTIF_ADDED) return;
    if (e->flags & (DL_NOTIF_F_PREEXISTING | DL_NOTIF_F_SILENT)) return;
    alerts_bump();
    if (alerts_dnd()) return; /* Não perturbe: only in the Central de avisos */
    static dl_notif_t n[NOTIF_MAX];
    int k = notif_list(n, NOTIF_MAX);
    for (int i = 0; i < k; i++) {
        if (n[i].uid != e->uid) continue;
        char t[96];
        snprintf(t, sizeof(t), "%s · %s", notif_app_name(n[i].app), n[i].title[0] ? n[i].title : n[i].msg);
        if (e->category == DL_NCAT_CALL) idle_wake();
        ui_toast(t);
        if (e->category == DL_NCAT_CALL) dial_haptic_play(DIAL_HAPTIC_BUZZ);
        return;
    }
}

void ui_shell_build(void)
{
    bus_ui_attach();
    bus_on_ui(BUS_POWER, BUS_POWER_WARN, on_power, NULL);
    bus_on_ui(BUS_LINK, BUS_LINK_NOTIF, on_notif, NULL);
    s_launcher = lv_screen_active();
    lv_obj_set_style_bg_color(s_launcher, DIAL_COLOR_BG, 0);
    lv_obj_set_scrollable(s_launcher, false);
    ui_launcher_build(s_launcher);
    ota_overlay_build();
    ui_wifi_build();
    lv_timer_create(ota_overlay_tick, 150, NULL);
    screen_policy_start();
    idle_start();
    tmr_start_engine();
    dial_ui_set_knob_cb(knob_router);
    sheets_init();
}
