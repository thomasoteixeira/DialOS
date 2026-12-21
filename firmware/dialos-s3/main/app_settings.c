/*
 * Ajustes: rings, like every DialOS app (ui_ring_menu). Five groups; each
 * opens a ring of its settings with the value in the centre. Tap: a choice
 * goes to the next value, a number opens the ring editor (knob or drag).
 *
 *   Tela      Brilho, Girar a tela, Velocidade, Escurecer, Apagar
 *   Relógio   Relógio em descanso, Na bateria, Brilho do relógio, Desbloqueio
 *   Knob      Sensibilidade, Aceleração
 *   Energia   Bateria (read only), Economia, Hibernar
 *   Sistema   Atualizar, Wi-Fi (another network), DialCore, Diagnóstico
 *             (the status lines, read only), Reiniciar (tap twice)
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
#include "palm.h"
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

/* ------------------------------------------------------------ diagnóstico rows */

enum { R_VER, R_WIFI, R_IP, R_POWER, R_CORE, R_UI, R_LAT, R_HALAT, R_BOOT, R_RAM, R_TREND, R_PSRAM, R_SD, R_PART, R_UP, R_N };
static const char *const s_keys[R_N] = {"Versão", "Wi-Fi", "Endereço", "Energia", "DialCore", "Tela",
                                        "Knob até a tela", "HA até a tela", "Boot até a tela", "RAM interna",
                                        "RAM em 24 h", "PSRAM", "microSD",
                                        "Partição", "Ligado há"};
static lv_obj_t *s_vals[R_N];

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

static void refresh(void);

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
    refresh();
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
    dial_ui_set_knob_accel(v);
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


