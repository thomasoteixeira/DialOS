/*
 * Ajustes: everything about the device in one list (the knob scrolls).
 *
 *   Atualizar do GitHub   DialOS; DialCore follows by itself (dcota autosync)
 *   Brilho                tap -> ring editor, knob changes it
 *   Sensibilidade do knob tap -> ring editor, 1 (lenta) .. 5 (rápida)
 *   Aceleração / Inércia  tap -> ring editor, 0 (desligada) .. 3 (forte):
 *                         giro rápido anda mais; ao soltar, desliza um pouco
 *   Girar a tela          tap toggles 0° / 180°
 *   Escurecer / Apagar    tap cycles the idle times (idle.c)
 *   Relógio em descanso   sempre / só no USB / não; its brightness in the ring
 *                         editor, shown live on the screen while editing
 *   Desbloqueio           leve / médio / firme: effort to wake from the clock
 *   status rows           version, network, power, memory, screen, DialCore...
 *   Reiniciar
 */
#include <stdio.h>
#include <string.h>

#include "dcota.h"
#include "dial_bsp.h"
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "energy.h"
#include "idle.h"
#include "link.h"
#include "net.h"
#include "screen.h"
#include "settings.h"
#include "metrics.h"
#include "power.h"
#include "knob_dyn.h"
#include "ui.h"

/* ------------------------------------------------------------ sensitivity */

static const char *const s_sens_name[] = {"", "bem lenta", "lenta", "média", "normal", "rápida"};

uint8_t ajustes_knob_level(void)
{
    uint8_t l = settings_get_u8("knob", 4);
    return l < 1 || l > 5 ? 4 : l;
}

int ajustes_knob_divisor(uint8_t level)
{
    return 6 - level; /* level 5 = every pulse is a step */
}

/* Knob feel (knob_dyn.c): 0 desligada .. 3 forte */
static const char *const s_dyn_name[] = {"desligada", "leve", "média", "forte"};

uint8_t ajustes_knob_accel(void)
{
    uint8_t l = settings_get_u8("kacc", 2);
    return l > 3 ? 2 : l;
}

uint8_t ajustes_knob_inertia(void)
{
    uint8_t l = settings_get_u8("kine", 1);
    return l > 3 ? 1 : l;
}

/* ------------------------------------------------------------ status rows */

enum { R_VER, R_WIFI, R_IP, R_POWER, R_CORE, R_UI, R_LAT, R_HALAT, R_BOOT, R_RAM, R_TREND, R_PSRAM, R_SD, R_PART, R_UP, R_N };
static const char *const s_keys[R_N] = {"Versão", "Wi-Fi", "Endereço", "Energia", "DialCore", "Tela",
                                        "Knob até a tela", "HA até a tela", "Boot até a tela", "RAM interna",
                                        "RAM em 24 h", "PSRAM", "microSD",
                                        "Partição", "Ligado há"};
static lv_obj_t *s_list, *s_vals[R_N];
static lv_obj_t *s_v_acc, *s_v_ine;
static lv_obj_t *s_v_bright, *s_v_sens, *s_v_rot, *s_v_lcd, *s_v_dim, *s_v_off, *s_v_clock, *s_v_clockb, *s_v_unlock, *s_v_eco;

/* ------------------------------------------------------------ ring editor */

typedef struct {
    const char *title;
    int min, max, step;
    int (*get)(void);
    void (*set)(int v);
    const char *(*word)(int v); /* optional line under the number */
} editor_t;

static const editor_t *s_ed;
static lv_obj_t *s_ed_box, *s_ed_arc, *s_ed_val, *s_ed_word;

static void refresh_rows(void);

static void editor_show(void)
{
    int v = s_ed->get();
    lv_arc_set_value(s_ed_arc, v);
    lv_label_set_text_fmt(s_ed_val, "%d", v);
    lv_label_set_text(s_ed_word, s_ed->word ? s_ed->word(v) : "gire o knob");
}

static const editor_t ED_CLOCK;

static void editor_close(void)
{
    if (!s_ed_box) return;
    if (s_ed == &ED_CLOCK) dial_ui_set_backlight_override(-1, false);
    lv_obj_delete(s_ed_box);
    s_ed_box = NULL;
    s_ed = NULL;
    dial_ui_set_knob_mode(KD_FREE);
    refresh_rows();
}

static void editor_tap_cb(lv_event_t *e)
{
    editor_close();
}

