/*
 * Launcher: the apps as cards around the ring (docs/13), the focused one in
 * the centre; the knob moves, a tap opens. Like every menu, the ring collapses
 * to a line after 1.2 s and the band below the centre shows Wi-Fi and battery.
 * Top (the gap where apps have the back button): the clock, or the setup
 * network and its password while the Dial has no Wi-Fi. The last app opened
 * keeps the focus, across reboots too.
 */
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "alerts.h"
#include "apps.h"
#include "bus.h"
#include "dial_bsp.h"
#include "net.h"
#include "power.h"
#include "settings.h"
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
static ui_ring_item_t s_items[N_MAX];
static int N_APPS;
static uint32_t s_apps_gen = UINT32_MAX;

static lv_obj_t *s_scr, *s_top, *s_new; /* s_new: unseen notices (swipe down) */
static ui_ring_menu_t s_menu;

static void open_app(int i);
static void status_tick(lv_timer_t *t);

/* The focus by app name: survives a package install and a reboot. */
static int last_index(void)
{
    uint8_t h = settings_get_u8("lastapp", 0xFF);
    for (int i = 0; i < N_APPS; i++) {
        const char *n = s_apps[i]->name;
        uint8_t x = 0;
        for (; *n; n++) x = (uint8_t)(x * 31 + (uint8_t)*n);
        if (x == h) return i;
    }
    return N_APPS - 1; /* none yet: Casa Araruama, the first on the left */
}

static void remember(int i)
{
    const char *n = s_apps[i]->name;
    uint8_t x = 0;
    for (; *n; n++) x = (uint8_t)(x * 31 + (uint8_t)*n);
    if (settings_get_u8("lastapp", 0xFF) != x) settings_set_u8("lastapp", x);
}

/* (Re)build the ring when a package was installed or removed (UI lock held). */
static void sync_list(void)
{
    uint32_t g = apps_generation();
    if (g == s_apps_gen) return;
    s_apps_gen = g;
    const dial_app_t *cur = s_menu.root && s_menu.focus < N_APPS ? s_apps[s_menu.focus] : NULL;
    const dial_app_t *order[N_MAX];
    int n = 0;
    for (int i = 0; i < PKG_AT; i++) order[n++] = s_builtin[i];
    for (int i = 0; i < apps_count() && n < N_MAX && n < UI_RING_MAX - 1; i++) order[n++] = &apps_get(i)->app;
    for (int i = PKG_AT; i < N_BUILTIN; i++) order[n++] = s_builtin[i];
    /* read left to right: the Casas top left, Ajustes top right. The ring
       counts clockwise from the top right, so the list goes in reversed. */
    for (int i = 0; i < n; i++) s_apps[i] = order[n - 1 - i];
    N_APPS = n;
    int focus = -1;
    for (int i = 0; i < n; i++) {
        s_items[i] = (ui_ring_item_t){s_apps[i]->icon, s_apps[i]->name, s_apps[i]->color};
        if (s_apps[i] == cur) focus = i;
    }
    if (focus < 0) focus = last_index();
    if (s_menu.root) lv_obj_delete(s_menu.root);
    ui_ring_menu(&s_menu, s_scr, s_items, n, focus, open_app, NULL);
    lv_obj_move_to_index(s_menu.root, 0); /* under the clock (its tap opens the Wi-Fi setup) */
    status_tick(NULL);
}

static void show_sub(void)
{
    if (s_menu.root) ui_ring_menu_sub(&s_menu, s_apps[s_menu.focus]->subtitle, DIAL_COLOR_MUTED);
}

void ui_launcher_on_knob(int steps)
{
    sync_list();
    /* turning right goes to the next app, to the right along the bottom */
    if (ui_ring_menu_knob(&s_menu, -steps)) show_sub();
}

static void open_app(int i)
{
    if (apps_generation() != s_apps_gen) { /* the list moved under the finger: show it first */
        sync_list();
        return;
    }
    remember(i);
    ui_shell_open(s_apps[i]);
}

static void top_click_cb(lv_event_t *e)
{
    net_state_t n;
    net_get_state(&n);
    if (n.ap_mode || !n.connected) ui_wifi_open();
}