/* Diagnóstico: the status lines (read only). */
static void diag_tick(void)
{
    if (!s_vals[0]) return;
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


/* ------------------------------------------------------------ the rings */

enum { G_TELA, G_RELOGIO, G_KNOB, G_ENERGIA, G_SISTEMA, G_N };
static const ui_ring_item_t s_groups[G_N] = {
    {DIAL_I56_SUN, "Tela", 0xFFB547},      {DIAL_I56_CLOCK, "Relógio", 0x9AA4B5},
    {DIAL_I56_SLIDERS, "Knob", 0x4AA3FF},  {DIAL_I56_BATTERY, "Energia", 0x3DDC97},
    {DIAL_I56_CHIP, "Sistema", 0xA78BFA},
};

/* one setting: its ring item, its value line and what a tap does */
typedef struct {
    ui_ring_item_t it;
    void (*value)(char *out, size_t n);
    void (*tap)(void);
} setting_t;

static void v_bright(char *o, size_t n) { snprintf(o, n, "%u%%", dial_ui_brightness()); }
static void v_rot(char *o, size_t n) { snprintf(o, n, "%s", dial_ui_rotate180() ? "180°" : "0°"); }
static void v_lcd(char *o, size_t n) { snprintf(o, n, "%s", screen_mode_name(screen_mode())); }
static void v_dim(char *o, size_t n) { snprintf(o, n, "%s", idle_setting_text(IDLE_SET_DIM)); }
static void v_off(char *o, size_t n) { snprintf(o, n, "%s", idle_setting_text(IDLE_SET_OFF)); }
static void v_clock(char *o, size_t n) { snprintf(o, n, "%s", idle_setting_text(IDLE_SET_CLOCK)); }
static void v_cbatt(char *o, size_t n) { snprintf(o, n, "%s", idle_setting_text(IDLE_SET_CLOCK_BATT)); }
static void v_clockb(char *o, size_t n) { snprintf(o, n, "%d%%", idle_clock_brightness()); }
static void v_unlock(char *o, size_t n) { snprintf(o, n, "%s", idle_setting_text(IDLE_SET_UNLOCK)); }
static void v_sens(char *o, size_t n) { snprintf(o, n, "%u · %s", ajustes_knob_level(), s_sens_name[ajustes_knob_level()]); }
static void v_acc(char *o, size_t n) { snprintf(o, n, "%s", s_dyn_name[ajustes_knob_accel()]); }
static void v_palm(char *o, size_t n) { snprintf(o, n, "%s", palm_setting_text()); }
static void v_palm_learn(char *o, size_t n) { snprintf(o, n, "cubra a tela quando pedir"); }
static void v_eco(char *o, size_t n) { snprintf(o, n, "%s", energy_setting_text()); }
static void v_hib(char *o, size_t n) { snprintf(o, n, "%s", energy_hibernate_text()); }
static void v_batt(char *o, size_t n)
{
    power_t p;
    power_get(&p);
    if (p.usb) snprintf(o, n, "na tomada (USB)");
    else if (p.ma > 0 && p.minutes_left >= 0) snprintf(o, n, "%d%% · ≈%d mA · ~%dh", p.pct, p.ma, p.minutes_left / 60);
    else snprintf(o, n, "%d%% · %d.%02d V", p.pct, p.mv / 1000, (p.mv % 1000) / 10);
}
static void v_ver(char *o, size_t n) { snprintf(o, n, "%s · toque para atualizar", esp_app_get_description()->version); }
static void v_wifi(char *o, size_t n)
{
    net_state_t s;
    net_get_state(&s);
    if (s.connected) snprintf(o, n, "%.24s · %d dBm", s.ssid, s.rssi);
    else if (s.ap_mode) snprintf(o, n, "configurando");
    else snprintf(o, n, "conectando…");
}
static void v_core(char *o, size_t n) { snprintf(o, n, "%.40s", dcota_status_line()); }
static void v_diag(char *o, size_t n) { snprintf(o, n, "memória, tela, latências"); }
static bool s_reboot_armed;
static int64_t s_reboot_at;
static void v_reboot(char *o, size_t n)
{
    if (s_reboot_armed && esp_timer_get_time() - s_reboot_at > 3000000) s_reboot_armed = false;
    snprintf(o, n, "%s", s_reboot_armed ? "toque de novo para reiniciar" : "toque duas vezes");
}

static lv_obj_t *s_scr;
static void bright_cb(void) { editor_open(s_scr, &ED_BRIGHT, 0xFFB547); }
static void rot_cb(void)
{
    bool on = !dial_ui_rotate180();
    dial_ui_set_rotate180(on);
    settings_set_u8("rot", on);
}
static void lcd_cb(void)
{
    int m = screen_mode(); /* 40 -> 80 -> Auto -> 40 */
    screen_set_mode(m == SCREEN_40 ? SCREEN_80 : m == SCREEN_80 ? SCREEN_AUTO : SCREEN_40);
}
static void dim_cb(void) { idle_setting_next(IDLE_SET_DIM); }
static void off_cb(void) { idle_setting_next(IDLE_SET_OFF); }
static void clock_cb(void) { idle_setting_next(IDLE_SET_CLOCK); }
static void cbatt_cb(void) { idle_setting_next(IDLE_SET_CLOCK_BATT); }
static void clockb_cb(void)
{
    editor_open(s_scr, &ED_CLOCK, 0x9AA4B5);
    dial_ui_set_backlight_override(idle_clock_brightness(), false);
}
static void unlock_cb(void) { idle_setting_next(IDLE_SET_UNLOCK); }
static void sens_cb(void) { editor_open(s_scr, &ED_SENS, 0x4AA3FF); }
static void acc_cb(void) { editor_open(s_scr, &ED_ACC, 0x3DDC97); }
static void eco_cb(void) { energy_setting_next(); }
static void hib_cb(void) { energy_hibernate_next(); }
static void update_cb(void)
{
    esp_err_t r = ota_start_url(NULL);
    if (r == ESP_ERR_WIFI_NOT_CONNECT) ui_toast("Sem Wi-Fi");
    else if (r != ESP_OK) ui_toast("Atualização em andamento");
}
static void wifi_cb(void) { ui_wifi_open(); /* QR code on the screen, network page on the iPhone */ }
static void diag_cb(void);
static void reboot_cb(void)
{
    if (s_reboot_armed && esp_timer_get_time() - s_reboot_at < 3000000) esp_restart();
    s_reboot_armed = true;
    s_reboot_at = esp_timer_get_time();
}

static const setting_t S_TELA[] = {
    {{DIAL_I56_SUN, "Brilho", 0xFFB547}, v_bright, bright_cb},
    {{DIAL_I56_ROTATE, "Girar a tela", 0xFFB547}, v_rot, rot_cb},
    {{DIAL_I56_SPEED, "Velocidade", 0xFFB547}, v_lcd, lcd_cb},
    {{DIAL_I56_MOON, "Escurecer", 0xFFB547}, v_dim, dim_cb},
    {{DIAL_I56_POWER, "Apagar", 0xFFB547}, v_off, off_cb},
    {{DIAL_I56_HAND, "Cobrir c/ mão", 0xFFB547}, v_palm, palm_setting_tap},
    {{DIAL_I56_HAND, "Aprender mão", 0xFFB547}, v_palm_learn, palm_calibrate},
};
static const setting_t S_RELOGIO[] = {
    {{DIAL_I56_CLOCK, "Em descanso", 0x9AA4B5}, v_clock, clock_cb},
    {{DIAL_I56_BATTERY, "Na bateria", 0x9AA4B5}, v_cbatt, cbatt_cb},
    {{DIAL_I56_SUN, "Brilho", 0x9AA4B5}, v_clockb, clockb_cb},
    {{DIAL_I56_UNLOCK, "Desbloqueio", 0x9AA4B5}, v_unlock, unlock_cb},
};
static const setting_t S_KNOB[] = {
    {{DIAL_I56_SLIDERS, "Sensibilidade", 0x4AA3FF}, v_sens, sens_cb},
    {{DIAL_I56_SPEED, "Aceleração", 0x4AA3FF}, v_acc, acc_cb},
};
static const setting_t S_ENERGIA[] = {
    {{DIAL_I56_BATTERY, "Bateria", 0x3DDC97}, v_batt, NULL},
    {{DIAL_I56_LEAF, "Economia", 0x3DDC97}, v_eco, eco_cb},
    {{DIAL_I56_BED, "Hibernar", 0x3DDC97}, v_hib, hib_cb},
};
static const setting_t S_SISTEMA[] = {
    {{DIAL_I56_DOWNLOAD, "Versão", 0xA78BFA}, v_ver, update_cb},
    {{DIAL_ICON_WIFI, "Wi-Fi", 0xA78BFA}, v_wifi, wifi_cb},
    {{DIAL_I56_CHIP, "DialCore", 0xA78BFA}, v_core, NULL},
    {{DIAL_I56_CHART, "Diagnóstico", 0xA78BFA}, v_diag, diag_cb},
    {{DIAL_ICON_SYNC, "Reiniciar", 0xFF5D6C}, v_reboot, reboot_cb},
};
static const struct {
    const setting_t *s;
    int n;
} s_sets[G_N] = {
    {S_TELA, 7}, {S_RELOGIO, 4}, {S_KNOB, 2}, {S_ENERGIA, 3}, {S_SISTEMA, 5},
};

typedef enum { V_GROUPS, V_ITEMS, V_DIAG } view_t;
static view_t s_v;
static int s_g; /* the group open (V_ITEMS) */
static lv_obj_t *s_view, *s_list;
static ui_ring_menu_t s_menu;
static ui_ring_item_t s_items[8];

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
    memset(s_vals, 0, sizeof(s_vals));
    s_list = NULL;
    return s_view;
}

