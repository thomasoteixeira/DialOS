/*
 * Launcher: one app at a time in the middle of the round screen, the knob
 * moves through them (with a haptic detent per step), a tap opens it.
 * Dots along the bottom of the bezel show where you are in the list.
 * Top: clock (SNTP) and a one-line status (Wi-Fi, power).
 */
#include <stdio.h>
#include <time.h>

#include "apps.h"
#include "bus.h"
#include "dial_bsp.h"
#include "net.h"
#include "power.h"
#include "ui.h"

void ui_shell_open(const dial_app_t *app);

/* Built-in apps, with the installed packages inserted after the Casa apps. */
static const dial_app_t *const s_builtin[] = {
    &app_casa_araruama, &app_casa_sp, &app_zprobe, &app_mesa, &app_timer, &app_lanterna, &app_settings,
};
#define N_BUILTIN (int)(sizeof(s_builtin) / sizeof(s_builtin[0]))
#define N_MAX (N_BUILTIN + APPS_MAX)
#define PKG_AT 2 /* after Casa Araruama and Casa São Paulo */

static const dial_app_t *s_apps[N_MAX];
static int N_APPS;
static uint32_t s_apps_gen = UINT32_MAX;

#define DOT_RADIUS 164 /* px from the centre */
#define DOT_STEP_DEG 11

static int s_sel = -1;
static lv_obj_t *s_scr, *s_hero, *s_circle, *s_icon, *s_name, *s_sub;
static lv_obj_t *s_dots[N_MAX];
static lv_obj_t *s_clock, *s_status;

static void anim_x(void *obj, int32_t v)
{
    lv_obj_set_style_translate_x(obj, v, 0);
}