static void editor_arc_cb(lv_event_t *e)
{
    s_ed->set(lv_arc_get_value(s_ed_arc));
    editor_show();
}

static void editor_open(lv_obj_t *scr, const editor_t *ed, uint32_t color)
{
    s_ed = ed;
    /* a value: no coast; a short scale (0..3, 1..5): one step per detent */
    dial_ui_set_knob_mode((ed->max - ed->min) / ed->step <= 10 ? KD_PRECISE : KD_VALUE);
    s_ed_box = lv_obj_create(scr);
    lv_obj_remove_style_all(s_ed_box);
    lv_obj_set_size(s_ed_box, DIAL_LCD_W, DIAL_LCD_H);
    lv_obj_set_style_bg_color(s_ed_box, DIAL_COLOR_BG, 0);
    lv_obj_set_style_bg_opa(s_ed_box, LV_OPA_COVER, 0);
    lv_obj_set_scrollable(s_ed_box, false);
    /* just under the shell's back button, which stays on top */
    lv_obj_move_to_index(s_ed_box, (int32_t)lv_obj_get_child_count(scr) - 2);

    s_ed_arc = lv_arc_create(s_ed_box);
    lv_obj_set_size(s_ed_arc, 330, 330);
    lv_obj_center(s_ed_arc);
    lv_arc_set_rotation(s_ed_arc, 270); /* open at the top, where the back button is */
    lv_arc_set_bg_angles(s_ed_arc, 32, 328);
    lv_arc_set_range(s_ed_arc, ed->min, ed->max);
    lv_obj_set_style_arc_width(s_ed_arc, 16, LV_PART_MAIN);
    lv_obj_set_style_arc_width(s_ed_arc, 16, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(s_ed_arc, DIAL_COLOR_SURFACE, LV_PART_MAIN);
    lv_obj_set_style_arc_color(s_ed_arc, lv_color_hex(color), LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(s_ed_arc, DIAL_COLOR_TEXT, LV_PART_KNOB);
    lv_obj_set_style_pad_all(s_ed_arc, 2, LV_PART_KNOB);
    lv_obj_add_event_cb(s_ed_arc, editor_arc_cb, LV_EVENT_VALUE_CHANGED, NULL);

    lv_obj_t *t = ui_label(s_ed_box, &dial_font_20, DIAL_COLOR_MUTED, ed->title);
    lv_obj_align(t, LV_ALIGN_CENTER, 0, -62);
    s_ed_val = ui_label(s_ed_box, &dial_font_56, DIAL_COLOR_TEXT, "");
    lv_obj_align(s_ed_val, LV_ALIGN_CENTER, 0, 0);
    s_ed_word = ui_label(s_ed_box, &dial_font_16, DIAL_COLOR_MUTED, "");
    lv_obj_align(s_ed_word, LV_ALIGN_CENTER, 0, 52);
    lv_obj_t *ok = ui_button(s_ed_box, LV_SYMBOL_OK, DIAL_COLOR_SURFACE, editor_tap_cb);
    lv_obj_align(ok, LV_ALIGN_CENTER, 0, 104);
    editor_show();
}

static int bright_get(void)
{
    return dial_ui_brightness();
}

static void bright_set(int v)
{
    dial_ui_set_brightness((uint8_t)v);
    settings_set_u8("bright", (uint8_t)v);
}

static int sens_get(void)
{
    return ajustes_knob_level();
}

static void sens_set(int v)
{
    settings_set_u8("knob", (uint8_t)v);
    dial_ui_set_knob_divisor(ajustes_knob_divisor((uint8_t)v));
}

static const char *sens_word(int v)
{
    return s_sens_name[v];
}

static int acc_get(void)
{
    return ajustes_knob_accel();
}

static void acc_set(int v)
{
    settings_set_u8("kacc", (uint8_t)v);
    dial_ui_set_knob_dynamics(v, ajustes_knob_inertia());
}

static int ine_get(void)
{
    return ajustes_knob_inertia();
}

static void ine_set(int v)
{
    settings_set_u8("kine", (uint8_t)v);
    dial_ui_set_knob_dynamics(ajustes_knob_accel(), v);
}

static const char *dyn_word(int v)
{
    return s_dyn_name[v];
}

static int clockb_get(void)
{
    return idle_clock_brightness();
}

static void clockb_set(int v)
{
    idle_set_clock_brightness(v);
    dial_ui_set_backlight_override(v, false); /* see it while choosing */
}

static const char *clockb_word(int v)
{
    return "assim fica o relógio";
}

static const editor_t ED_BRIGHT = {"Brilho", 3, 100, 3, bright_get, bright_set, NULL};
static const editor_t ED_CLOCK = {"Brilho do relógio", 1, 20, 1, clockb_get, clockb_set, clockb_word};
static const editor_t ED_SENS = {"Sensibilidade do knob", 1, 5, 1, sens_get, sens_set, sens_word};
static const editor_t ED_ACC = {"Aceleração", 0, 3, 1, acc_get, acc_set, dyn_word};
static const editor_t ED_INE = {"Inércia", 0, 3, 1, ine_get, ine_set, dyn_word};

/* ------------------------------------------------------------ actions */

static void on_knob(int steps)
{
    if (s_ed) {
        int v = s_ed->get() + steps * s_ed->step;
        if (v < s_ed->min) v = s_ed->min;
        if (v > s_ed->max) v = s_ed->max;
        if (v != s_ed->get()) {
            dial_haptic_play(DIAL_HAPTIC_TICK);
            s_ed->set(v);
            editor_show();
        }
        return;
    }
    lv_obj_scroll_by_bounded(s_list, 0, -steps * 40, LV_ANIM_ON);
}

static bool on_back(void)
{
    if (!s_ed) return false;
    editor_close();
    return true;
}

static void update_cb(lv_event_t *e)
{
    esp_err_t r = ota_start_url(NULL);
    if (r == ESP_ERR_WIFI_NOT_CONNECT) ui_toast("Sem Wi-Fi");
    else if (r != ESP_OK) ui_toast("Atualização em andamento");
}

static void wifi_cb(lv_event_t *e)
{
    ui_wifi_open(); /* QR code on the screen, network page on the iPhone */
}

static void bright_cb(lv_event_t *e)
{
    editor_open(lv_obj_get_screen(s_list), &ED_BRIGHT, 0xFFB547);
}

static void sens_cb(lv_event_t *e)
{
    editor_open(lv_obj_get_screen(s_list), &ED_SENS, 0x4AA3FF);
}

static void acc_cb(lv_event_t *e)
{
    editor_open(lv_obj_get_screen(s_list), &ED_ACC, 0x3DDC97);
}

static void ine_cb(lv_event_t *e)
{
    editor_open(lv_obj_get_screen(s_list), &ED_INE, 0xA78BFA);
}

static void rot_cb(lv_event_t *e)
{
    bool on = !dial_ui_rotate180();
    dial_ui_set_rotate180(on);
    settings_set_u8("rot", on);
    refresh_rows();
}

static void lcd_cb(lv_event_t *e)
{
    /* 40 -> 80 -> Auto -> 40 */
    int m = screen_mode();
    screen_set_mode(m == SCREEN_40 ? SCREEN_80 : m == SCREEN_80 ? SCREEN_AUTO : SCREEN_40);
    refresh_rows();
}

static void dim_cb(lv_event_t *e)
{
    idle_setting_next(IDLE_SET_DIM);
    refresh_rows();
}

static void off_cb(lv_event_t *e)
{
    idle_setting_next(IDLE_SET_OFF);
    refresh_rows();
}

static void clock_cb(lv_event_t *e)
{
    idle_setting_next(IDLE_SET_CLOCK);
    refresh_rows();
}

static void unlock_cb(lv_event_t *e)
{
    idle_setting_next(IDLE_SET_UNLOCK);
    refresh_rows();
}

static void eco_cb(lv_event_t *e)
{
    energy_setting_next();
    refresh_rows();
}

static void clockb_cb(lv_event_t *e)
{
    editor_open(lv_obj_get_screen(s_list), &ED_CLOCK, 0x9AA4B5);
    dial_ui_set_backlight_override(idle_clock_brightness(), false);
}

static void reboot_cb(lv_event_t *e)
{
    esp_restart();
}

/* ------------------------------------------------------------ build */

static lv_obj_t *setting_row(lv_obj_t *parent, const char *key, lv_event_cb_t cb)
{
    lv_obj_t *b = lv_button_create(parent);
    lv_obj_set_size(b, 236, 50);
    lv_obj_set_style_bg_color(b, DIAL_COLOR_SURFACE, 0);
    lv_obj_set_style_radius(b, 25, 0);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_set_style_pad_hor(b, 18, 0);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *k = ui_label(b, &dial_font_16, DIAL_COLOR_TEXT, key);
    lv_obj_align(k, LV_ALIGN_LEFT_MID, 0, 0);
    lv_obj_t *v = ui_label(b, &dial_font_20, DIAL_COLOR_ACCENT, "");
    lv_obj_align(v, LV_ALIGN_RIGHT_MID, 0, 0);
    return v;
}

static void refresh_rows(void)
{
    lv_label_set_text_fmt(s_v_bright, "%u%%", dial_ui_brightness());
    lv_label_set_text_fmt(s_v_sens, "%u", ajustes_knob_level());
    lv_label_set_text(s_v_acc, s_dyn_name[ajustes_knob_accel()]);
    lv_label_set_text(s_v_ine, s_dyn_name[ajustes_knob_inertia()]);
    lv_label_set_text(s_v_rot, dial_ui_rotate180() ? "180°" : "0°");
    lv_label_set_text(s_v_lcd, screen_mode_name(screen_mode()));
    lv_label_set_text(s_v_dim, idle_setting_text(IDLE_SET_DIM));
    lv_label_set_text(s_v_off, idle_setting_text(IDLE_SET_OFF));
    lv_label_set_text(s_v_clock, idle_setting_text(IDLE_SET_CLOCK));
    lv_label_set_text_fmt(s_v_clockb, "%d%%", idle_clock_brightness());
    lv_label_set_text(s_v_unlock, idle_setting_text(IDLE_SET_UNLOCK));
    lv_label_set_text(s_v_eco, energy_setting_text());
}

static void tick(void)
{
    const esp_app_desc_t *app = esp_app_get_description();
    const esp_partition_t *run = esp_ota_get_running_partition();
    net_state_t n;
    net_get_state(&n);
    link_state_t l;
    link_get_state(&l);
    uint32_t fps, fms, p50, p95;
    dial_ui_perf(&fps, &fms);
    int64_t up = esp_timer_get_time() / 1000000;
    int mv = dial_power_rail_mv();

    lv_label_set_text(s_vals[R_VER], app->version);
    lv_label_set_text(s_vals[R_PART], run ? run->label : "?");
    if (n.connected) lv_label_set_text_fmt(s_vals[R_WIFI], "%s · %d dBm%s", n.ssid, n.rssi, n.ap_mode ? " · config" : "");
    else if (n.ap_mode) lv_label_set_text_fmt(s_vals[R_WIFI], "config: %s", n.ap_ssid);
    else if (0) lv_label_set_text_fmt(s_vals[R_WIFI], "%s · %d dBm", n.ssid, n.rssi);
    else lv_label_set_text(s_vals[R_WIFI], "conectando...");
    lv_label_set_text_fmt(s_vals[R_IP], "%s", n.connected ? "dialos.local" : n.ip);
    power_t pw;
    power_get(&pw);
    if (pw.usb) lv_label_set_text_fmt(s_vals[R_POWER], "na tomada (USB) · %d mV", mv);
    else if (pw.minutes_left >= 0)
        lv_label_set_text_fmt(s_vals[R_POWER], "bateria %d%% · ~%dh%02d · %d.%02d V", pw.pct, pw.minutes_left / 60,
                              pw.minutes_left % 60, pw.mv / 1000, (pw.mv % 1000) / 10);
    else lv_label_set_text_fmt(s_vals[R_POWER], "bateria %d%% · %d.%02d V", pw.pct, pw.mv / 1000, (pw.mv % 1000) / 10);
    lv_label_set_text(s_vals[R_CORE], dcota_status_line());
    lv_label_set_text_fmt(s_vals[R_UI], "%u fps · %u ms/quadro · %d MHz", (unsigned)fps, (unsigned)fms,
                          dial_ui_lcd_mhz());
    refresh_rows(); /* Auto may have switched speed */
    if (dial_ui_knob_latency(&p50, &p95)) {
        lv_label_set_text_fmt(s_vals[R_LAT], "%u ms típico · %u ms p95", (unsigned)(p50 / 1000),
                              (unsigned)(p95 / 1000));
    } else {
        lv_label_set_text(s_vals[R_LAT], "gire o knob no launcher");
    }
    uint32_t cnt;
    if (dial_ui_event_latency(&p50, &p95, &cnt)) {
        lv_label_set_text_fmt(s_vals[R_HALAT], "%u ms típico · %u ms p95", (unsigned)(p50 / 1000), (unsigned)(p95 / 1000));
    } else {
        lv_label_set_text(s_vals[R_HALAT], "abra Casa e mude algo no HA");
    }
    metrics_t mt;
    metrics_get(&mt);
    if (mt.boot_ms) lv_label_set_text_fmt(s_vals[R_BOOT], "%u.%02u s%s", (unsigned)(mt.boot_ms / 1000),
                                          (unsigned)(mt.boot_ms % 1000 / 10), mt.boot_from_power ? "" : " (desde o app)");
    if (mt.hours >= 1) {
        lv_label_set_text_fmt(s_vals[R_TREND], "%+.1f KB/h em %.0f h · mín %u KB", mt.internal_slope / 1024,
                              mt.hours, (unsigned)(mt.internal_min >> 10));
    } else {
        lv_label_set_text_fmt(s_vals[R_TREND], "medindo… · mín %u KB",
                              (unsigned)(mt.internal_min >> 10));
    }
    lv_label_set_text_fmt(s_vals[R_RAM], "%u KB · bloco %u KB",
                          (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) >> 10),
                          (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) >> 10));
    lv_label_set_text_fmt(s_vals[R_PSRAM], "%u KB livres", (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) >> 10));
    if (dial_sd_mounted()) lv_label_set_text_fmt(s_vals[R_SD], "%u MB", (unsigned)dial_sd_size_mb());
    else lv_label_set_text(s_vals[R_SD], "sem cartão");
    lv_label_set_text_fmt(s_vals[R_UP], "%dh%02dm%02ds", (int)(up / 3600), (int)(up / 60 % 60), (int)(up % 60));
}

