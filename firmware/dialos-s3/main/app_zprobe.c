/*
 * ZProbe: the Cardputer's TH Zigbee Field Analyzer on the Dial (docs/06).
 *
 *   main       Ao vivo · Medir ponto · Interferência · Rede · Fase · Link
 *              knob = focus, tap = open
 *   Ao vivo    devices heard, strongest first           knob = scroll, tap = BEACON
 *   Medir      the points of points.txt with before/after scores
 *              tap = measure 30 s (ring), then the result page
 *   Interf.    energy on Zigbee 11..26 around the circle (C6 SURVEY) and the
 *              Wi-Fi reaching each channel (S3 scan)   knob = channel, tap = again
 *   Rede       SCAN: find the network (PAN) and follow its channel
 *   Fase       baseline <-> depois (tap twice to confirm)
 *
 * The engine (zp.c) talks to the c6-probe over ESP-NOW through DialCore and
 * writes the same /zigbee files as the Cardputer. Opening the app turns
 * DialCore's radio on; closing it turns it off.
 */
#include <stdio.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "bus.h"
#include "ui.h"
#include "zp.h"

#define LIVE_MAX 40
#define PTS_MAX 160
#define C_ACCENT 0x8B5CF6
#define C_ORANGE lv_color_hex(0xFF8A3D)

typedef enum { V_MAIN, V_LIVE, V_POINTS, V_CAPTURE, V_RESULT, V_INTERF } view_t;
enum { M_LIVE, M_POINTS, M_INTERF, M_NET, M_PHASE, M_LINK, M_N };

static lv_obj_t *s_scr, *s_view;
static view_t s_v;
static int s_focus, s_n;
static lv_obj_t *s_rows[PTS_MAX];

/* main */
static lv_obj_t *s_dot, *s_status, *s_sub[M_N];
static int64_t s_phase_tap_us;
static bus_sub_t s_notice_sub; /* ZProbe notices, while the app is open */

/* live */
static lv_obj_t *s_live_hdr, *s_live_lbl[LIVE_MAX], *s_live_val[LIVE_MAX];
static zp_live_row_t s_live[LIVE_MAX];
static int s_live_top;

/* points / capture / result */
static zp_point_t *s_pts;
static int s_npts, s_sel;
static char s_loc[32];
static lv_obj_t *s_arc, *s_cap_sec, *s_cap_info;
static bool s_cap_done_seen;

/* interference */
static lv_obj_t *s_bar[16], *s_if_net_mark, *s_if_title, *s_if_l1, *s_if_l2, *s_if_l3, *s_if_l4, *s_if_l5;
static int s_if_sel = -1;

static void show(view_t v);

/* ------------------------------------------------------------ helpers */

static lv_color_t rssi_color(int r)
{
    if (r >= -65) return DIAL_COLOR_OK;
    if (r >= -75) return DIAL_COLOR_WARN;
    if (r >= -82) return C_ORANGE;
    return DIAL_COLOR_BAD;
}

static lv_color_t score_color(int s)
{
    if (s < 0) return DIAL_COLOR_MUTED;
    if (s >= 75) return DIAL_COLOR_OK;
    if (s >= 50) return DIAL_COLOR_WARN;
    if (s >= 30) return C_ORANGE;
    return DIAL_COLOR_BAD;
}

static lv_color_t interf_color(int v)
{
    if (v < 0) return DIAL_COLOR_MUTED;
    if (v < 25) return DIAL_COLOR_OK;
    if (v < 50) return DIAL_COLOR_WARN;
    return DIAL_COLOR_BAD;
}

static const char *link_text(const zp_status_t *s, char *buf, size_t n)
{
    switch (s->link) {
    case ZP_NO_CORE: return s->msg[0] ? s->msg : "DialCore não responde";
    case ZP_HUNT: snprintf(buf, n, "procurando o C6 (canal %d)", s->enow_ch); return buf;
    case ZP_MIG: snprintf(buf, n, "pedindo o canal %d", s->work_ch); return buf;
    case ZP_VERIFY: snprintf(buf, n, "conferindo o canal %d", s->work_ch); return buf;
    case ZP_OK:
    case ZP_STAY1:
        snprintf(buf, n, "C6 %s · Zigbee %d · %u f/s", s->probe_ver, s->zb_ch, (unsigned)s->fps);
        return buf;
    default: return "desligado";
    }
}

static lv_obj_t *new_view(void)
{
    if (s_view) lv_obj_delete(s_view);
    s_view = lv_obj_create(s_scr);
    lv_obj_remove_style_all(s_view);
    lv_obj_set_size(s_view, 360, 360);
    lv_obj_center(s_view);
    lv_obj_move_to_index(s_view, 0); /* under the back button */
    lv_obj_set_scrollable(s_view, false);
    s_n = 0;
    s_focus = 0;
    memset(s_rows, 0, sizeof(s_rows));
    return s_view;
}

