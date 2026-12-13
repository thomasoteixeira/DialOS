/*
 * Sistema: what is running and how healthy it is, plus "Atualizar do GitHub"
 * (one tap: download, verify, install, reboot, confirm) and restart.
 * The knob scrolls the list.
 */
#include <stdio.h>

#include "dial_bsp.h"
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "link.h"
#include "net.h"
#include "ui.h"

enum { R_VER, R_PART, R_WIFI, R_IP, R_POWER, R_RAM, R_PSRAM, R_UI, R_LAT, R_SD, R_CORE, R_UP, R_N };
static const char *const s_keys[R_N] = {"Versão", "Partição", "Wi-Fi", "Endereço", "Energia",
                                        "RAM interna", "PSRAM", "Tela", "Knob até a tela", "microSD", "DialCore",
                                        "Ligado há"};
static lv_obj_t *s_list, *s_vals[R_N];

static void on_knob(int steps)
{
    lv_obj_scroll_by_bounded(s_list, 0, -steps * 36, LV_ANIM_ON);
}

static void update_cb(lv_event_t *e)
{
    esp_err_t r = ota_start_url(NULL);
    if (r == ESP_ERR_WIFI_NOT_CONNECT) ui_toast("Sem Wi-Fi");
    else if (r != ESP_OK) ui_toast("Atualização em andamento");
}

static void reboot_cb(lv_event_t *e)
{
    esp_restart();
}

static void tick(void)
{
    const esp_app_desc_t *app = esp_app_get_description();
    const esp_partition_t *run = esp_ota_get_running_partition();
    net_state_t n;
    net_get_state(&n);
    link_state_t l;
    link_get_state(&l);
    uint32_t fps, fms;
    dial_ui_perf(&fps, &fms);
    int64_t up = esp_timer_get_time() / 1000000;
    int mv = dial_power_rail_mv();

    lv_label_set_text(s_vals[R_VER], app->version);
    lv_label_set_text(s_vals[R_PART], run ? run->label : "?");
    if (n.ap_mode) lv_label_set_text_fmt(s_vals[R_WIFI], "config: %s", n.ap_ssid);
    else if (n.connected) lv_label_set_text_fmt(s_vals[R_WIFI], "%s, %d dBm", n.ssid, n.rssi);
    else lv_label_set_text(s_vals[R_WIFI], "conectando...");
    lv_label_set_text_fmt(s_vals[R_IP], "%s", n.connected ? "dialos.local" : n.ip);
    if (dial_power_on_usb()) lv_label_set_text_fmt(s_vals[R_POWER], "USB, %d mV", mv);
    else lv_label_set_text_fmt(s_vals[R_POWER], "bateria %d%%, %d.%02d V", dial_power_battery_pct(),
                               mv / 1000, (mv % 1000) / 10);
    lv_label_set_text_fmt(s_vals[R_RAM], "%u KB · bloco %u KB",
                          (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) >> 10),
                          (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) >> 10));
    lv_label_set_text_fmt(s_vals[R_PSRAM], "%u KB livres",
                          (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) >> 10));
    lv_label_set_text_fmt(s_vals[R_UI], "%u fps · %u ms/quadro", (unsigned)fps, (unsigned)fms);
    uint32_t p50, p95;
    if (dial_ui_knob_latency(&p50, &p95)) {
        lv_label_set_text_fmt(s_vals[R_LAT], "%u ms típico · %u ms p95", (unsigned)(p50 / 1000), (unsigned)(p95 / 1000));
    } else {
        lv_label_set_text(s_vals[R_LAT], "gire o knob no launcher");
    }
    if (dial_sd_mounted()) lv_label_set_text_fmt(s_vals[R_SD], "%u MB", (unsigned)dial_sd_size_mb());
    else lv_label_set_text(s_vals[R_SD], "sem cartão");
    if (l.alive) lv_label_set_text_fmt(s_vals[R_CORE], "%s", l.peer);
    else lv_label_set_text(s_vals[R_CORE], "sem resposta");
    lv_label_set_text_fmt(s_vals[R_UP], "%dh%02dm%02ds", (int)(up / 3600), (int)(up / 60 % 60), (int)(up % 60));
}

static void open(lv_obj_t *scr)
{
    s_list = lv_obj_create(scr);
    lv_obj_remove_style_all(s_list);
    lv_obj_set_size(s_list, 260, 270);
    lv_obj_align(s_list, LV_ALIGN_CENTER, 0, 24);
    lv_obj_set_flex_flow(s_list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(s_list, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(s_list, 10, 0);
    lv_obj_set_style_pad_ver(s_list, 12, 0);
    lv_obj_set_scrollbar_mode(s_list, LV_SCROLLBAR_MODE_OFF);
    lv_obj_set_scrollable(s_list, true);
    lv_obj_set_scroll_dir(s_list, LV_DIR_VER);

    ui_label(s_list, &dial_font_28, DIAL_COLOR_TEXT, "Sistema");
    ui_button(s_list, LV_SYMBOL_DOWNLOAD "  Atualizar do GitHub", DIAL_COLOR_ACCENT, update_cb);

    for (int i = 0; i < R_N; i++) {
        lv_obj_t *row = lv_obj_create(s_list);
        lv_obj_remove_style_all(row);
        lv_obj_set_size(row, 230, LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(row, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_clickable(row, false);
        ui_label(row, &dial_font_16, DIAL_COLOR_MUTED, s_keys[i]);
        s_vals[i] = ui_label(row, &dial_font_20, DIAL_COLOR_TEXT, "");
        lv_obj_set_width(s_vals[i], 230);
        lv_label_set_long_mode(s_vals[i], LV_LABEL_LONG_MODE_DOTS);
    }
    ui_button(s_list, LV_SYMBOL_REFRESH "  Reiniciar", DIAL_COLOR_SURFACE, reboot_cb);
    lv_obj_t *pad = lv_obj_create(s_list); /* room to scroll the last row above the bezel */
    lv_obj_remove_style_all(pad);
    lv_obj_set_size(pad, 10, 40);
}

const dial_app_t app_system = {.name = "Sistema", .subtitle = "versão, rede, atualização",
                               .icon = DIAL_ICON_CHIP, .color = 0x3B82F6, .open = open,
                               .on_knob = on_knob, .tick = tick};
