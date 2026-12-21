/*
 * ZProbe: the Cardputer's TH Zigbee Field Analyzer on the Dial (docs/06).
 *
 * Every view is a ring (ui_ring.c): the choices or the data as segments around
 * the border, the focused one in the centre.
 *
 *   main       Ao vivo · Medir ponto · Interferência · Rede · Fase · Link
 *              knob = focus, tap = open
 *   Ao vivo    the 16 strongest devices, one per segment  knob = device, tap = BEACON
 *   Medir      the points of points.txt, coloured by score
 *              knob = point, tap = measure 30 s (ring), then the result page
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

typedef enum { V_MAIN, V_LIVE, V_POINTS, V_CAPTURE, V_RESULT, V_INTERF, V_LINK } view_t;
enum { M_LIVE, M_POINTS, M_INTERF, M_NET, M_PHASE, M_LINK, M_N };

static lv_obj_t *s_scr, *s_view;
static view_t s_v;

/* main */
static ui_ring_menu_t s_menu;
static int s_main_focus;
static int64_t s_phase_tap_us;
static bus_sub_t s_notice_sub; /* ZProbe notices, while the app is open */
static const ui_ring_item_t s_items[M_N] = {
    {DIAL_I56_LIST, "Ao vivo", 0x3DDC97},       {DIAL_I56_PIN, "Medir ponto", 0x4AA3FF},
    {DIAL_I56_BOLT, "Interferência", 0xFFB547}, {DIAL_I56_SEARCH, "Rede Zigbee", C_ACCENT},
    {DIAL_ICON_SYNC, "Fase", 0xF472B6},         {DIAL_ICON_WIFI, "Link", 0x22D3EE},
};

/* live: one segment per device */
#define LIVE_SEG 16
static lv_obj_t *s_live_seg[LIVE_SEG], *s_live_hdr, *s_live_name, *s_live_rssi, *s_live_info;
static zp_live_row_t s_live[LIVE_MAX];
static int s_live_sel;

/* points / capture / result */
#define PTS_SEG UI_RING_MAX
static zp_point_t *s_pts;
static int s_npts, s_sel, s_pts_page;
static char s_loc[32];
static lv_obj_t *s_pts_seg[PTS_SEG], *s_pts_phase, *s_pts_name, *s_pts_score, *s_pts_ba;
static lv_obj_t *s_arc, *s_cap_sec, *s_cap_info;
static bool s_cap_done_seen;

/* interference */
static lv_obj_t *s_bar[16], *s_if_net_mark, *s_if_title, *s_if_l1, *s_if_l2, *s_if_l3, *s_if_l4, *s_if_l5;
static int s_if_sel = -1;

/* link check */
#define LK_SEG 4
static lv_obj_t *s_lk_seg[LK_SEG], *s_lk_verdict, *s_lk_l1, *s_lk_l2, *s_lk_l3;
static uint32_t s_lk_pk[11], s_lk_lost[11]; /* 1 s samples, the last 10 s */
static int s_lk_n;
static int64_t s_lk_t;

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
    memset(&s_menu, 0, sizeof(s_menu));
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

static void act(int i);

static int live_width(int rssi)
{
    int h = rssi <= -100 ? 6 : 6 + (rssi + 100) * (36 - 6) / 60; /* thinner than Interferência: text inside */
    return h > 36 ? 36 : h;
}

/* ------------------------------------------------------------ main */

static void main_open(int i)
{
    s_main_focus = i;
    act(i);
}

static void build_main(void)
{
    ui_ring_menu(&s_menu, new_view(), s_items, M_N, s_main_focus, main_open, NULL);
}

