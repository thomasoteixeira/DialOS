/* DialCore: the classic ESP32 behind the screen, over DialLink (UART 921600). */
#include <stdio.h>

#include "dcota.h"
#include "link.h"
#include "net.h"
#include "ui.h"

static lv_obj_t *s_dot, *s_state, *s_rtt, *s_stats, *s_freq;
static int s_hz = 880;

static void on_knob(int steps)
{
    s_hz += steps * 20;
    if (s_hz < 200) s_hz = 200;
    if (s_hz > 4000) s_hz = 4000;
    lv_label_set_text_fmt(s_freq, LV_SYMBOL_AUDIO "  %d Hz", s_hz);
    if (steps) dial_haptic_play(DIAL_HAPTIC_TICK);
}

static void tone_cb(lv_event_t *e)
{
    link_tone((uint16_t)s_hz, 150);
}

static void update_cb(lv_event_t *e)
{
    net_state_t n;
    net_get_state(&n);
    link_state_t l;
    link_get_state(&l);
    if (!n.connected) ui_toast("Sem Wi-Fi");
    else if (!l.alive) ui_toast("DialCore sem resposta");
    else if (dcota_start_url(NULL) != ESP_OK) ui_toast("Atualização em andamento");
}

static void tick(void)
{
    link_state_t l;
    link_get_state(&l);
    link_ping();
    lv_obj_set_style_bg_color(s_dot, l.alive ? DIAL_COLOR_OK : DIAL_COLOR_BAD, 0);
    lv_label_set_text(s_state, l.alive ? l.peer : "sem resposta");
    if (l.alive && l.rtt_us) lv_label_set_text_fmt(s_rtt, "%u.%u", (unsigned)(l.rtt_us / 1000),
                                                    (unsigned)(l.rtt_us % 1000 / 100));
    else lv_label_set_text(s_rtt, "--");
    lv_label_set_text_fmt(s_stats, "knob 2: %ld  ·  CRC %lu  ·  reenvios %lu", (long)l.knob2_pos,
                          (unsigned long)l.crc_errors, (unsigned long)l.retries);
}

static void open(lv_obj_t *scr)
{
    s_dot = lv_obj_create(scr);
    lv_obj_remove_style_all(s_dot);
    lv_obj_set_size(s_dot, 16, 16);
    lv_obj_set_style_radius(s_dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(s_dot, LV_OPA_COVER, 0);
    lv_obj_align(s_dot, LV_ALIGN_CENTER, 0, -100);
    s_state = ui_label(scr, &dial_font_20, DIAL_COLOR_TEXT, "");
    lv_obj_align(s_state, LV_ALIGN_CENTER, 0, -70);
    lv_obj_t *k = ui_label(scr, &dial_font_16, DIAL_COLOR_MUTED, "ida e volta (ms)");
    lv_obj_align(k, LV_ALIGN_CENTER, 0, -36);
    s_rtt = ui_label(scr, &dial_font_56, DIAL_COLOR_TEXT, "");
    lv_obj_align(s_rtt, LV_ALIGN_CENTER, 0, 6);
    s_stats = ui_label(scr, &dial_font_16, DIAL_COLOR_MUTED, "");
    lv_obj_align(s_stats, LV_ALIGN_CENTER, 0, 50);
    lv_obj_t *row = lv_obj_create(scr);
    lv_obj_remove_style_all(row);
    lv_obj_set_size(row, 280, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(row, 10, 0);
    lv_obj_align(row, LV_ALIGN_CENTER, 0, 104);
    lv_obj_t *b = ui_button(row, "", lv_color_hex(0x22C55E), tone_cb);
    s_freq = lv_obj_get_child(b, 0);
    ui_button(row, LV_SYMBOL_DOWNLOAD, DIAL_COLOR_ACCENT, update_cb);
    on_knob(0);
}

const dial_app_t app_dialcore = {.name = "DialCore", .subtitle = "ESP32 clássico, DialLink",
                                 .icon = DIAL_ICON_LINK, .color = 0x22C55E, .open = open,
                                 .on_knob = on_knob, .tick = tick};