/* the centre line: the value of the setting in focus (or what the group holds) */
static void refresh(void)
{
    if (s_v == V_DIAG || !s_menu.root) return;
    char b[64];
    if (s_v == V_GROUPS) {
        static const char *const hint[G_N] = {"brilho, girar, apagar", "descanso, desbloqueio",
                                              "sensibilidade, aceleração", "bateria, economia, hibernar",
                                              "versão, Wi-Fi, diagnóstico"};
        ui_ring_menu_sub(&s_menu, hint[s_menu.focus], DIAL_COLOR_MUTED);
        return;
    }
    const setting_t *st = &s_sets[s_g].s[s_menu.focus];
    if (st != &S_SISTEMA[4]) s_reboot_armed = false;
    st->value(b, sizeof(b));
    ui_ring_menu_sub(&s_menu, b, s_reboot_armed ? lv_color_hex(0xFF5D6C) : DIAL_COLOR_ACCENT);
}

static void show(view_t v);

static void group_open(int i)
{
    s_g = i;
    show(V_ITEMS);
}

static void item_open(int i)
{
    const setting_t *st = &s_sets[s_g].s[i];
    if (!st->tap) {
        dial_haptic_play(DIAL_HAPTIC_SOFT); /* read only */
        return;
    }
    st->tap();
    refresh();
}

