/*
 * Wi-Fi setup screen (top layer): while the setup network is up, a QR code
 * that the iPhone camera turns into "Join network DialOS-XXXX"; iOS then
 * opens the network page by itself (captive portal, net.c). When the chosen
 * network connects: a check mark, a haptic, and the screen goes away.
 *
 * Opened by the lack of any saved network in range (can be dismissed: the
 * launcher keeps the name and password in its status line), or on purpose
 * from Ajustes > Wi-Fi, for a new place.
 */
#include <stdio.h>
#include <string.h>

#include "dial_bsp.h"
#include "net.h"
#include "ui.h"

static lv_obj_t *s_box, *s_qr, *s_hint, *s_name, *s_msg, *s_ok;
static bool s_dismissed, s_was_manual;
static uint32_t s_gen, s_ok_at, s_shown_at;
static char s_qr_text[112];

static void close_cb(lv_event_t *e)
{
    net_state_t n;
    net_get_state(&n);
    s_dismissed = true;
    lv_obj_set_hidden(s_box, true);
    dial_haptic_play(DIAL_HAPTIC_TICK);
    if (n.ap_manual) net_wifi_setup(false);
}

bool ui_wifi_visible(void)
{
    return s_box && !lv_obj_is_hidden(s_box);
}

void ui_wifi_open(void)
{
    s_dismissed = false;
    net_wifi_setup(true);
}

/* WIFI:T:WPA;S:<ssid>;P:<pass>;; with ; , : \ " escaped */
static void wifi_qr_text(char *out, size_t n, const char *ssid, const char *pass)
{
    char es[68], ep[24];
    const char *src[2] = {ssid, pass};
    char *dst[2] = {es, ep};
    size_t cap[2] = {sizeof(es), sizeof(ep)};
    for (int k = 0; k < 2; k++) {
        size_t o = 0;
        for (const char *c = src[k]; *c && o + 2 < cap[k]; c++) {
            if (strchr(";,:\\\"", *c)) dst[k][o++] = '\\';
            dst[k][o++] = *c;
        }
        dst[k][o] = 0;
    }
    snprintf(out, n, "WIFI:T:WPA;S:%s;P:%s;;", es, ep);
}

static void tick(lv_timer_t *t)
{
    net_state_t n;
    net_get_state(&n);
    uint32_t now = lv_tick_get();

    if (s_ok_at) { /* the check mark stays a moment */
        if (lv_tick_diff(now, s_ok_at) > 2500) {
            s_ok_at = 0;
            lv_obj_set_hidden(s_box, true);
        }
        return;
    }
    if (!n.ap_mode) {
        if (!lv_obj_is_hidden(s_box)) lv_obj_set_hidden(s_box, true);
        s_dismissed = false;
        s_was_manual = false;
        return;
    }
    if (n.ap_manual && !s_was_manual) s_dismissed = false; /* asked again from Ajustes */
    s_was_manual = n.ap_manual;
    if (s_dismissed) return;

    if (lv_obj_is_hidden(s_box)) {
        s_gen = n.join_gen;
        s_shown_at = now;
        lv_obj_set_hidden(s_qr, false);
        lv_obj_set_hidden(s_ok, true);
        lv_obj_set_hidden(s_name, false);
        lv_obj_set_style_text_color(s_msg, DIAL_COLOR_WARN, 0);
        lv_obj_set_hidden(s_box, false);
        lv_obj_move_foreground(s_box);
    }
    char q[112];
    wifi_qr_text(q, sizeof(q), n.ap_ssid, n.ap_pass);
    if (strcmp(q, s_qr_text)) {
        snprintf(s_qr_text, sizeof(s_qr_text), "%s", q);
        lv_qrcode_update(s_qr, s_qr_text, strlen(s_qr_text));
        lv_label_set_text_fmt(s_name, "%s · senha %s", n.ap_ssid, n.ap_pass);
    }
    if (n.join_gen != s_gen) { /* the network chosen on the phone connected */
        s_gen = n.join_gen;
        s_ok_at = now ? now : 1;
        lv_obj_set_hidden(s_qr, true);
        lv_obj_set_hidden(s_ok, false);
        lv_obj_set_hidden(s_name, true);
        lv_label_set_text(s_hint, "Conectado");
        lv_label_set_text_fmt(s_msg, "%s", n.ssid);
        lv_obj_set_style_text_color(s_msg, DIAL_COLOR_OK, 0);
        dial_haptic_play(DIAL_HAPTIC_SOFT);
        return;
    }
    lv_label_set_text(s_hint, n.ap_clients ? "Escolha a rede no iPhone" : "Aponte a câmera do iPhone");
    lv_label_set_text(s_msg, n.wifi_msg);
    /* Without a network on purpose nobody may be around: step aside after 5 min. */
    if (!n.ap_manual && !n.ap_clients && lv_tick_diff(now, s_shown_at) > 5 * 60 * 1000) {
        s_dismissed = true;
        lv_obj_set_hidden(s_box, true);
    }
}

void ui_wifi_build(void)
{
    s_box = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(s_box);
    lv_obj_set_size(s_box, DIAL_LCD_W, DIAL_LCD_H);
    lv_obj_set_style_bg_color(s_box, DIAL_COLOR_BG, 0);
    lv_obj_set_style_bg_opa(s_box, LV_OPA_COVER, 0);
    lv_obj_set_clickable(s_box, true); /* swallow touches */
    lv_obj_set_hidden(s_box, true);

    lv_obj_t *x = lv_button_create(s_box);
    lv_obj_set_size(x, 76, 40);
    lv_obj_align(x, LV_ALIGN_TOP_MID, 0, 14);
    lv_obj_set_style_bg_color(x, DIAL_COLOR_SURFACE, 0);
    lv_obj_set_style_radius(x, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_shadow_width(x, 0, 0);
    lv_obj_set_ext_click_area(x, 12);
    lv_obj_add_event_cb(x, close_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *xl = ui_label(x, &dial_font_20, DIAL_COLOR_MUTED, LV_SYMBOL_CLOSE);
    lv_obj_center(xl);

    s_hint = ui_label(s_box, &dial_font_16, DIAL_COLOR_TEXT, "");
    lv_obj_align(s_hint, LV_ALIGN_TOP_MID, 0, 64);

    /* White quiet zone around the code: phones read it faster. */
    s_qr = lv_qrcode_create(s_box);
    lv_qrcode_set_size(s_qr, 150);
    lv_qrcode_set_dark_color(s_qr, lv_color_black());
    lv_qrcode_set_light_color(s_qr, lv_color_white());
    lv_obj_set_style_border_color(s_qr, lv_color_white(), 0);
    lv_obj_set_style_border_width(s_qr, 8, 0);
    lv_obj_align(s_qr, LV_ALIGN_CENTER, 0, 4);

    s_ok = ui_label(s_box, &dial_icons_64, DIAL_COLOR_OK, DIAL_ICON_OK);
    lv_obj_align(s_ok, LV_ALIGN_CENTER, 0, 4);
    lv_obj_set_hidden(s_ok, true);

    s_name = ui_label(s_box, &dial_font_16, DIAL_COLOR_MUTED, "");
    lv_obj_align(s_name, LV_ALIGN_CENTER, 0, 104);
    s_msg = ui_label(s_box, &dial_font_16, DIAL_COLOR_WARN, "");
    lv_obj_set_size(s_msg, 236, 22);
    lv_label_set_long_mode(s_msg, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_align(s_msg, LV_ALIGN_CENTER, 0, 128);

    lv_timer_create(tick, 250, NULL);
}