static void update_main(const zp_status_t *s)
{
    if (!s_menu.root) return;
    char b[64], l[64];
    lv_color_t c = DIAL_COLOR_MUTED;
    switch (s_menu.focus) {
    case M_LIVE: snprintf(b, sizeof(b), "%d ouvidos · %d routers", s->live_n, s->routers); break;
    case M_POINTS: snprintf(b, sizeof(b), "%d pontos · %s", s->n_points, s->sd ? "microSD" : "sem microSD"); break;
    case M_INTERF: {
        zp_survey_t sv;
        zp_survey_get(&sv);
        if (s->op == 1) snprintf(b, sizeof(b), "medindo os canais...");
        else if (sv.have && sv.cleanest >= 0)
            snprintf(b, sizeof(b), "rede %d · limpo %d", sv.ed[sv.channel - 11], sv.cleanest);
        else snprintf(b, sizeof(b), "canais 11 a 26 e Wi-Fi");
        break;
    }
    case M_NET:
        if (s->op == 2) snprintf(b, sizeof(b), "procurando a rede...");
        else snprintf(b, sizeof(b), "canal %d · PAN %04x%s", s->zb_ch, s->pan,
                      s->ch_auto ? (s->scanned ? " · achada" : " · a procurar") : "");
        break;
    case M_PHASE:
        if (s_phase_tap_us && esp_timer_get_time() - s_phase_tap_us < 3000000) {
            snprintf(b, sizeof(b), "toque de novo: %s", s->baseline ? "DEPOIS" : "BASELINE");
            c = DIAL_COLOR_WARN;
        } else {
            snprintf(b, sizeof(b), "%s", s->baseline ? "baseline (antes)" : "depois");
        }
        break;
    default:
        if (s->link == ZP_OK || s->link == ZP_STAY1) {
            uint32_t tot = s->enow_pk + s->enow_lost;
            char ls[8] = "—"; /* no sample is not 0% */
            if (tot) snprintf(ls, sizeof(ls), "%u%%", (unsigned)(s->enow_lost * 100 / tot));
            if (s->mon_on) snprintf(b, sizeof(b), "perda %s · Wi-Fi %d p/s", ls, s->wifi_pps);
            else snprintf(b, sizeof(b), "perda %s · canal %d", ls, s->enow_ch);
        } else {
            snprintf(b, sizeof(b), "ESP-NOW pelo DialCore");
        }
        break;
    }
    ui_ring_menu_sub(&s_menu, b, c);
    bool ok = s->link == ZP_OK || s->link == ZP_STAY1;
    const char *lt = l;
    if (ok) snprintf(l, sizeof(l), "C6 · Zigbee %d · %u f/s", s->zb_ch, (unsigned)s->fps);
    else if (s->link == ZP_NO_CORE) lt = "DialCore não responde";
    else if (s->link == ZP_HUNT) lt = "procurando o C6";
    else lt = link_text(s, l, sizeof(l));
    ui_ring_menu_status(&s_menu, ok ? DIAL_COLOR_OK : s->link == ZP_NO_CORE ? DIAL_COLOR_BAD : DIAL_COLOR_WARN, lt);
}

/* ------------------------------------------------------------ Ao vivo */

static void tap_act0(lv_event_t *e)
{
    act(0);
}

static lv_obj_t *centre_label(lv_obj_t *v, const lv_font_t *f, lv_color_t c, int y)
{
    lv_obj_t *l = ui_label(v, f, c, "");
    lv_obj_set_width(l, 236);
    lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_align(l, LV_ALIGN_CENTER, 0, y);
    return l;
}

static void build_live(void)
{
    lv_obj_t *v = new_view();
    for (int i = 0; i < LIVE_SEG; i++) s_live_seg[i] = ui_ring_seg(v, i, LIVE_SEG, 6, DIAL_COLOR_SURFACE, LV_OPA_COVER);
    s_live_hdr = centre_label(v, &dial_font_16, DIAL_COLOR_MUTED, -80);
    lv_obj_set_width(s_live_hdr, 180);
    s_live_name = centre_label(v, &dial_font_20, DIAL_COLOR_TEXT, -44);
    s_live_rssi = centre_label(v, &dial_font_56, DIAL_COLOR_TEXT, 6);
    s_live_info = centre_label(v, &dial_font_16, DIAL_COLOR_MUTED, 50);
    lv_obj_t *hint = ui_label(v, &dial_font_16, DIAL_COLOR_MUTED, "toque: beacon");
    lv_obj_align(hint, LV_ALIGN_CENTER, 0, 86);
    lv_obj_set_clickable(v, true);
    lv_obj_add_event_cb(v, tap_act0, LV_EVENT_SHORT_CLICKED, NULL);
    s_live_sel = 0;
}