static lv_obj_t *new_list(lv_obj_t *parent, int pad_row)
{
    lv_obj_t *l = lv_obj_create(parent);
    lv_obj_remove_style_all(l);
    lv_obj_set_size(l, 270, 290);
    lv_obj_align(l, LV_ALIGN_CENTER, 0, 30);
    lv_obj_set_flex_flow(l, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(l, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(l, pad_row, 0);
    lv_obj_set_style_pad_ver(l, 10, 0);
    lv_obj_set_scrollbar_mode(l, LV_SCROLLBAR_MODE_OFF);
    lv_obj_set_scroll_dir(l, LV_DIR_VER);
    return l;
}

static void list_pad(lv_obj_t *l)
{
    lv_obj_t *pad = lv_obj_create(l);
    lv_obj_remove_style_all(pad);
    lv_obj_set_size(pad, 10, 110);
}

static void focus(int i, bool scroll)
{
    if (!s_n) return;
    if (i < 0) i = 0;
    if (i >= s_n) i = s_n - 1;
    if (s_focus >= 0 && s_focus < PTS_MAX && s_rows[s_focus]) lv_obj_set_style_outline_width(s_rows[s_focus], 0, 0);
    s_focus = i;
    lv_obj_t *r = s_rows[i];
    lv_obj_set_style_outline_width(r, 2, 0);
    if (scroll) {
        lv_obj_t *l = lv_obj_get_parent(r);
        int32_t target = lv_obj_get_y(r) + lv_obj_get_height(r) / 2 - lv_obj_get_height(l) / 2;
        lv_obj_scroll_by_bounded(l, 0, lv_obj_get_scroll_y(l) - target, LV_ANIM_ON);
    }
}

static void act(int i);

static void row_cb(lv_event_t *e)
{
    int i = (int)(intptr_t)lv_event_get_user_data(e);
    focus(i, false);
    act(i);
}

/* A pill row like the Casa panel: icon, title, value line. */
static lv_obj_t *pill(lv_obj_t *list, const char *icon, const char *title, lv_obj_t **val)
{
    int i = s_n++;
    lv_obj_t *b = lv_button_create(list);
    lv_obj_set_size(b, 252, 60);
    lv_obj_set_style_bg_color(b, DIAL_COLOR_SURFACE, 0);
    lv_obj_set_style_radius(b, 29, 0);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_set_style_outline_color(b, lv_color_hex(C_ACCENT), 0);
    lv_obj_set_style_outline_width(b, 0, 0);
    lv_obj_set_style_pad_hor(b, 16, 0);
    lv_obj_set_style_pad_ver(b, 8, 0);
    lv_obj_add_event_cb(b, row_cb, LV_EVENT_SHORT_CLICKED, (void *)(intptr_t)i);
    s_rows[i] = b;
    lv_obj_t *ic = ui_label(b, &dial_font_20, lv_color_hex(C_ACCENT), icon);
    lv_obj_set_width(ic, 26);
    lv_obj_align(ic, LV_ALIGN_LEFT_MID, 0, 0);
    lv_obj_t *t = ui_label(b, &dial_font_16, DIAL_COLOR_TEXT, title);
    lv_obj_set_style_text_align(t, LV_TEXT_ALIGN_LEFT, 0);
    lv_obj_set_size(t, 196, 20);
    lv_label_set_long_mode(t, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_align(t, LV_ALIGN_TOP_LEFT, 34, 0);
    lv_obj_t *v = ui_label(b, &dial_font_16, DIAL_COLOR_MUTED, "");
    lv_obj_set_style_text_align(v, LV_TEXT_ALIGN_LEFT, 0);
    lv_obj_set_size(v, 196, 20);
    lv_label_set_long_mode(v, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_align(v, LV_ALIGN_BOTTOM_LEFT, 34, 0);
    if (val) *val = v;
    return b;
}

static void status_line(lv_obj_t *list)
{
    lv_obj_t *st = lv_obj_create(list);
    lv_obj_remove_style_all(st);
    lv_obj_set_size(st, 250, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(st, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(st, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(st, 8, 0);
    s_dot = lv_obj_create(st);
    lv_obj_remove_style_all(s_dot);
    lv_obj_set_size(s_dot, 10, 10);
    lv_obj_set_style_radius(s_dot, 5, 0);
    lv_obj_set_style_bg_opa(s_dot, LV_OPA_COVER, 0);
    s_status = ui_label(st, &dial_font_16, DIAL_COLOR_MUTED, "");
    lv_obj_set_style_max_width(s_status, 220, 0);
    lv_label_set_long_mode(s_status, LV_LABEL_LONG_MODE_WRAP);
}

static void update_status(const zp_status_t *s)
{
    if (!s_status) return;
    char b[64];
    lv_label_set_text(s_status, link_text(s, b, sizeof(b)));
    bool ok = s->link == ZP_OK || s->link == ZP_STAY1;
    lv_obj_set_style_bg_color(s_dot, ok ? DIAL_COLOR_OK : s->link == ZP_NO_CORE ? DIAL_COLOR_BAD : DIAL_COLOR_WARN, 0);
}

/* ------------------------------------------------------------ main */

static void build_main(void)
{
    lv_obj_t *l = new_list(new_view(), 8);
    lv_obj_t *t = ui_label(l, &dial_font_28, DIAL_COLOR_TEXT, "ZProbe");
    (void)t;
    status_line(l);
    pill(l, LV_SYMBOL_LIST, "Ao vivo", &s_sub[M_LIVE]);
    pill(l, LV_SYMBOL_GPS, "Medir ponto", &s_sub[M_POINTS]);
    pill(l, LV_SYMBOL_CHARGE, "Interferência", &s_sub[M_INTERF]);
    pill(l, LV_SYMBOL_REFRESH, "Rede Zigbee", &s_sub[M_NET]);
    pill(l, LV_SYMBOL_LOOP, "Fase", &s_sub[M_PHASE]);
    pill(l, LV_SYMBOL_WIFI, "Link", &s_sub[M_LINK]);
    list_pad(l);
    focus(0, false);
}

static void update_main(const zp_status_t *s)
{
    char b[64];
    snprintf(b, sizeof(b), "%d ouvidos · %d routers", s->live_n, s->routers);
    lv_label_set_text(s_sub[M_LIVE], b);
    snprintf(b, sizeof(b), "%d pontos · %s", s->n_points, s->sd ? "microSD" : "sem microSD");
    lv_label_set_text(s_sub[M_POINTS], b);
    zp_survey_t sv;
    zp_survey_get(&sv);
    if (s->op == 1) snprintf(b, sizeof(b), "medindo os canais...");
    else if (sv.have && sv.cleanest >= 0)
        snprintf(b, sizeof(b), "rede %d · limpo %d", sv.ed[sv.channel - 11], sv.cleanest);
    else snprintf(b, sizeof(b), "canais 11 a 26 e Wi-Fi");
    lv_label_set_text(s_sub[M_INTERF], b);
    if (s->op == 2) snprintf(b, sizeof(b), "procurando a rede...");
    else snprintf(b, sizeof(b), "canal %d · PAN %04x%s", s->zb_ch, s->pan,
                  s->ch_auto ? (s->scanned ? " · achada" : " · a procurar") : "");
    lv_label_set_text(s_sub[M_NET], b);
    if (s_phase_tap_us && esp_timer_get_time() - s_phase_tap_us < 3000000)
        snprintf(b, sizeof(b), "toque de novo: %s", s->baseline ? "DEPOIS" : "BASELINE");
    else
        snprintf(b, sizeof(b), "%s", s->baseline ? "baseline (antes)" : "depois");
    lv_label_set_text(s_sub[M_PHASE], b);
    if (s->link == ZP_OK || s->link == ZP_STAY1) {
        uint32_t tot = s->enow_pk + s->enow_lost;
        unsigned loss = tot ? (unsigned)(s->enow_lost * 100 / tot) : 0;
        if (s->mon_on)
            snprintf(b, sizeof(b), "perda %u%% · Wi-Fi %d: %d p/s %d", loss, s->work_ch, s->wifi_pps, s->wifi_max);
        else
            snprintf(b, sizeof(b), "perda %u%% · canal %d · monitor %s", loss, s->enow_ch,
                     s->mon_disabled ? "em conflito" : "desligado");
    } else {
        snprintf(b, sizeof(b), "ESP-NOW pelo DialCore");
    }
    lv_label_set_text(s_sub[M_LINK], b);
}

/* ------------------------------------------------------------ Ao vivo */

static void build_live(void)
{
    lv_obj_t *v = new_view();
    lv_obj_t *t = ui_label(v, &dial_font_20, DIAL_COLOR_TEXT, "Ao vivo");
    lv_obj_align(t, LV_ALIGN_TOP_MID, 0, 62);
    s_live_hdr = ui_label(v, &dial_font_16, DIAL_COLOR_MUTED, "");
    lv_obj_align(s_live_hdr, LV_ALIGN_TOP_MID, 0, 88);
    for (int i = 0; i < 7; i++) {
        int y = 116 + i * 30;
        s_live_val[i] = ui_label(v, &dial_font_16, DIAL_COLOR_MUTED, "");
        lv_obj_set_width(s_live_val[i], 44);
        lv_obj_set_style_text_align(s_live_val[i], LV_TEXT_ALIGN_RIGHT, 0);
        lv_obj_set_pos(s_live_val[i], 48, y);
        s_live_lbl[i] = ui_label(v, &dial_font_16, DIAL_COLOR_TEXT, "");
        lv_obj_set_width(s_live_lbl[i], 220);
        lv_obj_set_style_text_align(s_live_lbl[i], LV_TEXT_ALIGN_LEFT, 0);
        lv_label_set_long_mode(s_live_lbl[i], LV_LABEL_LONG_MODE_DOTS);
        lv_obj_set_pos(s_live_lbl[i], 100, y);
    }
    lv_obj_t *hint = ui_label(v, &dial_font_16, DIAL_COLOR_MUTED, "toque: beacon");
    lv_obj_align(hint, LV_ALIGN_BOTTOM_MID, 0, -22);
    lv_obj_set_clickable(v, true);
    lv_obj_add_event_cb(v, row_cb, LV_EVENT_SHORT_CLICKED, (void *)(intptr_t)0);
    s_live_top = 0;
}

static void update_live(const zp_status_t *s)
{
    int n = zp_live_rows(s_live, LIVE_MAX);
    if (s_live_top > n - 7) s_live_top = n > 7 ? n - 7 : 0;
    char b[64];
    if (s->mon_on)
        snprintf(b, sizeof(b), "%dd %dr · %u f/s · Wi-Fi %d p/s", n, s->routers, (unsigned)s->fps, s->wifi_pps);
    else
        snprintf(b, sizeof(b), "%d disp. · %d routers · %u f/s", n, s->routers, (unsigned)s->fps);
    lv_label_set_text(s_live_hdr, b);
    for (int i = 0; i < 7; i++) {
        int k = s_live_top + i;
        if (k >= n) {
            lv_label_set_text(s_live_val[i], "");
            lv_label_set_text(s_live_lbl[i], i == 0 && !n ? "nada ouvido ainda" : "");
            lv_obj_set_style_text_color(s_live_lbl[i], DIAL_COLOR_MUTED, 0);
            continue;
        }
        const zp_live_row_t *r = &s_live[k];
        lv_label_set_text_fmt(s_live_val[i], "%d", r->median);
        lv_obj_set_style_text_color(s_live_val[i], rssi_color(r->median), 0);
        lv_label_set_text_fmt(s_live_lbl[i], "%c %s", r->type, r->label);
        lv_obj_set_style_text_color(s_live_lbl[i], r->mmw ? C_ORANGE
                                                   : (r->type == 'R' || r->type == 'C') ? DIAL_COLOR_TEXT
                                                                                         : DIAL_COLOR_MUTED, 0);
    }
}

/* ------------------------------------------------------------ Medir ponto */

static void build_points(void)
{
    if (!s_pts) s_pts = heap_caps_malloc(sizeof(zp_point_t) * PTS_MAX, MALLOC_CAP_SPIRAM);
    if (!s_pts) return;
    s_npts = s_pts ? zp_points(s_pts, PTS_MAX) : 0;
    lv_obj_t *l = new_list(new_view(), 6);
    zp_status_t st;
    zp_status(&st);
    lv_obj_t *t = ui_label(l, &dial_font_20, DIAL_COLOR_TEXT, st.baseline ? "Medir · baseline" : "Medir · depois");
    (void)t;
    if (!s_npts) {
        lv_obj_t *e = ui_label(l, &dial_font_16, DIAL_COLOR_MUTED,
                               "Sem pontos. Ponha o points.txt do Cardputer em /zigbee no microSD.");
        lv_obj_set_width(e, 240);
        lv_label_set_long_mode(e, LV_LABEL_LONG_MODE_WRAP);
        /* still allow one generic point */
        snprintf(s_pts[0].loc, sizeof(s_pts[0].loc), "Ponto");
        s_pts[0].b_score = s_pts[0].a_score = s_pts[0].b_interf = s_pts[0].a_interf = -1;
        s_npts = 1;
    }
    for (int i = 0; i < s_npts && i < PTS_MAX; i++) {
        lv_obj_t *val;
        pill(l, LV_SYMBOL_GPS, s_pts[i].loc, &val);
        char b[48];
        const zp_point_t *p = &s_pts[i];
        if (p->b_score < 0 && p->a_score < 0) snprintf(b, sizeof(b), "não medido");
        else if (p->a_score < 0) snprintf(b, sizeof(b), "antes %d", p->b_score);
        else if (p->b_score < 0) snprintf(b, sizeof(b), "depois %d", p->a_score);
        else snprintf(b, sizeof(b), "antes %d → depois %d", p->b_score, p->a_score);
        lv_label_set_text(val, b);
        lv_obj_set_style_text_color(val, score_color(st.baseline ? p->b_score : p->a_score), 0);
    }
    list_pad(l);
    focus(s_sel < s_n ? s_sel : 0, true);
}

static void build_capture(void)
{
    lv_obj_t *v = new_view();
    s_arc = lv_arc_create(v);
    lv_obj_set_size(s_arc, 300, 300);
    lv_obj_center(s_arc);
    lv_arc_set_bg_angles(s_arc, 0, 360);
    lv_arc_set_rotation(s_arc, 270);
    lv_arc_set_range(s_arc, 0, 100);
    lv_arc_set_value(s_arc, 0);
    lv_obj_remove_style(s_arc, NULL, LV_PART_KNOB);
    lv_obj_set_clickable(s_arc, false);
    lv_obj_set_style_arc_width(s_arc, 14, LV_PART_MAIN);
    lv_obj_set_style_arc_width(s_arc, 14, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(s_arc, DIAL_COLOR_SURFACE, LV_PART_MAIN);
    lv_obj_set_style_arc_color(s_arc, lv_color_hex(C_ACCENT), LV_PART_INDICATOR);
    lv_obj_t *l = ui_label(v, &dial_font_20, DIAL_COLOR_TEXT, s_loc);
    lv_obj_set_width(l, 220);
    lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_align(l, LV_ALIGN_CENTER, 0, -60);
    s_cap_sec = ui_label(v, &dial_font_56, DIAL_COLOR_TEXT, "30");
    lv_obj_align(s_cap_sec, LV_ALIGN_CENTER, 0, 0);
    s_cap_info = ui_label(v, &dial_font_16, DIAL_COLOR_MUTED, "parado, na altura de sempre");
    lv_obj_set_width(s_cap_info, 220);
    lv_obj_align(s_cap_info, LV_ALIGN_CENTER, 0, 50);
    s_cap_done_seen = false;
}

static void update_capture(const zp_status_t *s)
{
    if (!s->walking) {
        zp_result_t r;
        char loc[32];
        if (zp_last_result(&r, loc, NULL) && !strcmp(loc, s_loc)) {
            dial_haptic_play(r.score >= 50 ? DIAL_HAPTIC_SOFT : DIAL_HAPTIC_BUZZ);
            show(V_RESULT);
        } else {
            ui_toast("Medição interrompida");
            show(V_POINTS);
        }
        return;
    }
    lv_arc_set_value(s_arc, s->walk_pct);
    int left = 30 - s->walk_pct * 30 / 100;
    if (left < 0) left = 0;
    if (s->walk_pct >= 100) lv_label_set_text(s_cap_sec, "0");
    else lv_label_set_text_fmt(s_cap_sec, "%d", left);
    lv_label_set_text_fmt(s_cap_info, "%d dispositivos · %d routers", s->live_n, s->routers);
}

static void build_result(void)
{
    lv_obj_t *v = new_view();
    zp_result_t r;
    char loc[32] = "";
    zp_live_row_t talk[8];
    if (!zp_last_result(&r, loc, talk)) {
        show(V_POINTS);
        return;
    }
    lv_obj_t *l = new_list(v, 4);
    lv_obj_t *t = ui_label(l, &dial_font_20, DIAL_COLOR_TEXT, loc);
    lv_obj_set_width(t, 240);
    lv_label_set_long_mode(t, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_t *sc = ui_label(l, &dial_font_56, score_color(r.score), "");
    lv_label_set_text_fmt(sc, "%d", r.score);
    lv_obj_t *tx = ui_label(l, &dial_font_20, score_color(r.score), zp_score_text(r.score));
    (void)tx;
    char b[160];
    lv_obj_t *in = ui_label(l, &dial_font_16, interf_color(r.interf), "");
    if (r.interf >= 0) snprintf(b, sizeof(b), "interferência %s (%d)", zp_interf_text(r.interf), r.interf);
    else snprintf(b, sizeof(b), "interferência ?");
    lv_label_set_text(in, b);

    /* before x after for this point */
    zp_status_t st;
    zp_status(&st);
    int npts = s_pts ? zp_points(s_pts, PTS_MAX) : 0;
    for (int i = 0; i < npts; i++) {
        if (strcasecmp(s_pts[i].loc, loc)) continue;
        if (s_pts[i].b_score >= 0 && s_pts[i].a_score >= 0) {
            lv_obj_t *ba = ui_label(l, &dial_font_16, DIAL_COLOR_TEXT, "");
            lv_label_set_text_fmt(ba, "antes %d → depois %d", s_pts[i].b_score, s_pts[i].a_score);
        }
        break;
    }
    char cd[12];
    if (r.coord > -127) snprintf(cd, sizeof(cd), "%d", r.coord);
    else snprintf(cd, sizeof(cd), "não ouvido");
    snprintf(b, sizeof(b), "melhor: %s %d\n2º: %s %d\n%d routers fortes (>= -80)\ncoordenador: %s",
             r.best_lab[0] ? r.best_lab : "-", r.best, r.second_lab[0] ? r.second_lab : "-", r.second,
             r.routers_ok, cd);
    lv_obj_t *d = ui_label(l, &dial_font_16, DIAL_COLOR_MUTED, b);
    lv_obj_set_width(d, 250);
    lv_label_set_long_mode(d, LV_LABEL_LONG_MODE_WRAP);
    snprintf(b, sizeof(b), "%.0f f/s · ar %.1f%%\nmmWave: %.0f%% do tráfego", (double)r.fps, (double)r.air_pct,
             (double)r.mmw_org_pct);
    lv_obj_t *a = ui_label(l, &dial_font_16, r.mmw_org_pct >= 50 ? C_ORANGE : DIAL_COLOR_MUTED, b);
    lv_obj_set_width(a, 250);
    lv_label_set_long_mode(a, LV_LABEL_LONG_MODE_WRAP);
    if (r.talk_n) {
        lv_obj_t *h = ui_label(l, &dial_font_16, DIAL_COLOR_TEXT, "quem gera tráfego");
        (void)h;
        for (int k = 0; k < r.talk_n && k < 5; k++) {
            lv_obj_t *tk = ui_label(l, &dial_font_16, talk[k].mmw ? C_ORANGE : DIAL_COLOR_MUTED, talk[k].label);
            (void)tk;
        }
    }
    lv_obj_t *ok = ui_label(l, &dial_font_16, lv_color_hex(C_ACCENT), "toque: próximo ponto");
    (void)ok;
    list_pad(l);
    lv_obj_set_clickable(l, true);
    lv_obj_add_event_cb(l, row_cb, LV_EVENT_SHORT_CLICKED, (void *)(intptr_t)0);
    lv_obj_set_clickable(v, true);
    lv_obj_add_event_cb(v, row_cb, LV_EVENT_SHORT_CLICKED, (void *)(intptr_t)0);
}

/* ------------------------------------------------------------ navigation */

/* ------------------------------------------------------------ Interferência */

/* 16 channels clockwise around the ring, 11 just right of the top, 26 just
   left of it (the back button sits in the gap). LVGL: 0° = 3 o'clock. */
#define IF_START 300
#define IF_SPAN 300
#define IF_BAR_MAX 64

static void if_angles(int i, int *a0, int *a1)
{
    *a0 = (IF_START + i * IF_SPAN / 16 + 2) % 360;
    *a1 = (IF_START + (i + 1) * IF_SPAN / 16 - 2) % 360;
}

static lv_obj_t *if_arc(lv_obj_t *parent, int size, int width, lv_color_t c)
{
    lv_obj_t *a = lv_arc_create(parent);
    lv_obj_set_size(a, size, size);
    lv_obj_center(a);
    lv_obj_remove_style(a, NULL, LV_PART_KNOB);
    lv_obj_set_style_arc_opa(a, LV_OPA_TRANSP, LV_PART_INDICATOR);
    lv_obj_set_style_arc_width(a, width, LV_PART_MAIN);
    lv_obj_set_style_arc_color(a, c, LV_PART_MAIN);
    lv_obj_set_style_arc_rounded(a, false, LV_PART_MAIN);
    lv_obj_set_clickable(a, false);
    return a;
}

static void if_place(lv_obj_t *a, int i)
{
    int a0, a1;
    if_angles(i, &a0, &a1);
    lv_arc_set_bg_angles(a, a0, a1);
}

static lv_color_t ed_color(int v)
{
    if (v == -128) return DIAL_COLOR_SURFACE;
    if (v >= -70) return DIAL_COLOR_BAD;
    if (v >= -80) return C_ORANGE;
    if (v >= -88) return DIAL_COLOR_WARN;
    return DIAL_COLOR_OK;
}

static const char *ed_text(int v)
{
    if (v == -128) return "sem leitura";
    if (v < -88) return "livre";
    if (v < -80) return "pouco ruído";
    if (v < -70) return "ruidoso";
    return "muito ruído";
}

static void interf_tap(lv_event_t *e)
{
    zp_survey();
    dial_haptic_play(DIAL_HAPTIC_CLICK);
}

static void build_interf(void)
{
    lv_obj_t *v = new_view();
    lv_obj_set_clickable(v, true);
    lv_obj_add_event_cb(v, interf_tap, LV_EVENT_SHORT_CLICKED, NULL);
    for (int i = 0; i < 16; i++) {
        s_bar[i] = if_arc(v, 344, 6, DIAL_COLOR_SURFACE);
        if_place(s_bar[i], i);
    }
    s_if_net_mark = if_arc(v, 358, 4, lv_color_hex(C_ACCENT)); /* the network's channel */
    static const int ys[] = {-70, -38, -11, 11, 32, 53};
    lv_obj_t **ls[] = {&s_if_title, &s_if_l1, &s_if_l2, &s_if_l3, &s_if_l4, &s_if_l5};
    for (int k = 0; k < 6; k++) {
        *ls[k] = ui_label(v, k == 0 ? &dial_font_28 : k == 1 ? &dial_font_20 : &dial_font_16,
                          k <= 1 ? DIAL_COLOR_TEXT : DIAL_COLOR_MUTED, "");
        lv_obj_set_size(*ls[k], 240, k == 0 ? 34 : k == 1 ? 26 : 20);
        lv_obj_set_style_text_align(*ls[k], LV_TEXT_ALIGN_CENTER, 0);
        lv_label_set_long_mode(*ls[k], LV_LABEL_LONG_MODE_DOTS);
        lv_obj_align(*ls[k], LV_ALIGN_CENTER, 0, ys[k]);
    }
    lv_obj_t *hint = ui_label(v, &dial_font_16, DIAL_COLOR_MUTED, "gire: canal · toque: medir");
    lv_obj_align(hint, LV_ALIGN_CENTER, 0, 86);
    zp_survey_t sv;
    if (!zp_survey_get(&sv) && !sv.busy) zp_survey(); /* first visit: measure */
    if (s_if_sel < 0 || s_if_sel > 15) s_if_sel = sv.channel - 11;
}

static void update_interf(void)
{
    zp_survey_t sv;
    zp_survey_get(&sv);
    if (s_if_sel < 0 || s_if_sel > 15) s_if_sel = sv.channel - 11;
    if_place(s_if_net_mark, sv.channel - 11);
    int ch = s_if_sel + 11;
    if (sv.busy || !sv.have) {
        for (int i = 0; i < 16; i++) {
            lv_obj_set_style_arc_width(s_bar[i], 6, LV_PART_MAIN);
            lv_obj_set_style_arc_color(s_bar[i], DIAL_COLOR_SURFACE, LV_PART_MAIN);
            lv_obj_set_style_arc_opa(s_bar[i], LV_OPA_COVER, LV_PART_MAIN);
        }
        lv_label_set_text(s_if_title, sv.busy ? "Medindo..." : "Interferência");
        lv_label_set_text(s_if_l1, sv.busy ? "canais 11 a 26" : "toque para medir");
        lv_obj_set_style_text_color(s_if_l1, DIAL_COLOR_TEXT, 0);
        lv_label_set_text(s_if_l2, sv.busy ? "energia pelo C6" : "");
        lv_label_set_text(s_if_l3, sv.busy ? "Wi-Fi pelo Dial" : "");
        lv_label_set_text(s_if_l4, sv.busy ? "BLE pelo DialCore" : "");
        lv_label_set_text(s_if_l5, "");
        return;
    }
    for (int i = 0; i < 16; i++) { /* the chosen channel bright, the others dimmed */
        int e = sv.ed[i];
        int h = e <= -100 ? 6 : 6 + (e + 100) * (IF_BAR_MAX - 6) / 60;
        if (h > IF_BAR_MAX) h = IF_BAR_MAX;
        lv_obj_set_style_arc_width(s_bar[i], h, LV_PART_MAIN);
        lv_obj_set_style_arc_color(s_bar[i], ed_color(e), LV_PART_MAIN);
        lv_obj_set_style_arc_opa(s_bar[i], i == s_if_sel ? LV_OPA_COVER : LV_OPA_50, LV_PART_MAIN);
    }
    int e = sv.ed[s_if_sel];
    lv_label_set_text_fmt(s_if_title, "Canal %d", ch);
    lv_label_set_text(s_if_l1, ed_text(e));
    lv_obj_set_style_text_color(s_if_l1, e == -128 ? DIAL_COLOR_MUTED : ed_color(e), 0);
    if (e == -128) lv_label_set_text(s_if_l2, "");
    else lv_label_set_text_fmt(s_if_l2, "máx %d · média %d", e, sv.ed_avg[s_if_sel]);
    if (!sv.wifi) lv_label_set_text(s_if_l3, "Wi-Fi não medido");
    else if (sv.wifi_n[s_if_sel])
        lv_label_set_text_fmt(s_if_l3, "Wi-Fi: %d rede%s (%d)", sv.wifi_n[s_if_sel], sv.wifi_n[s_if_sel] > 1 ? "s" : "",
                              sv.wifi_best[s_if_sel]);
    else lv_label_set_text(s_if_l3, "sem Wi-Fi perto");
    const char *net = ch == sv.channel ? "canal da rede" : NULL;
    if (sv.cleanest == ch) lv_label_set_text_fmt(s_if_l4, "o mais limpo%s", net ? " · rede" : "");
    else if (net) lv_label_set_text_fmt(s_if_l4, "%s · limpo: %d", net, sv.cleanest);
    else lv_label_set_text_fmt(s_if_l4, "mais limpo: canal %d", sv.cleanest);
    /* BLE advertising (37/38/39) sits next to 11, on 15 and on 26 */
    if (ch != 11 && ch != 15 && ch != 26) lv_label_set_text(s_if_l5, "");
    else if (sv.ble_busy) lv_label_set_text(s_if_l5, "BLE: medindo...");
    else if (!sv.ble) lv_label_set_text(s_if_l5, "BLE não medido");
    else if (!sv.ble_devices) lv_label_set_text(s_if_l5, "sem BLE perto");
    else lv_label_set_text_fmt(s_if_l5, "BLE: %d aparelho%s · %d perto", sv.ble_devices,
                               sv.ble_devices > 1 ? "s" : "", sv.ble_near);
}

static void show(view_t v)
{
    s_v = v;
    s_status = NULL;
    switch (v) {
    case V_MAIN: build_main(); break;
    case V_LIVE: build_live(); break;
    case V_POINTS: build_points(); break;
    case V_CAPTURE: build_capture(); break;
    case V_RESULT: build_result(); break;
    case V_INTERF: build_interf(); break;
    }
    zp_status_t s;
    zp_status(&s);
    if (v == V_MAIN) {
        update_status(&s);
        update_main(&s);
    } else if (v == V_LIVE) {
        update_live(&s);
    } else if (v == V_INTERF) {
        update_interf();
    }
}

static void act(int i)
{
    zp_status_t s;
    switch (s_v) {
    case V_MAIN:
        if (i == M_LIVE) show(V_LIVE);
        else if (i == M_POINTS) show(V_POINTS);
        else if (i == M_INTERF) show(V_INTERF);
        else if (i == M_NET) {
            zp_status(&s);
            if (s.link != ZP_OK && s.link != ZP_STAY1) {
                dial_haptic_play(DIAL_HAPTIC_BUZZ);
                ui_toast("C6 não conectado");
            } else {
                zp_scan();
                dial_haptic_play(DIAL_HAPTIC_CLICK);
            }
        } else if (i == M_PHASE) {
            zp_status(&s);
            int64_t now = esp_timer_get_time();
            if (s_phase_tap_us && now - s_phase_tap_us < 3000000) {
                zp_set_phase(!s.baseline);
                s_phase_tap_us = 0;
                dial_haptic_play(DIAL_HAPTIC_SOFT);
                ui_toast(s.baseline ? "Fase: DEPOIS" : "Fase: BASELINE");
            } else {
                s_phase_tap_us = now;
                dial_haptic_play(DIAL_HAPTIC_TICK);
            }
            zp_status(&s);
            update_main(&s);
        } else {
            dial_haptic_play(DIAL_HAPTIC_TICK);
        }
        break;
    case V_LIVE:
        zp_beacon();
        dial_haptic_play(DIAL_HAPTIC_TICK);
        ui_toast("Beacon enviado");
        break;
    case V_POINTS:
        if (i >= s_npts) break;
        s_sel = i;
        snprintf(s_loc, sizeof(s_loc), "%s", s_pts[i].loc);
        if (zp_walk_begin(s_loc)) {
            dial_haptic_play(DIAL_HAPTIC_CLICK);
            show(V_CAPTURE);
        } else {
            dial_haptic_play(DIAL_HAPTIC_BUZZ);
            ui_toast("C6 não conectado");
        }
        break;
    case V_RESULT:
        if (s_sel + 1 < s_npts) s_sel++; /* the next point, like the Cardputer */
        show(V_POINTS);
        break;
    default:
        break;
    }
}

/* ------------------------------------------------------------ app callbacks */

static void on_notice(uint8_t d, uint8_t id, const void *data, size_t len, void *arg)
{
    const bus_text_t *t = data;
    zp_status_t s;
    zp_status(&s);
    if (len >= sizeof(*t) && t->text[0] && s.link != ZP_NO_CORE) ui_toast(t->text);
}

static void zp_open(lv_obj_t *scr)
{
    s_scr = scr;
    s_view = NULL;
    s_phase_tap_us = 0;
    s_if_sel = -1;
    zp_start();
    s_notice_sub = bus_on_ui(BUS_ZP, BUS_ZP_NOTICE, on_notice, NULL);
    show(V_MAIN);
}

static void zp_tick(void)
{
    zp_status_t s;
    zp_status(&s);
    switch (s_v) {
    case V_MAIN:
        update_status(&s);
        update_main(&s);
        break;
    case V_LIVE: update_live(&s); break;
    case V_CAPTURE: update_capture(&s); break;
    case V_INTERF: update_interf(); break;
    default: break;
    }
}

static void zp_knob(int steps)
{
    if (s_v == V_LIVE) {
        int top = s_live_top + steps;
        if (top < 0) top = 0;
        if (top != s_live_top) {
            s_live_top = top;
            dial_haptic_play(DIAL_HAPTIC_TICK);
            zp_status_t s;
            zp_status(&s);
            update_live(&s);
        }
        return;
    }
    if (s_v == V_INTERF) {
        int sel = s_if_sel + steps;
        if (sel < 0) sel = 0;
        if (sel > 15) sel = 15;
        if (sel != s_if_sel) {
            s_if_sel = sel;
            dial_haptic_play(DIAL_HAPTIC_TICK);
            update_interf();
        }
        return;
    }
    if (s_v == V_RESULT || s_v == V_CAPTURE) {
        if (s_v == V_RESULT && s_view) {
            lv_obj_t *l = lv_obj_get_child(s_view, 0);
            if (l) lv_obj_scroll_by_bounded(l, 0, -steps * 40, LV_ANIM_ON);
        }
        return;
    }
    int f = s_focus + steps;
    if (f < 0) f = 0;
    if (f >= s_n) f = s_n - 1;
    if (f != s_focus) {
        dial_haptic_play(DIAL_HAPTIC_TICK);
        focus(f, true);
    }
}

static bool zp_back(void)
{
    switch (s_v) {
    case V_MAIN: return false;
    case V_CAPTURE:
        zp_walk_cancel();
        show(V_POINTS);
        return true;
    case V_RESULT: show(V_POINTS); return true;
    default: show(V_MAIN); return true;
    }
}

static void zp_close(void)
{
    bus_off(&s_notice_sub);
    zp_stop();
    s_view = NULL;
    s_status = NULL;
    s_n = 0;
    if (s_pts) {
        heap_caps_free(s_pts);
        s_pts = NULL;
    }
}

const dial_app_t app_zprobe = {.name = "ZProbe",
                               .subtitle = "Zigbee pelo C6",
                               .icon = DIAL_ICON_PROBE,
                               .color = C_ACCENT,
                               .open = zp_open,
                               .on_knob = zp_knob,
                               .tick = zp_tick,
                               .close = zp_close,
                               .back = zp_back};