static void open(lv_obj_t *scr)
{
    s_ed = NULL;
    s_ed_box = NULL;
    s_list = lv_obj_create(scr);
    lv_obj_remove_style_all(s_list);
    lv_obj_set_size(s_list, 260, 290);
    lv_obj_align(s_list, LV_ALIGN_CENTER, 0, 30);
    lv_obj_set_flex_flow(s_list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(s_list, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(s_list, 10, 0);
    lv_obj_set_style_pad_ver(s_list, 10, 0);
    lv_obj_set_scrollbar_mode(s_list, LV_SCROLLBAR_MODE_OFF);
    lv_obj_set_scrollable(s_list, true);
    lv_obj_set_scroll_dir(s_list, LV_DIR_VER);

    ui_label(s_list, &dial_font_28, DIAL_COLOR_TEXT, "Ajustes");
    ui_button(s_list, LV_SYMBOL_DOWNLOAD "  Atualizar do GitHub", DIAL_COLOR_ACCENT, update_cb);
    ui_button(s_list, LV_SYMBOL_WIFI "  Outra rede Wi-Fi", DIAL_COLOR_SURFACE, wifi_cb);
    s_v_bright = setting_row(s_list, "Brilho", bright_cb);
    s_v_sens = setting_row(s_list, "Sensibilidade", sens_cb);
    s_v_acc = setting_row(s_list, "Aceleração", acc_cb);
    s_v_ine = setting_row(s_list, "Inércia", ine_cb);
    s_v_rot = setting_row(s_list, "Girar a tela", rot_cb);
    s_v_lcd = setting_row(s_list, "Velocidade", lcd_cb);
    s_v_dim = setting_row(s_list, "Escurecer", dim_cb);
    s_v_off = setting_row(s_list, "Apagar", off_cb);
    s_v_clock = setting_row(s_list, "Relógio", clock_cb);
    s_v_clockb = setting_row(s_list, "Brilho relógio", clockb_cb);
    s_v_unlock = setting_row(s_list, "Desbloqueio", unlock_cb);
    s_v_eco = setting_row(s_list, "Economia", eco_cb);
    refresh_rows();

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
        lv_label_set_long_mode(s_vals[i], LV_LABEL_LONG_MODE_WRAP);
    }
    ui_button(s_list, LV_SYMBOL_REFRESH "  Reiniciar", DIAL_COLOR_SURFACE, reboot_cb);
    lv_obj_t *pad = lv_obj_create(s_list); /* room to scroll the last row above the bezel */
    lv_obj_remove_style_all(pad);
    lv_obj_set_size(pad, 10, 50);
}

const dial_app_t app_settings = {.name = "Ajustes", .subtitle = "atualizar, tela, knob, sistema",
                                 .icon = DIAL_ICON_SETTINGS, .color = 0x3B82F6, .open = open,
                                 .on_knob = on_knob, .tick = tick, .back = on_back};