static void update_live(const zp_status_t *s)
{
    int n = zp_live_rows(s_live, LIVE_MAX);
    int shown = n < LIVE_SEG ? n : LIVE_SEG;
    if (s_live_sel >= shown) s_live_sel = shown ? shown - 1 : 0;
    char b[64];
    snprintf(b, sizeof(b), "%d disp. · %u f/s", n, (unsigned)s->fps);
    lv_label_set_text(s_live_hdr, b);
    for (int i = 0; i < LIVE_SEG; i++) { /* the strongest first, clockwise */
        if (i >= shown) {
            ui_ring_seg_style(s_live_seg[i], 6, DIAL_COLOR_SURFACE, LV_OPA_COVER);
            continue;
        }
        const zp_live_row_t *r = &s_live[i];
        lv_color_t c = r->mmw ? C_ORANGE : rssi_color(r->median);
        ui_ring_seg_style(s_live_seg[i], live_width(r->median), c, i == s_live_sel ? LV_OPA_COVER : LV_OPA_50);
    }
    if (!shown) {
        lv_label_set_text(s_live_name, "nada ouvido ainda");
        lv_label_set_text(s_live_rssi, "");
        lv_label_set_text(s_live_info, "");
        return;
    }
    const zp_live_row_t *r = &s_live[s_live_sel];
    lv_label_set_text(s_live_name, r->label);
    lv_label_set_text_fmt(s_live_rssi, "%d", r->median);
    lv_obj_set_style_text_color(s_live_rssi, rssi_color(r->median), 0);
    const char *type = r->type == 'C' ? "coordenador" : r->type == 'R' ? "router" : r->type == 'E' ? "dispositivo"
                                                                                                   : "outro";
    snprintf(b, sizeof(b), "%s%s · há %ds", type, r->mmw ? " · mmWave" : "", r->age_s);
    lv_label_set_text(s_live_info, b);
}

/* ------------------------------------------------------------ Medir ponto */

static void points_tap(lv_event_t *e)
{
    int n = s_npts - s_pts_page * PTS_SEG;
    if (n > PTS_SEG) n = PTS_SEG;
    int i = ui_ring_hit(s_view, n);
    if (i >= 0) s_sel = s_pts_page * PTS_SEG + i; /* a segment: that point */
    act(s_sel);
}

static void update_points(void)
{
    if (!s_pts_name) return;
    zp_status_t st;
    zp_status(&st);
    if (s_sel >= s_npts) s_sel = s_npts - 1;
    if (s_sel < 0) s_sel = 0;
    s_pts_page = s_sel / PTS_SEG;
    int base = s_pts_page * PTS_SEG, n = s_npts - base;
    if (n > PTS_SEG) n = PTS_SEG;
    for (int i = 0; i < PTS_SEG; i++) {
        if (!s_pts_seg[i]) continue;
        lv_obj_set_hidden(s_pts_seg[i], i >= n);
        if (i >= n) continue;
        const zp_point_t *p = &s_pts[base + i];
        int sc = st.baseline ? p->b_score : p->a_score;
        int w = sc < 0 ? 6 : 8 + sc * 22 / 100;
        lv_color_t c = sc < 0 ? DIAL_COLOR_MUTED : score_color(sc);
        ui_ring_seg_style(s_pts_seg[i], base + i == s_sel ? w + 8 : w, c,
                          base + i == s_sel ? LV_OPA_COVER : LV_OPA_50);
    }
    const zp_point_t *p = &s_pts[s_sel];
    lv_label_set_text(s_pts_name, p->loc);
    int sc = st.baseline ? p->b_score : p->a_score;
    if (sc < 0) lv_label_set_text(s_pts_score, "-");
    else lv_label_set_text_fmt(s_pts_score, "%d", sc);
    lv_obj_set_style_text_color(s_pts_score, score_color(sc), 0);
    char b[48];
    if (p->b_score < 0 && p->a_score < 0) snprintf(b, sizeof(b), "não medido");
    else if (p->a_score < 0) snprintf(b, sizeof(b), "antes %d", p->b_score);
    else if (p->b_score < 0) snprintf(b, sizeof(b), "depois %d", p->a_score);
    else snprintf(b, sizeof(b), "antes %d → depois %d", p->b_score, p->a_score);
    if ((st.baseline ? p->b_partial : p->a_partial) && sc >= 0) strncat(b, " · parcial", sizeof(b) - strlen(b) - 1);
    lv_label_set_text(s_pts_ba, b);
    if (s_npts > PTS_SEG)
        lv_label_set_text_fmt(s_pts_phase, "%s · %d/%d", st.baseline ? "baseline" : "depois", s_sel + 1, s_npts);
    else lv_label_set_text(s_pts_phase, st.baseline ? "baseline" : "depois");
}