static void status_now(uint8_t d, uint8_t id, const void *data, size_t len, void *arg)
{
    status_tick(NULL);
}

static void status_tick(lv_timer_t *t)
{
    if (apps_generation() != s_apps_gen) sync_list();
    show_sub();
    lv_obj_set_hidden(s_new, alerts_unseen() == 0);
    lv_obj_align_to(s_new, s_top, LV_ALIGN_OUT_RIGHT_MID, 6, 0);
    net_state_t n;
    net_get_state(&n);
    if (n.ap_mode && !n.connected) {
        /* setup mode: no clock (no internet), the network and its password (tap: QR code) */
        lv_obj_set_style_text_font(s_top, &dial_font_16, 0);
        lv_obj_set_style_text_color(s_top, DIAL_COLOR_WARN, 0);
        lv_label_set_text_fmt(s_top, LV_SYMBOL_WIFI " %s\nsenha %s", n.ap_ssid, n.ap_pass);
        ui_ring_menu_status(&s_menu, DIAL_COLOR_WARN, "toque no topo: QR code");
        return;
    }
    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    lv_obj_set_style_text_font(s_top, &dial_font_28, 0);
    lv_obj_set_style_text_color(s_top, DIAL_COLOR_TEXT, 0);
    if (tm.tm_year > 120) lv_label_set_text_fmt(s_top, "%02d:%02d", tm.tm_hour, tm.tm_min);
    else lv_label_set_text(s_top, "DialOS");

    char wifi[32], pwr[40], line[80];
    if (n.connected) snprintf(wifi, sizeof(wifi), LV_SYMBOL_WIFI " %d", n.rssi);
    else snprintf(wifi, sizeof(wifi), LV_SYMBOL_WIFI " ...");
    power_t pw;
    power_get(&pw);
    if (pw.usb) snprintf(pwr, sizeof(pwr), LV_SYMBOL_CHARGE " USB");
    else if (pw.minutes_left > 0 && pw.minutes_left < 60) snprintf(pwr, sizeof(pwr), "%s %d%% · ~%d min", power_icon(&pw), pw.pct, pw.minutes_left);
    else if (pw.minutes_left >= 60) snprintf(pwr, sizeof(pwr), "%s %d%% · ~%d h", power_icon(&pw), pw.pct, (pw.minutes_left + 30) / 60);
    else snprintf(pwr, sizeof(pwr), "%s %d%%", power_icon(&pw), pw.pct);
    snprintf(line, sizeof(line), "%s · %s", wifi, pwr);
    ui_ring_menu_status_text(&s_menu, line);
}

void ui_launcher_build(lv_obj_t *scr)
{
    s_scr = scr;
    /* the top gap: the clock (or the setup network) */
    s_top = ui_label(scr, &dial_font_28, DIAL_COLOR_TEXT, "");
    lv_obj_align(s_top, LV_ALIGN_TOP_MID, 0, 18);
    lv_obj_set_clickable(s_top, true);
    lv_obj_set_ext_click_area(s_top, 16);
    lv_obj_add_event_cb(s_top, top_click_cb, LV_EVENT_CLICKED, NULL);
    s_new = lv_obj_create(scr);
    lv_obj_remove_style_all(s_new);
    lv_obj_set_size(s_new, 8, 8);
    lv_obj_set_style_radius(s_new, 4, 0);
    lv_obj_set_style_bg_color(s_new, DIAL_COLOR_BAD, 0);
    lv_obj_set_style_bg_opa(s_new, LV_OPA_COVER, 0);
    lv_obj_set_clickable(s_new, false);
    lv_obj_set_hidden(s_new, true);
    sync_list();
    lv_timer_create(status_tick, 1000, NULL);
    /* Wi-Fi, Home Assistant and battery changes show at once, not on the next tick */
    bus_on_ui(BUS_NET, 0, status_now, NULL);
    bus_on_ui(BUS_HA, 0, status_now, NULL);
    bus_on_ui(BUS_POWER, 0, status_now, NULL);
    bus_on_ui(BUS_LINK, 0, status_now, NULL);
}