static void diag_cb(void)
{
    show(V_DIAG);
}

static void build_diag(lv_obj_t *v)
{
    s_list = lv_obj_create(v);
    lv_obj_remove_style_all(s_list);
    lv_obj_set_size(s_list, 260, 290);
    lv_obj_align(s_list, LV_ALIGN_CENTER, 0, 30);
    lv_obj_set_flex_flow(s_list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(s_list, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(s_list, 10, 0);
    lv_obj_set_style_pad_ver(s_list, 10, 0);
    lv_obj_set_scrollbar_mode(s_list, LV_SCROLLBAR_MODE_OFF);
    lv_obj_set_scroll_dir(s_list, LV_DIR_VER);
    ui_label(s_list, &dial_font_28, DIAL_COLOR_TEXT, "Diagnóstico");
    for (int i = 0; i < R_N; i++) {
        lv_obj_t *row = lv_obj_create(s_list);
        lv_obj_remove_style_all(row);
        lv_obj_set_size(row, 230, LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(row, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_clickable(row, false);
        ui_label(row, &dial_font_16, DIAL_COLOR_MUTED, s_keys[i]);
        s_vals[i] = ui_label(row, &dial_font_20, DIAL_COLOR_TEXT, "");
        lv_obj_set_width(s_vals[i], 230);
        lv_label_set_long_mode(s_vals[i], LV_LABEL_LONG_MODE_WRAP);
    }
    lv_obj_t *pad = lv_obj_create(s_list); /* room to scroll the last row above the bezel */
    lv_obj_remove_style_all(pad);
    lv_obj_set_size(pad, 10, 50);
    diag_tick();
}

static void show(view_t v)
{
    if (v != s_v) dial_ui_knob_stop();
    s_v = v;
    lv_obj_t *p = new_view();
    if (v == V_GROUPS) {
        ui_ring_menu(&s_menu, p, s_groups, G_N, s_g, group_open, NULL);
    } else if (v == V_ITEMS) {
        int n = s_sets[s_g].n;
        for (int i = 0; i < n; i++) s_items[i] = s_sets[s_g].s[i].it;
        ui_ring_menu(&s_menu, p, s_items, n, 0, item_open, NULL);
    } else {
        build_diag(p);
    }
    refresh();
}

/* ------------------------------------------------------------ app */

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
    if (s_v == V_DIAG) {
        lv_obj_scroll_by_bounded(s_list, 0, -steps * 40, LV_ANIM_ON);
        return;
    }
    if (ui_ring_menu_knob(&s_menu, steps)) refresh();
}

static bool on_back(void)
{
    if (s_ed) {
        editor_close();
        return true;
    }
    if (s_v == V_DIAG) {
        s_g = G_SISTEMA;
        show(V_ITEMS);
        ui_ring_menu_focus(&s_menu, 3);
        refresh();
        return true;
    }
    if (s_v == V_ITEMS) {
        show(V_GROUPS);
        return true;
    }
    return false;
}

static void tick(void)
{
    if (s_v == V_DIAG) diag_tick();
    else if (!s_ed) refresh(); /* battery, Wi-Fi, DialCore move */
}

static void open(lv_obj_t *scr)
{
    s_scr = scr;
    s_ed = NULL;
    s_ed_box = NULL;
    s_view = NULL;
    s_g = 0;
    s_v = V_GROUPS;
    s_reboot_armed = false;
    show(V_GROUPS);
}

const dial_app_t app_settings = {.name = "Ajustes", .subtitle = "tela, relógio, knob, energia, sistema",
                                 .icon = DIAL_ICON_SETTINGS, .color = 0x3B82F6, .open = open,
                                 .on_knob = on_knob, .tick = tick, .back = on_back};