static void build_points(void)
{
    if (!s_pts) s_pts = heap_caps_malloc(sizeof(zp_point_t) * PTS_MAX, MALLOC_CAP_SPIRAM);
    if (!s_pts) return;
    s_npts = zp_points(s_pts, PTS_MAX);
    lv_obj_t *v = new_view();
    memset(s_pts_seg, 0, sizeof(s_pts_seg));
    bool none = !s_npts;
    if (none) { /* still allow one generic point */
        snprintf(s_pts[0].loc, sizeof(s_pts[0].loc), "Ponto");
        s_pts[0].b_score = s_pts[0].a_score = s_pts[0].b_interf = s_pts[0].a_interf = -1;
        s_npts = 1;
    }
    int n = s_npts < PTS_SEG ? s_npts : PTS_SEG;
    for (int i = 0; i < n; i++) s_pts_seg[i] = ui_ring_seg(v, i, n, 6, DIAL_COLOR_MUTED, LV_OPA_50);
    s_pts_phase = centre_label(v, &dial_font_16, lv_color_hex(0x4AA3FF), -80);
    s_pts_name = centre_label(v, &dial_font_20, DIAL_COLOR_TEXT, -48);
    s_pts_score = centre_label(v, &dial_font_56, DIAL_COLOR_TEXT, 2);
    s_pts_ba = centre_label(v, &dial_font_16, DIAL_COLOR_MUTED, 46);
    lv_obj_t *hint = ui_label(v, &dial_font_16, DIAL_COLOR_MUTED,
                              none ? "sem points.txt em /zigbee" : "toque: medir 30 s");
    lv_obj_align(hint, LV_ALIGN_CENTER, 0, 86);
    lv_obj_set_clickable(v, true);
    lv_obj_add_event_cb(v, points_tap, LV_EVENT_SHORT_CLICKED, NULL);
    update_points();
}