/* Rebuild the list when a package was installed or removed (UI lock held). */
static void sync_list(void)
{
    uint32_t g = apps_generation();
    if (g == s_apps_gen) return;
    s_apps_gen = g;
    const dial_app_t *cur = s_sel >= 0 && s_sel < N_APPS ? s_apps[s_sel] : &app_settings;
    int n = 0;
    for (int i = 0; i < PKG_AT; i++) s_apps[n++] = s_builtin[i];
    for (int i = 0; i < apps_count() && n < N_MAX; i++) s_apps[n++] = &apps_get(i)->app;
    for (int i = PKG_AT; i < N_BUILTIN; i++) s_apps[n++] = s_builtin[i];
    for (int i = N_APPS; i < n; i++) {
        s_dots[i] = lv_obj_create(s_scr);
        lv_obj_remove_style_all(s_dots[i]);
        lv_obj_set_style_radius(s_dots[i], LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_opa(s_dots[i], LV_OPA_COVER, 0);
        lv_obj_set_clickable(s_dots[i], false);
    }
    for (int i = n; i < N_APPS; i++) lv_obj_delete(s_dots[i]);
    N_APPS = n;
    s_sel = n - 1;
    for (int i = 0; i < n; i++) {
        if (s_apps[i] == cur) s_sel = i; /* same app stays selected (the removed one falls back to Ajustes) */
    }
}

static void show(int dir)
{
    const dial_app_t *a = s_apps[s_sel];
    lv_color_t c = lv_color_hex(a->color);
    lv_obj_set_style_bg_color(s_circle, c, 0);
    lv_obj_set_style_bg_grad_color(s_circle, lv_color_darken(c, LV_OPA_40), 0);
    lv_obj_set_style_shadow_color(s_circle, c, 0);
    lv_label_set_text(s_icon, a->icon);
    lv_label_set_text(s_name, a->name);
    lv_label_set_text(s_sub, a->subtitle);

    for (int i = 0; i < N_APPS; i++) {
        bool on = i == s_sel;
        lv_obj_set_size(s_dots[i], on ? 14 : 8, on ? 14 : 8);
        lv_obj_set_style_bg_color(s_dots[i], on ? c : lv_color_hex(0x3A4352), 0);
        /* Left to right along the bottom of the bezel (90 deg = bottom). */
        int32_t ang = 90 - (i - (N_APPS - 1) / 2) * DOT_STEP_DEG + ((N_APPS % 2) ? 0 : DOT_STEP_DEG / 2);
        int32_t x = 180 + (DOT_RADIUS * lv_trigo_cos(ang) >> LV_TRIGO_SHIFT);
        int32_t y = 180 + (DOT_RADIUS * lv_trigo_sin(ang) >> LV_TRIGO_SHIFT);
        int32_t r = on ? 7 : 4;
        lv_obj_set_pos(s_dots[i], x - r, y - r);
    }

    if (dir) {
        /* Icon and text slide in from the side the knob turned towards. No
         * opacity animation: it would force a full layer render per frame. */
        lv_obj_t *const objs[] = {s_icon, s_name, s_sub};
        for (int i = 0; i < 3; i++) {
            lv_anim_t an;
            lv_anim_init(&an);
            lv_anim_set_var(&an, objs[i]);
            lv_anim_set_duration(&an, 140);
            lv_anim_set_path_cb(&an, lv_anim_path_ease_out);
            lv_anim_set_exec_cb(&an, anim_x);
            lv_anim_set_values(&an, dir > 0 ? 28 : -28, 0);
            lv_anim_start(&an);
        }
    }
}

void ui_launcher_on_knob(int steps)
{
    sync_list();
    /* The dots run left to right along the bottom, where clockwise moves
       leftwards: a clockwise turn goes to the app on the left. */
    steps = -steps;
    s_sel = ((s_sel + steps) % N_APPS + N_APPS) % N_APPS;
    dial_haptic_play(DIAL_HAPTIC_TICK);
    show(steps > 0 ? 1 : -1);
}

static void open_cb(lv_event_t *e)
{
    if (apps_generation() != s_apps_gen) { /* the list moved under the finger: show it first */
        sync_list();
        show(0);
        return;
    }
    ui_shell_open(s_apps[s_sel]);
}

static void status_click_cb(lv_event_t *e)
{
    net_state_t n;
    net_get_state(&n);
    if (n.ap_mode || !n.connected) ui_wifi_open();
}

static void status_tick(lv_timer_t *t);
static void status_now(uint8_t d, uint8_t id, const void *data, size_t len, void *arg)
{
    status_tick(NULL);
}

static void status_tick(lv_timer_t *t)
{
    if (apps_generation() != s_apps_gen) {
        sync_list();
        show(0);
    }
    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    if (tm.tm_year > 120) {
        lv_label_set_text_fmt(s_clock, "%02d:%02d", tm.tm_hour, tm.tm_min);
    } else {
        lv_label_set_text(s_clock, "DialOS");
    }

    net_state_t n;
    net_get_state(&n);
    char wifi[96], pwr[32];
    if (n.ap_mode && !n.connected) {
        /* Setup mode: no clock (no internet), the network and its password instead (tap: QR code). */
        lv_obj_set_hidden(s_clock, true);
        lv_obj_align(s_status, LV_ALIGN_TOP_MID, 0, 22);
        lv_obj_set_style_text_color(s_status, DIAL_COLOR_WARN, 0);
        lv_label_set_text_fmt(s_status, LV_SYMBOL_WIFI " %s\nsenha %s", n.ap_ssid, n.ap_pass);
        return;
    }
    lv_obj_set_hidden(s_clock, false);
    lv_obj_align(s_status, LV_ALIGN_TOP_MID, 0, 58);
    lv_obj_set_style_text_color(s_status, DIAL_COLOR_MUTED, 0);
    if (n.connected) {
        snprintf(wifi, sizeof(wifi), LV_SYMBOL_WIFI " %d dBm", n.rssi);
    } else {
        snprintf(wifi, sizeof(wifi), LV_SYMBOL_WIFI " ...");
    }
    power_t pw;
    power_get(&pw);
    if (pw.usb) {
        /* plugged in: the bolt breathes (charging or full: the hardware cannot tell) */
        snprintf(pwr, sizeof(pwr), "%s", (lv_tick_get() / 1000) % 2 ? LV_SYMBOL_CHARGE : LV_SYMBOL_USB);
    } else {
        snprintf(pwr, sizeof(pwr), "%s %d%%", power_icon(&pw), pw.pct);
    }
    lv_obj_set_style_text_color(s_status, !pw.usb && pw.low ? DIAL_COLOR_BAD : DIAL_COLOR_MUTED, 0);
    lv_label_set_text_fmt(s_status, "%s   %s", wifi, pwr);
}

void ui_launcher_build(lv_obj_t *scr)
{
    s_clock = ui_label(scr, &dial_font_28, DIAL_COLOR_TEXT, "");
    lv_obj_align(s_clock, LV_ALIGN_TOP_MID, 0, 22);
    s_status = ui_label(scr, &dial_font_16, DIAL_COLOR_MUTED, "");
    lv_obj_align(s_status, LV_ALIGN_TOP_MID, 0, 58);
    lv_obj_set_clickable(s_status, true);
    lv_obj_set_ext_click_area(s_status, 16);
    lv_obj_add_event_cb(s_status, status_click_cb, LV_EVENT_CLICKED, NULL);

    /* The hero: everything that slides when the knob turns. */
    s_hero = lv_obj_create(scr);
    lv_obj_remove_style_all(s_hero);
    lv_obj_set_size(s_hero, 300, 250);
    lv_obj_align(s_hero, LV_ALIGN_CENTER, 0, 30);
    lv_obj_set_clickable(s_hero, true);
    lv_obj_add_event_cb(s_hero, open_cb, LV_EVENT_CLICKED, NULL);

    s_circle = lv_obj_create(s_hero);
    lv_obj_remove_style_all(s_circle);
    lv_obj_set_size(s_circle, 136, 136);
    lv_obj_align(s_circle, LV_ALIGN_TOP_MID, 0, 6);
    lv_obj_set_style_radius(s_circle, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(s_circle, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_grad_dir(s_circle, LV_GRAD_DIR_VER, 0);
    lv_obj_set_style_shadow_width(s_circle, 32, 0);
    lv_obj_set_style_shadow_opa(s_circle, LV_OPA_40, 0);
    lv_obj_set_clickable(s_circle, false);
    s_icon = ui_label(s_circle, &dial_icons_64, lv_color_white(), "");
    lv_obj_center(s_icon);

    s_name = ui_label(s_hero, &dial_font_28, DIAL_COLOR_TEXT, "");
    lv_obj_align(s_name, LV_ALIGN_TOP_MID, 0, 160);
    s_sub = ui_label(s_hero, &dial_font_16, DIAL_COLOR_MUTED, "");
    lv_obj_align(s_sub, LV_ALIGN_TOP_MID, 0, 196);

    s_scr = scr;
    sync_list();
    show(0);
    status_tick(NULL);
    lv_timer_create(status_tick, 1000, NULL);
    /* Wi-Fi, Home Assistant and battery changes show at once, not on the next tick */
    bus_on_ui(BUS_NET, 0, status_now, NULL);
    bus_on_ui(BUS_HA, 0, status_now, NULL);
    bus_on_ui(BUS_POWER, 0, status_now, NULL);
}