static void build_capture(void)
{
    lv_obj_t *v = new_view();
    s_arc = lv_arc_create(v);
    lv_obj_set_size(s_arc, UI_RING_SIZE, UI_RING_SIZE);
    lv_obj_center(s_arc);
    lv_arc_set_bg_angles(s_arc, UI_RING_START, (UI_RING_START + UI_RING_SPAN) % 360);
    lv_arc_set_range(s_arc, 0, 100);
    lv_arc_set_value(s_arc, 0);
    lv_obj_remove_style(s_arc, NULL, LV_PART_KNOB);
    lv_obj_set_clickable(s_arc, false);
    lv_obj_set_style_arc_width(s_arc, 8, LV_PART_MAIN);
    lv_obj_set_style_arc_width(s_arc, 8, LV_PART_INDICATOR);
    lv_obj_set_style_arc_rounded(s_arc, false, LV_PART_MAIN);
    lv_obj_set_style_arc_rounded(s_arc, false, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(s_arc, DIAL_COLOR_SURFACE, LV_PART_MAIN);
    lv_obj_set_style_arc_color(s_arc, lv_color_hex(0x4AA3FF), LV_PART_INDICATOR);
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
            dial_haptic_play(r.quality != ZP_Q_INVALID && r.score >= 50 ? DIAL_HAPTIC_SOFT : DIAL_HAPTIC_BUZZ);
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

static bool s_res_invalid; /* the last result had no score: tap stays on the point */

static void result_tail(lv_obj_t *v, lv_obj_t *l, const char *hint)
{
    ui_label(l, &dial_font_16, lv_color_hex(C_ACCENT), hint);
    list_pad(l);
    lv_obj_set_clickable(l, true);
    lv_obj_add_event_cb(l, tap_act0, LV_EVENT_SHORT_CLICKED, NULL);
    lv_obj_set_clickable(v, true);
    lv_obj_add_event_cb(v, tap_act0, LV_EVENT_SHORT_CLICKED, NULL);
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
    /* the score around the ring, like the capture's progress */
    ui_ring_seg(v, 0, 1, 8, DIAL_COLOR_SURFACE, LV_OPA_COVER);
    if (r.score > 0) {
        lv_obj_t *sa = ui_ring_seg(v, 0, 1, 8, score_color(r.score), LV_OPA_COVER);
        int a0, a1;
        ui_ring_angles(0, 1, &a0, &a1);
        lv_arc_set_bg_angles(sa, a0, (a0 + (UI_RING_SPAN - 4) * (r.score > 100 ? 100 : r.score) / 100) % 360);
    }
    lv_obj_t *l = new_list(v, 4);
    lv_obj_t *t = ui_label(l, &dial_font_20, DIAL_COLOR_TEXT, loc);
    lv_obj_set_width(t, 240);
    lv_label_set_long_mode(t, LV_LABEL_LONG_MODE_DOTS);
    char b[160];
    if (r.quality == ZP_Q_INVALID) {
        /* no score: a dropped link is not a dead spot */
        ui_label(l, &dial_font_56, DIAL_COLOR_MUTED, "-");
        ui_label(l, &dial_font_20, C_ORANGE, "captura inválida");
        snprintf(b, sizeof(b), "%s · não gravou nota\nmeça este ponto de novo", r.why);
        lv_obj_t *w = ui_label(l, &dial_font_16, DIAL_COLOR_MUTED, b);
        lv_obj_set_width(w, 250);
        lv_label_set_long_mode(w, LV_LABEL_LONG_MODE_WRAP);
        s_res_invalid = true;
        result_tail(v, l, "toque: voltar ao ponto");
        return;
    }
    s_res_invalid = false;
    lv_obj_t *sc = ui_label(l, &dial_font_56, score_color(r.score), "");
    lv_label_set_text_fmt(sc, "%d", r.score);
    lv_obj_t *tx = ui_label(l, &dial_font_20, score_color(r.score), zp_score_text(r.score));
    (void)tx;
    if (r.quality == ZP_Q_PARTIAL) {
        snprintf(b, sizeof(b), "captura parcial: %s", r.why);
        ui_label(l, &dial_font_16, C_ORANGE, b);
    }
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
            /* the cable gives a median of frames, ESP-NOW of 1 s summaries */
            if (s_pts[i].b_cable != s_pts[i].a_cable)
                ui_label(l, &dial_font_16, C_ORANGE, "antes pelo cabo: compare com cuidado");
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
    snprintf(b, sizeof(b), "%.0f f/s · canal ocupado %.1f%%\nmmWave: %.0f%% do tráfego", (double)r.fps, (double)r.air_pct,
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
    result_tail(v, l, "toque: próximo ponto");
}


/* ------------------------------------------------------------ Link */

/* Before measuring: is the C6 there, on the right channel, with ESP-NOW
 * losing little? Same thresholds as the capture quality (zp_walk_quality):
 * heartbeat every second, loss up to 10%. Ring: link, loss, heartbeat, Wi-Fi. */
static void build_link(void)
{
    lv_obj_t *v = new_view();
    for (int i = 0; i < LK_SEG; i++) s_lk_seg[i] = ui_ring_seg(v, i, LK_SEG, 8, DIAL_COLOR_SURFACE, LV_OPA_COVER);
    lv_obj_t *t = centre_label(v, &dial_font_16, DIAL_COLOR_MUTED, -84);
    lv_label_set_text(t, "link com o C6");
    s_lk_verdict = centre_label(v, &dial_font_20, DIAL_COLOR_TEXT, -46);
    s_lk_l1 = centre_label(v, &dial_font_16, DIAL_COLOR_TEXT, -8);
    s_lk_l2 = centre_label(v, &dial_font_16, DIAL_COLOR_MUTED, 20);
    s_lk_l3 = centre_label(v, &dial_font_16, DIAL_COLOR_MUTED, 48);
    s_lk_n = 0;
    s_lk_t = 0;
}

static void update_link(const zp_status_t *s)
{
    if (!s_lk_verdict) return;
    int64_t now = esp_timer_get_time();
    if (!s_lk_t || now - s_lk_t >= 1000000) {
        s_lk_t = now;
        if (s_lk_n == 11) {
            memmove(s_lk_pk, s_lk_pk + 1, 10 * sizeof(s_lk_pk[0]));
            memmove(s_lk_lost, s_lk_lost + 1, 10 * sizeof(s_lk_lost[0]));
            s_lk_n = 10;
        }
        s_lk_pk[s_lk_n] = s->enow_pk;
        s_lk_lost[s_lk_n++] = s->enow_lost;
    }
    uint32_t rx = s_lk_n > 1 ? s_lk_pk[s_lk_n - 1] - s_lk_pk[0] : 0;
    uint32_t lost = s_lk_n > 1 ? s_lk_lost[s_lk_n - 1] - s_lk_lost[0] : 0;
    int loss = rx + lost ? (int)(100 * lost / (rx + lost)) : -1;
    bool up = s->link == ZP_OK || s->link == ZP_STAY1;
    bool hb = up && s->hb_age_ms < 2500;
    /* the channel counts only when the C6 itself says it is on it */
    bool chan = up && s->zb_ch >= 11 && s->zb_ch_c6 == s->zb_ch;
    char b[64];

    lv_color_t c_link = up ? DIAL_COLOR_OK : s->link == ZP_NO_CORE ? DIAL_COLOR_BAD : DIAL_COLOR_WARN;
    lv_color_t c_loss = loss < 0 ? DIAL_COLOR_MUTED : loss <= 2 ? DIAL_COLOR_OK : loss <= 10 ? DIAL_COLOR_WARN
                                                                                             : DIAL_COLOR_BAD;
    lv_color_t c_hb = hb ? DIAL_COLOR_OK : up ? DIAL_COLOR_WARN : DIAL_COLOR_MUTED;
    lv_color_t c_mon = s->mon_on ? DIAL_COLOR_OK : DIAL_COLOR_MUTED;
    ui_ring_seg_style(s_lk_seg[0], up ? 30 : 10, c_link, LV_OPA_COVER);
    ui_ring_seg_style(s_lk_seg[1], loss < 0 ? 8 : 30 - (loss > 22 ? 22 : loss), c_loss, LV_OPA_COVER);
    ui_ring_seg_style(s_lk_seg[2], hb ? 30 : 10, c_hb, LV_OPA_COVER);
    ui_ring_seg_style(s_lk_seg[3], s->mon_on ? 30 : 10, c_mon, LV_OPA_COVER);

    bool ready = up && hb && chan && loss >= 0 && loss <= 10;
    if (ready) {
        lv_label_set_text(s_lk_verdict, "pronto para medir");
        lv_obj_set_style_text_color(s_lk_verdict, DIAL_COLOR_OK, 0);
    } else {
        lv_label_set_text(s_lk_verdict, !up                       ? "C6 não conectado"
                                        : !hb                     ? "C6 calado"
                                        : !chan && s->zb_ch_c6    ? "C6 em outro canal"
                                        : !chan                   ? "canal não confirmado"
                                        : loss > 10               ? "perdendo pacotes"
                                                                  : "aguarde...");
        lv_obj_set_style_text_color(s_lk_verdict, up ? DIAL_COLOR_WARN : DIAL_COLOR_BAD, 0);
    }
    if (up) {
        if (loss >= 0) snprintf(b, sizeof(b), "perda %d%% (10 s) · canal %d", loss, s->enow_ch);
        else snprintf(b, sizeof(b), "medindo a perda · canal %d", s->enow_ch);
        lv_label_set_text(s_lk_l1, b);
    } else {
        char t[64];
        lv_label_set_text(s_lk_l1, link_text(s, t, sizeof(t)));
    }
    if (up)
    {
        char zc[24];
        if (s->zb_ch_c6 == s->zb_ch) snprintf(zc, sizeof(zc), "Zigbee %d", s->zb_ch);
        else if (s->zb_ch_c6) snprintf(zc, sizeof(zc), "Zigbee %d (C6 no %d)", s->zb_ch, s->zb_ch_c6);
        else snprintf(zc, sizeof(zc), "Zigbee %d (?)", s->zb_ch);
        snprintf(b, sizeof(b), "sinal há %u,%u s · %s", (unsigned)(s->hb_age_ms / 1000),
                 (unsigned)(s->hb_age_ms % 1000 / 100), zc);
    }
    else snprintf(b, sizeof(b), "ESP-NOW pelo DialCore");
    lv_label_set_text(s_lk_l2, b);
    snprintf(b, sizeof(b), "C6 %s · Wi-Fi %s", s->probe_ver[0] ? s->probe_ver : "?",
             s->mon_on ? "medindo" : s->mon_disabled ? "desligado" : "parado");
    lv_label_set_text(s_lk_l3, b);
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
    s_pts_name = NULL;
    s_lk_verdict = NULL;
    switch (v) {
    case V_MAIN: build_main(); break;
    case V_LIVE: build_live(); break;
    case V_POINTS: build_points(); break;
    case V_CAPTURE: build_capture(); break;
    case V_RESULT: build_result(); break;
    case V_INTERF: build_interf(); break;
    case V_LINK: build_link(); break;
    }
    zp_status_t s;
    zp_status(&s);
    if (v == V_MAIN) {
        update_main(&s);
    } else if (v == V_LIVE) {
        update_live(&s);
    } else if (v == V_LINK) {
        update_link(&s);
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
            show(V_LINK);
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
        if (!s_res_invalid && s_sel + 1 < s_npts) s_sel++; /* the next point, like the Cardputer */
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
    s_main_focus = 0;
    zp_start();
    s_notice_sub = bus_on_ui(BUS_ZP, BUS_ZP_NOTICE, on_notice, NULL);
    show(V_MAIN);
}

static void zp_tick(void)
{
    zp_status_t s;
    zp_status(&s);
    switch (s_v) {
    case V_MAIN: update_main(&s); break;
    case V_LIVE: update_live(&s); break;
    case V_CAPTURE: update_capture(&s); break;
    case V_INTERF: update_interf(); break;
    case V_LINK: update_link(&s); break;
    default: break;
    }
}

static void zp_knob(int steps)
{
    if (s_v == V_MAIN) {
        if (ui_ring_menu_knob(&s_menu, steps)) {
            s_main_focus = s_menu.focus;
            zp_status_t s;
            zp_status(&s);
            update_main(&s);
        }
        return;
    }
    if (s_v == V_LIVE) {
        int sel = s_live_sel + steps;
        if (sel < 0) sel = 0;
        if (sel > LIVE_SEG - 1) sel = LIVE_SEG - 1;
        if (sel != s_live_sel) {
            s_live_sel = sel;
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
    if (s_v == V_POINTS) {
        int sel = s_sel + steps;
        if (sel < 0) sel = 0;
        if (sel >= s_npts) sel = s_npts - 1;
        if (sel != s_sel) {
            s_sel = sel;
            dial_haptic_play(DIAL_HAPTIC_TICK);
            update_points();
        }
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
    s_pts_name = NULL;
    s_lk_verdict = NULL;
    memset(&s_menu, 0, sizeof(s_menu));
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
