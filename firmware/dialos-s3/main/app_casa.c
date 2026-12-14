/*
 * Casa Araruama / Casa São Paulo: one Home Assistant panel per house.
 *
 *   knob        moves the focus through the entities
 *   tap         acts on the entity: toggle (light, switch, fan...), run
 *               (scene, script, button), play/pause (media); climate opens
 *               the ring editor
 *   long press  ring editor for the entity's value: brightness, position,
 *               fan speed, target temperature, volume (knob changes it,
 *               sent 400 ms after the knob stops)
 *
 * Alarm, locks and gates/garage doors open a sheet of actions: arming,
 * locking and closing are one deliberate tap there; disarming, unlocking and
 * opening also take the Dial PIN, entered with the knob (docs/04 §5).
 */
#include "esp_attr.h" /* EXT_RAM_BSS_ATTR: big tables in PSRAM, internal RAM is for TLS */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "esp_timer.h"
#include "ha.h"
#include "pin.h"
#include "ui.h"

typedef struct {
    float min, max, step;
    const char *service;
    const char *fmt_data; /* printf with one float */
    const char *unit;
    float scale; /* value sent = shown * scale */
} edit_kind_t;

static int s_house;
static uint32_t s_color;
static lv_obj_t *s_list, *s_status, *s_dot;
static lv_obj_t *s_rows[HA_MAX_ENT], *s_icons[HA_MAX_ENT], *s_vals[HA_MAX_ENT];
static int s_n_rows, s_focus;
EXT_RAM_BSS_ATTR static ha_entity_t s_ent[HA_MAX_ENT];
static int s_n_ent;
static uint32_t s_gen;
static lv_timer_t *s_timer;

/* editor */
static lv_obj_t *s_ed_box, *s_ed_arc, *s_ed_val, *s_ed_unit;
static const edit_kind_t *s_ed_kind;
static char s_ed_entity[64], s_ed_domain[24];
static float s_ed_v;
static int64_t s_ed_dirty_us; /* 0 = nothing to send */

/* ------------------------------------------------------------ helpers */

static void domain_of(const char *id, char *d, size_t n)
{
    const char *dot = strchr(id, '.');
    size_t l = dot ? (size_t)(dot - id) : strlen(id);
    if (l >= n) l = n - 1;
    memcpy(d, id, l);
    d[l] = 0;
}

static bool is(const char *d, const char *x)
{
    return strcmp(d, x) == 0;
}

static bool is_secure(const ha_entity_t *e, const char *d)
{
    if (is(d, "alarm_control_panel") || is(d, "lock")) return true;
    if (is(d, "cover")) return is(e->dclass, "garage") || is(e->dclass, "gate") || is(e->dclass, "door");
    return false;
}

static bool is_active(const ha_entity_t *e)
{
    static const char *const on[] = {"on", "open", "opening", "playing", "heat", "cool", "heat_cool", "auto",
                                     "dry", "fan_only", "unlocked", "triggered", "home", "cleaning"};
    for (size_t i = 0; i < sizeof(on) / sizeof(on[0]); i++) {
        if (is(e->state, on[i])) return true;
    }
    return false;
}

static const char *icon_for(const ha_entity_t *e, const char *d)
{
    if (is(d, "light")) return DIAL_SYM_BULB;
    if (is(d, "switch") || is(d, "input_boolean")) return DIAL_SYM_PLUG;
    if (is(d, "climate") || is(d, "water_heater")) return DIAL_SYM_THERMO;
    if (is(d, "lock")) return DIAL_SYM_LOCK;
    if (is(d, "alarm_control_panel")) return DIAL_SYM_SHIELD;
    if (is(d, "cover")) return DIAL_SYM_DOOR;
    if (is(d, "scene")) return DIAL_SYM_MAGIC;
    if (is(d, "script") || is(d, "automation")) return LV_SYMBOL_PLAY;
    if (is(d, "media_player")) return LV_SYMBOL_AUDIO;
    if (is(d, "fan")) return LV_SYMBOL_REFRESH;
    if (is(d, "button") || is(d, "input_button")) return LV_SYMBOL_OK;
    if (is(d, "sensor") && (is(e->dclass, "temperature") || is(e->unit, "°C"))) return DIAL_SYM_THERMO;
    if (is(d, "sensor") && is(e->dclass, "battery")) return LV_SYMBOL_BATTERY_2;
    if (is(d, "binary_sensor")) return LV_SYMBOL_EYE_OPEN;
    return LV_SYMBOL_LIST;
}

static const char *state_word(const char *s)
{
    static const char *const map[][2] = {
        {"on", "ligado"},          {"off", "desligado"},        {"unavailable", "indisponível"},
        {"unknown", "—"},          {"open", "aberto"},          {"closed", "fechado"},
        {"opening", "abrindo"},    {"closing", "fechando"},     {"locked", "trancado"},
        {"unlocked", "destrancado"}, {"locking", "trancando"},  {"unlocking", "destrancando"},
        {"jammed", "travado"},     {"disarmed", "desarmado"},   {"armed_away", "armado fora"},
        {"armed_home", "armado casa"}, {"armed_night", "armado noite"}, {"armed_vacation", "armado férias"},
        {"arming", "armando"},     {"pending", "aguardando"},   {"triggered", "DISPARADO"},
        {"playing", "tocando"},    {"paused", "pausado"},       {"idle", "parado"},
        {"standby", "em espera"},  {"heat", "aquecer"},         {"cool", "resfriar"},
        {"heat_cool", "auto"},     {"auto", "auto"},            {"dry", "secar"},
        {"fan_only", "ventilar"},  {"home", "em casa"},         {"not_home", "fora"},
        {"cleaning", "limpando"},  {"docked", "na base"},       {"", "…"},
    };
    for (size_t i = 0; i < sizeof(map) / sizeof(map[0]); i++) {
        if (is(s, map[i][0])) return map[i][1];
    }
    return s;
}

static void fmt_value(const ha_entity_t *e, const char *d, char *out, size_t n)
{
    if ((is(d, "climate") || is(d, "water_heater")) && (e->has_n1 || e->has_n2)) {
        if (e->has_n1 && e->has_n2 && !is(e->state, "off")) snprintf(out, n, "%.1f° → %.1f°", e->n1, e->n2);
        else if (e->has_n1) snprintf(out, n, "%.1f° · %s", e->n1, state_word(e->state));
        else snprintf(out, n, "%s", state_word(e->state));
        return;
    }
    if (is(e->state, "on") && e->has_n1 && (is(d, "light") || is(d, "fan"))) {
        snprintf(out, n, "%d%%", (int)lroundf(e->n1));
        return;
    }
    if (is(d, "cover") && e->has_n1 && !is(e->state, "opening") && !is(e->state, "closing")) {
        snprintf(out, n, e->n1 <= 0 ? "fechado" : e->n1 >= 100 ? "aberto" : "%d%%", (int)lroundf(e->n1));
        return;
    }
    if (is(d, "sensor") || is(d, "number") || is(d, "input_number")) {
        snprintf(out, n, "%s%s%s", e->state, e->unit[0] ? " " : "", e->unit);
        return;
    }
    if (is(d, "binary_sensor")) {
        bool on = is(e->state, "on");
        const char *dc = e->dclass;
        const char *w = is(dc, "door") || is(dc, "window") || is(dc, "opening") || is(dc, "garage_door")
                            ? (on ? "aberto" : "fechado")
                        : is(dc, "motion") || is(dc, "occupancy") || is(dc, "presence")
                            ? (on ? "detectado" : "livre")
                        : is(dc, "moisture") ? (on ? "molhado" : "seco")
                        : is(dc, "smoke") || is(dc, "gas") || is(dc, "problem") || is(dc, "safety")
                            ? (on ? "ALERTA" : "ok")
                        : is(dc, "connectivity") ? (on ? "conectado" : "desconectado")
                                                 : state_word(e->state);
        snprintf(out, n, "%s", w);
        return;
    }
    if (is(d, "scene") || is(d, "script") || is(d, "button") || is(d, "input_button")) {
        snprintf(out, n, is(e->state, "unavailable") ? "indisponível" : is(e->state, "on") ? "rodando" : "tocar");
        return;
    }
    snprintf(out, n, "%s", state_word(e->state));
}

/* ------------------------------------------------------------ editor */

static const edit_kind_t ED_LIGHT = {0, 100, 5, "turn_on", "{\"brightness_pct\":%.0f}", "%", 1};
static const edit_kind_t ED_COVER = {0, 100, 10, "set_cover_position", "{\"position\":%.0f}", "%", 1};
static const edit_kind_t ED_FAN = {0, 100, 10, "set_percentage", "{\"percentage\":%.0f}", "%", 1};
static const edit_kind_t ED_CLIMATE = {16, 30, 0.5f, "set_temperature", "{\"temperature\":%.1f}", "°C", 1};
static const edit_kind_t ED_VOLUME = {0, 100, 5, "volume_set", "{\"volume_level\":%.2f}", "%", 0.01f};

static const edit_kind_t *edit_kind(const ha_entity_t *e, const char *d, float *v)
{
    if (is(d, "light")) {
        *v = is(e->state, "on") ? (e->has_n1 ? e->n1 : 100) : 0;
        return &ED_LIGHT;
    }
    if (is(d, "cover") && e->has_n1 && !is_secure(e, d)) {
        *v = e->n1;
        return &ED_COVER;
    }
    if (is(d, "fan")) {
        *v = is(e->state, "on") ? (e->has_n1 ? e->n1 : 100) : 0;
        return &ED_FAN;
    }
    if (is(d, "climate")) {
        *v = e->has_n2 ? e->n2 : 22;
        return &ED_CLIMATE;
    }
    if (is(d, "media_player") && e->has_n1) {
        *v = e->n1;
        return &ED_VOLUME;
    }
    return NULL;
}

static void editor_show(void)
{
    const edit_kind_t *k = s_ed_kind;
    lv_arc_set_value(s_ed_arc, (int32_t)lroundf((s_ed_v - k->min) / k->step));
    char b[16];
    if (k->step < 1) snprintf(b, sizeof(b), "%.1f", s_ed_v);
    else snprintf(b, sizeof(b), "%d", (int)lroundf(s_ed_v));
    lv_label_set_text(s_ed_val, b);
    if (k == &ED_LIGHT || k == &ED_FAN) lv_label_set_text(s_ed_unit, s_ed_v <= 0 ? "desligado" : "%");
    else lv_label_set_text(s_ed_unit, k->unit);
}

static void editor_send(void)
{
    if (!s_ed_dirty_us || !s_ed_kind) return;
    s_ed_dirty_us = 0;
    const edit_kind_t *k = s_ed_kind;
    if ((k == &ED_LIGHT || k == &ED_FAN) && s_ed_v <= 0) {
        ha_call(s_house, s_ed_domain, "turn_off", s_ed_entity, "");
        return;
    }
    char data[64];
    snprintf(data, sizeof(data), k->fmt_data, s_ed_v * k->scale);
    ha_call(s_house, s_ed_domain, k->service, s_ed_entity, data);
}

static void editor_close(void)
{
    if (!s_ed_box) return;
    editor_send();
    lv_obj_delete(s_ed_box);
    s_ed_box = NULL;
    s_ed_kind = NULL;
}

static void editor_ok_cb(lv_event_t *e)
{
    editor_close();
}

static void editor_set(float v)
{
    const edit_kind_t *k = s_ed_kind;
    if (v < k->min) v = k->min;
    if (v > k->max) v = k->max;
    if (v == s_ed_v) return;
    s_ed_v = v;
    s_ed_dirty_us = esp_timer_get_time();
    dial_haptic_play(DIAL_HAPTIC_TICK);
    editor_show();
}

static void editor_arc_cb(lv_event_t *e)
{
    editor_set(s_ed_kind->min + lv_arc_get_value(s_ed_arc) * s_ed_kind->step);
}

static void editor_open(int i)
{
    char d[24];
    domain_of(s_ent[i].id, d, sizeof(d));
    float v;
    const edit_kind_t *k = edit_kind(&s_ent[i], d, &v);
    if (!k) return;
    s_ed_kind = k;
    s_ed_v = v;
    s_ed_dirty_us = 0;
    snprintf(s_ed_entity, sizeof(s_ed_entity), "%s", s_ent[i].id);
    snprintf(s_ed_domain, sizeof(s_ed_domain), "%s", d);

    lv_obj_t *scr = lv_obj_get_screen(s_list);
    s_ed_box = lv_obj_create(scr);
    lv_obj_remove_style_all(s_ed_box);
    lv_obj_set_size(s_ed_box, DIAL_LCD_W, DIAL_LCD_H);
    lv_obj_set_style_bg_color(s_ed_box, DIAL_COLOR_BG, 0);
    lv_obj_set_style_bg_opa(s_ed_box, LV_OPA_COVER, 0);
    lv_obj_set_scrollable(s_ed_box, false);
    lv_obj_move_to_index(s_ed_box, (int32_t)lv_obj_get_child_count(scr) - 2); /* under the back button */

    s_ed_arc = lv_arc_create(s_ed_box);
    lv_obj_set_size(s_ed_arc, 330, 330);
    lv_obj_center(s_ed_arc);
    lv_arc_set_rotation(s_ed_arc, 270);
    lv_arc_set_bg_angles(s_ed_arc, 32, 328);
    lv_arc_set_range(s_ed_arc, 0, (int32_t)lroundf((k->max - k->min) / k->step));
    lv_obj_set_style_arc_width(s_ed_arc, 16, LV_PART_MAIN);
    lv_obj_set_style_arc_width(s_ed_arc, 16, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(s_ed_arc, DIAL_COLOR_SURFACE, LV_PART_MAIN);
    lv_obj_set_style_arc_color(s_ed_arc, lv_color_hex(s_color), LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(s_ed_arc, DIAL_COLOR_TEXT, LV_PART_KNOB);
    lv_obj_set_style_pad_all(s_ed_arc, 2, LV_PART_KNOB);
    lv_obj_add_event_cb(s_ed_arc, editor_arc_cb, LV_EVENT_VALUE_CHANGED, NULL);

    lv_obj_t *t = ui_label(s_ed_box, &dial_font_20, DIAL_COLOR_MUTED, s_ent[i].name);
    lv_obj_set_width(t, 220);
    lv_label_set_long_mode(t, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_align(t, LV_ALIGN_CENTER, 0, -66);
    s_ed_val = ui_label(s_ed_box, &dial_font_56, DIAL_COLOR_TEXT, "");
    lv_obj_align(s_ed_val, LV_ALIGN_CENTER, 0, -4);
    s_ed_unit = ui_label(s_ed_box, &dial_font_20, DIAL_COLOR_MUTED, "");
    lv_obj_align(s_ed_unit, LV_ALIGN_CENTER, 0, 46);
    lv_obj_t *ok = ui_button(s_ed_box, LV_SYMBOL_OK, DIAL_COLOR_SURFACE, editor_ok_cb);
    lv_obj_align(ok, LV_ALIGN_CENTER, 0, 104);
    editor_show();
}

/* ------------------------------------------------------------ secure actions */

/* Alarm, locks and gates: a sheet with the possible actions; disarm, unlock
 * and open take the Dial PIN (and send it as `code` when HA asks for one). */

typedef struct {
    const char *label;
    const char *service;
    bool pin;
} sec_action_t;

static lv_obj_t *s_sec_box, *s_pin_box, *s_pin_dots, *s_pin_digit, *s_pin_arc, *s_pin_title;
static sec_action_t s_sec_act[4];
static int s_sec_n;
static const sec_action_t *s_sec_pending;
static char s_sec_entity[64], s_sec_domain[24];
static bool s_sec_code;
static char s_pin_buf[8];
static int s_pin_len, s_pin_cur;

static lv_obj_t *overlay(void)
{
    lv_obj_t *scr = lv_obj_get_screen(s_list);
    lv_obj_t *b = lv_obj_create(scr);
    lv_obj_remove_style_all(b);
    lv_obj_set_size(b, DIAL_LCD_W, DIAL_LCD_H);
    lv_obj_set_style_bg_color(b, DIAL_COLOR_BG, 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
    lv_obj_set_scrollable(b, false);
    lv_obj_set_clickable(b, true);
    lv_obj_move_to_index(b, (int32_t)lv_obj_get_child_count(scr) - 2); /* under the back button */
    return b;
}

static void sec_close(void)
{
    if (s_pin_box) lv_obj_delete(s_pin_box);
    if (s_sec_box) lv_obj_delete(s_sec_box);
    s_pin_box = s_sec_box = NULL;
    memset(s_pin_buf, 0, sizeof(s_pin_buf));
}

static void sec_run(const sec_action_t *a, const char *pin)
{
    char data[40] = "";
    if (pin && s_sec_code) snprintf(data, sizeof(data), "{\"code\":\"%s\"}", pin);
    if (ha_call(s_house, s_sec_domain, a->service, s_sec_entity, data) == ESP_OK) {
        dial_haptic_play(DIAL_HAPTIC_SOFT);
        ui_toast(a->label);
    } else {
        ui_toast("Fila cheia, tente de novo");
    }
    sec_close();
}

static void pin_show(void)
{
    char dots[32] = "";
    int total = pin_length();
    for (int i = 0; i < total; i++) strcat(dots, i < s_pin_len ? "\xE2\x80\xA2 " : "\xE2\x80\x93 "); /* • – */
    lv_label_set_text(s_pin_dots, dots);
    char d[4];
    snprintf(d, sizeof(d), "%d", s_pin_cur);
    lv_label_set_text(s_pin_digit, d);
    lv_arc_set_value(s_pin_arc, s_pin_cur);
}

static void pin_digit_cb(lv_event_t *e)
{
    if (s_pin_len >= (int)sizeof(s_pin_buf) - 1) return;
    s_pin_buf[s_pin_len++] = (char)('0' + s_pin_cur);
    s_pin_buf[s_pin_len] = 0;
    dial_haptic_play(DIAL_HAPTIC_CLICK);
    if (s_pin_len < pin_length()) {
        pin_show();
        return;
    }
    pin_result_t r = pin_check(s_pin_buf);
    if (r == PIN_OK) {
        char pin[8];
        memcpy(pin, s_pin_buf, sizeof(pin));
        sec_run(s_sec_pending, pin);
        memset(pin, 0, sizeof(pin));
        return;
    }
    dial_haptic_play(DIAL_HAPTIC_BUZZ);
    memset(s_pin_buf, 0, sizeof(s_pin_buf));
    s_pin_len = 0;
    if (r == PIN_LOCKED) {
        char m[48];
        snprintf(m, sizeof(m), "Bloqueado por %d min", (pin_locked_seconds() + 59) / 60);
        ui_toast(m);
        sec_close();
        return;
    }
    ui_toast("PIN errado");
    pin_show();
}

static void pin_open(const sec_action_t *a)
{
    if (!pin_is_set()) {
        ui_toast("Defina um PIN em dialos.local");
        return;
    }
    int lock = pin_locked_seconds();
    if (lock) {
        char m[48];
        snprintf(m, sizeof(m), "Bloqueado por %d min", (lock + 59) / 60);
        ui_toast(m);
        return;
    }
    s_sec_pending = a;
    s_pin_len = 0;
    s_pin_cur = 0;
    memset(s_pin_buf, 0, sizeof(s_pin_buf));
    s_pin_box = overlay();

    s_pin_arc = lv_arc_create(s_pin_box);
    lv_obj_set_size(s_pin_arc, 330, 330);
    lv_obj_center(s_pin_arc);
    lv_arc_set_rotation(s_pin_arc, 270);
    lv_arc_set_bg_angles(s_pin_arc, 32, 328);
    lv_arc_set_range(s_pin_arc, 0, 9);
    lv_obj_set_clickable(s_pin_arc, false);
    lv_obj_remove_style(s_pin_arc, NULL, LV_PART_KNOB);
    lv_obj_set_style_arc_width(s_pin_arc, 10, LV_PART_MAIN);
    lv_obj_set_style_arc_width(s_pin_arc, 10, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(s_pin_arc, DIAL_COLOR_SURFACE, LV_PART_MAIN);
    lv_obj_set_style_arc_color(s_pin_arc, DIAL_COLOR_BAD, LV_PART_INDICATOR);

    s_pin_title = ui_label(s_pin_box, &dial_font_20, DIAL_COLOR_TEXT, a->label);
    lv_obj_align(s_pin_title, LV_ALIGN_CENTER, 0, -96);
    s_pin_dots = ui_label(s_pin_box, &dial_font_20, DIAL_COLOR_MUTED, "");
    lv_obj_align(s_pin_dots, LV_ALIGN_CENTER, 0, -62);

    /* the digit is the button: turn to choose, tap to enter */
    lv_obj_t *b = lv_button_create(s_pin_box);
    lv_obj_set_size(b, 120, 120);
    lv_obj_align(b, LV_ALIGN_CENTER, 0, 14);
    lv_obj_set_style_radius(b, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(b, DIAL_COLOR_SURFACE, 0);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_add_event_cb(b, pin_digit_cb, LV_EVENT_CLICKED, NULL);
    s_pin_digit = ui_label(b, &dial_font_56, DIAL_COLOR_TEXT, "0");
    lv_obj_center(s_pin_digit);
    lv_obj_t *hint = ui_label(s_pin_box, &dial_font_16, DIAL_COLOR_MUTED, "gire e toque no número");
    lv_obj_align(hint, LV_ALIGN_CENTER, 0, 102);
    pin_show();
}

static void sec_action_cb(lv_event_t *e)
{
    const sec_action_t *a = lv_event_get_user_data(e);
    if (a->pin || s_sec_code) pin_open(a);
    else sec_run(a, NULL);
}

static void sec_add(const char *label, const char *service, bool pin)
{
    if (s_sec_n < 4) s_sec_act[s_sec_n++] = (sec_action_t){label, service, pin};
}

static void sec_open(int i)
{
    const ha_entity_t *e = &s_ent[i];
    char d[24];
    domain_of(e->id, d, sizeof(d));
    s_sec_n = 0;
    s_sec_code = e->needs_code;
    snprintf(s_sec_entity, sizeof(s_sec_entity), "%s", e->id);
    snprintf(s_sec_domain, sizeof(s_sec_domain), "%s", d);
    const char *st = e->state;
    if (is(d, "alarm_control_panel")) {
        if (is(st, "disarmed")) {
            uint32_t f = e->features ? e->features : 3;
            if (f & 1) sec_add("Armar em casa", "alarm_arm_home", false);
            if (f & 2) sec_add("Armar fora", "alarm_arm_away", false);
            if (f & 4) sec_add("Armar noite", "alarm_arm_night", false);
        } else {
            sec_add("Desarmar", "alarm_disarm", true);
        }
    } else if (is(d, "lock")) {
        if (is(st, "locked") || is(st, "locking")) {
            sec_add("Destrancar", "unlock", true);
            if (e->features & 1) sec_add("Abrir a porta", "open", true);
        } else {
            sec_add("Trancar", "lock", false);
        }
    } else {
        if (is(st, "opening") || is(st, "closing")) sec_add("Parar", "stop_cover", false);
        if (!is(st, "open")) sec_add("Abrir", "open_cover", true);
        if (!is(st, "closed")) sec_add("Fechar", "close_cover", false);
    }
    if (!s_sec_n) return;

    s_sec_box = overlay();
    lv_obj_t *col = lv_obj_create(s_sec_box);
    lv_obj_remove_style_all(col);
    lv_obj_set_size(col, 260, 280);
    lv_obj_align(col, LV_ALIGN_CENTER, 0, 24);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(col, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(col, 10, 0);
    lv_obj_t *ic = ui_label(col, &dial_font_20, lv_color_hex(s_color), icon_for(e, d));
    (void)ic;
    lv_obj_t *nm = ui_label(col, &dial_font_20, DIAL_COLOR_TEXT, e->name);
    lv_obj_set_width(nm, 240);
    lv_label_set_long_mode(nm, LV_LABEL_LONG_MODE_DOTS);
    char v[40];
    fmt_value(e, d, v, sizeof(v));
    ui_label(col, &dial_font_16, DIAL_COLOR_MUTED, v);
    for (int k = 0; k < s_sec_n; k++) {
        char t[48];
        snprintf(t, sizeof(t), "%s%s", s_sec_act[k].pin || s_sec_code ? DIAL_SYM_LOCK "  " : "", s_sec_act[k].label);
        lv_obj_t *b = ui_button(col, t, s_sec_act[k].pin ? lv_color_hex(0x7F1D1D) : DIAL_COLOR_SURFACE, NULL);
        lv_obj_set_width(b, 220);
        lv_obj_add_event_cb(b, sec_action_cb, LV_EVENT_CLICKED, &s_sec_act[k]);
    }
}

/* ------------------------------------------------------------ rows */

static void focus_row(int i, bool scroll)
{
    if (!s_n_rows) return;
    if (i < 0) i = 0;
    if (i >= s_n_rows) i = s_n_rows - 1;
    if (s_focus >= 0 && s_focus < s_n_rows) lv_obj_set_style_outline_width(s_rows[s_focus], 0, 0);
    s_focus = i;
    lv_obj_set_style_outline_width(s_rows[i], 2, 0);
    if (scroll) {
        /* keep the focused row in the middle of the round screen */
        int32_t target = lv_obj_get_y(s_rows[i]) + lv_obj_get_height(s_rows[i]) / 2 - lv_obj_get_height(s_list) / 2;
        lv_obj_scroll_by_bounded(s_list, 0, lv_obj_get_scroll_y(s_list) - target, LV_ANIM_ON);
    }
}

static void act(int i)
{
    const ha_entity_t *e = &s_ent[i];
    char d[24];
    domain_of(e->id, d, sizeof(d));
    if (is(e->state, "unavailable")) {
        ui_toast("Indisponível no HA");
        return;
    }
    if (is_secure(e, d)) {
        dial_haptic_play(DIAL_HAPTIC_CLICK);
        sec_open(i);
        return;
    }
    const char *svc = NULL;
    if (is(d, "light") || is(d, "switch") || is(d, "fan") || is(d, "input_boolean") || is(d, "automation") ||
        is(d, "humidifier") || is(d, "cover") || is(d, "siren")) {
        svc = "toggle";
    } else if (is(d, "scene") || is(d, "script")) {
        svc = "turn_on";
    } else if (is(d, "button") || is(d, "input_button")) {
        svc = "press";
    } else if (is(d, "media_player")) {
        svc = "media_play_pause";
    } else if (is(d, "climate")) {
        editor_open(i);
        return;
    }
    if (!svc) {
        dial_haptic_play(DIAL_HAPTIC_SOFT);
        return;
    }
    dial_haptic_play(DIAL_HAPTIC_CLICK);
    if (ha_call(s_house, d, svc, e->id, "") != ESP_OK) ui_toast("Fila cheia, tente de novo");
}

static void row_click_cb(lv_event_t *ev)
{
    int i = (int)(intptr_t)lv_event_get_user_data(ev);
    focus_row(i, false);
    act(i);
}

static void row_long_cb(lv_event_t *ev)
{
    int i = (int)(intptr_t)lv_event_get_user_data(ev);
    focus_row(i, false);
    char d[24];
    float v;
    domain_of(s_ent[i].id, d, sizeof(d));
    if (edit_kind(&s_ent[i], d, &v)) {
        dial_haptic_play(DIAL_HAPTIC_CLICK);
        editor_open(i);
    }
    lv_indev_wait_release(lv_indev_active()); /* no click after the long press */
}

static void update_row(int i)
{
    const ha_entity_t *e = &s_ent[i];
    char d[24], v[40];
    domain_of(e->id, d, sizeof(d));
    fmt_value(e, d, v, sizeof(v));
    bool on = is_active(e);
    bool alert = is(e->state, "triggered") || (is(d, "binary_sensor") && on &&
                 (is(e->dclass, "smoke") || is(e->dclass, "gas") || is(e->dclass, "moisture") || is(e->dclass, "problem")));
    lv_color_t c = alert ? DIAL_COLOR_BAD : on ? lv_color_hex(s_color) : DIAL_COLOR_MUTED;
    lv_label_set_text(s_icons[i], icon_for(e, d));
    lv_obj_set_style_text_color(s_icons[i], c, 0);
    lv_label_set_text(s_vals[i], v);
    lv_obj_set_style_text_color(s_vals[i], alert ? DIAL_COLOR_BAD : on ? DIAL_COLOR_TEXT : DIAL_COLOR_MUTED, 0);
    lv_obj_t *name = lv_obj_get_child(s_rows[i], 1);
    lv_label_set_text(name, e->name);
}

static lv_obj_t *make_row(int i)
{
    lv_obj_t *b = lv_button_create(s_list);
    lv_obj_set_size(b, 252, 60);
    lv_obj_set_style_bg_color(b, DIAL_COLOR_SURFACE, 0);
    lv_obj_set_style_radius(b, 29, 0);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_set_style_outline_color(b, lv_color_hex(s_color), 0);
    lv_obj_set_style_outline_width(b, 0, 0);
    lv_obj_set_style_outline_pad(b, 0, 0);
    lv_obj_set_style_pad_hor(b, 16, 0);
    lv_obj_set_style_pad_ver(b, 8, 0);
    lv_obj_add_event_cb(b, row_click_cb, LV_EVENT_SHORT_CLICKED, (void *)(intptr_t)i);
    lv_obj_add_event_cb(b, row_long_cb, LV_EVENT_LONG_PRESSED, (void *)(intptr_t)i);

    s_icons[i] = ui_label(b, &dial_font_20, DIAL_COLOR_MUTED, "");
    lv_obj_set_width(s_icons[i], 26);
    lv_obj_align(s_icons[i], LV_ALIGN_LEFT_MID, 0, 0);
    lv_obj_t *name = ui_label(b, &dial_font_16, DIAL_COLOR_TEXT, "");
    lv_obj_set_style_text_align(name, LV_TEXT_ALIGN_LEFT, 0);
    lv_obj_set_width(name, 196);
    lv_label_set_long_mode(name, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_align(name, LV_ALIGN_TOP_LEFT, 34, 0);
    s_vals[i] = ui_label(b, &dial_font_16, DIAL_COLOR_MUTED, "");
    lv_obj_set_style_text_align(s_vals[i], LV_TEXT_ALIGN_LEFT, 0);
    lv_obj_set_width(s_vals[i], 196);
    lv_label_set_long_mode(s_vals[i], LV_LABEL_LONG_MODE_DOTS);
    lv_obj_align(s_vals[i], LV_ALIGN_BOTTOM_LEFT, 34, 0);
    return b;
}

static void rebuild_rows(void)
{
    for (int i = 0; i < s_n_rows; i++) lv_obj_delete(s_rows[i]);
    lv_obj_t *pad = lv_obj_get_child(s_list, -1);
    s_n_rows = s_n_ent;
    for (int i = 0; i < s_n_rows; i++) {
        s_rows[i] = make_row(i);
        lv_obj_move_to_index(s_rows[i], (int32_t)lv_obj_get_index(pad));
    }
    s_focus = -1;
    if (s_n_rows) focus_row(0, false);
}

static void refresh(bool force)
{
    uint32_t g = ha_generation(s_house);
    if (!force && g == s_gen) return;
    s_gen = g;

    char msg[64];
    ha_conn_t c = ha_status(s_house, msg, sizeof(msg));
    lv_label_set_text(s_status, msg);
    lv_obj_set_style_bg_color(s_dot, c == HA_ONLINE       ? DIAL_COLOR_OK
                                     : c == HA_CONNECTING || c == HA_WAIT_WIFI ? DIAL_COLOR_WARN
                                     : c == HA_UNCONFIGURED ? DIAL_COLOR_MUTED
                                                            : DIAL_COLOR_BAD, 0);

    EXT_RAM_BSS_ATTR static ha_entity_t prev[HA_MAX_ENT];
    int pn = s_n_ent;
    memcpy(prev, s_ent, sizeof(prev));
    s_n_ent = ha_entities(s_house, s_ent, HA_MAX_ENT);
    int k = 0; /* only the panel's own; app packages may subscribe more */
    for (int i = 0; i < s_n_ent; i++) {
        if (s_ent[i].in_panel) s_ent[k++] = s_ent[i];
    }
    s_n_ent = k;
    bool same = pn == s_n_ent && s_n_rows == s_n_ent;
    for (int i = 0; same && i < s_n_ent; i++) same = !strcmp(prev[i].id, s_ent[i].id);
    if (!same) rebuild_rows();
    bool changed = false;
    for (int i = 0; i < s_n_rows; i++) {
        if (!same || force || memcmp(&prev[i], &s_ent[i], sizeof(s_ent[i]))) {
            update_row(i);
            changed |= same && !force; /* a state change shown, not a rebuild */
        }
    }
    if (changed) dial_ui_mark_event(ha_event_us(s_house));

    char err[64];
    if (ha_take_error(s_house, err, sizeof(err))) {
        dial_haptic_play(DIAL_HAPTIC_BUZZ);
        ui_toast(err);
    }
}

static void timer_cb(lv_timer_t *t)
{
    refresh(false);
    if (s_ed_dirty_us && esp_timer_get_time() - s_ed_dirty_us > 400000) editor_send();
}

/* ------------------------------------------------------------ app */

static void on_knob(int steps)
{
    if (s_pin_box) {
        s_pin_cur = ((s_pin_cur + steps) % 10 + 10) % 10;
        dial_haptic_play(DIAL_HAPTIC_TICK);
        pin_show();
        return;
    }
    if (s_sec_box) return;
    if (s_ed_box) {
        editor_set(s_ed_v + steps * s_ed_kind->step);
        return;
    }
    if (!s_n_rows) return;
    int f = s_focus + steps;
    if (f < 0) f = 0;
    if (f >= s_n_rows) f = s_n_rows - 1;
    if (f != s_focus) {
        dial_haptic_play(DIAL_HAPTIC_TICK);
        focus_row(f, true);
    }
}

static bool on_back(void)
{
    if (s_pin_box) {
        if (s_pin_len) {
            s_pin_buf[--s_pin_len] = 0; /* back = erase a digit */
            pin_show();
        } else {
            lv_obj_delete(s_pin_box);
            s_pin_box = NULL;
            if (!s_sec_box) sec_close();
        }
        return true;
    }
    if (s_sec_box) {
        sec_close();
        return true;
    }
    if (!s_ed_box) return false;
    editor_close();
    return true;
}

static void on_close(void)
{
    sec_close();
    editor_close();
    if (s_timer) lv_timer_delete(s_timer);
    s_timer = NULL;
}

static void open_house(lv_obj_t *scr, int house, uint32_t color)
{
    s_house = house;
    s_color = color;
    s_n_rows = s_n_ent = 0;
    s_focus = -1;
    s_ed_box = NULL;
    s_ed_kind = NULL;
    s_ed_dirty_us = 0;
    s_sec_box = s_pin_box = NULL;
    memset(s_ent, 0, sizeof(s_ent));

    s_list = lv_obj_create(scr);
    lv_obj_remove_style_all(s_list);
    lv_obj_set_size(s_list, 270, 290);
    lv_obj_align(s_list, LV_ALIGN_CENTER, 0, 30);
    lv_obj_set_flex_flow(s_list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(s_list, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(s_list, 8, 0);
    lv_obj_set_style_pad_ver(s_list, 10, 0);
    lv_obj_set_scrollbar_mode(s_list, LV_SCROLLBAR_MODE_OFF);
    lv_obj_set_scroll_dir(s_list, LV_DIR_VER);

    ui_label(s_list, &dial_font_28, DIAL_COLOR_TEXT, house ? "São Paulo" : "Araruama");
    lv_obj_t *st = lv_obj_create(s_list);
    lv_obj_remove_style_all(st);
    lv_obj_set_size(st, 250, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(st, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(st, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(st, 8, 0);
    lv_obj_set_clickable(st, false);
    s_dot = lv_obj_create(st);
    lv_obj_remove_style_all(s_dot);
    lv_obj_set_size(s_dot, 10, 10);
    lv_obj_set_style_radius(s_dot, 5, 0);
    lv_obj_set_style_bg_opa(s_dot, LV_OPA_COVER, 0);
    s_status = ui_label(st, &dial_font_16, DIAL_COLOR_MUTED, "");
    lv_obj_set_style_max_width(s_status, 220, 0);
    lv_label_set_long_mode(s_status, LV_LABEL_LONG_MODE_WRAP);

    lv_obj_t *pad = lv_obj_create(s_list); /* room to scroll the last row above the bezel */
    lv_obj_remove_style_all(pad);
    lv_obj_set_size(pad, 10, 110);

    s_gen = ha_generation(house) - 1;
    refresh(true);
    s_timer = lv_timer_create(timer_cb, 100, NULL);
    ha_refresh(house); /* picks up entities labelled in HA since the last time */
}

static void open_ara(lv_obj_t *scr)
{
    open_house(scr, 0, 0xF59E0B);
}

static void open_sp(lv_obj_t *scr)
{
    open_house(scr, 1, 0x14B8A6);
}

const dial_app_t app_casa_araruama = {.name = "Casa Araruama", .subtitle = "Home Assistant", .icon = DIAL_ICON_HOME,
                                      .color = 0xF59E0B, .open = open_ara, .on_knob = on_knob,
                                      .close = on_close, .back = on_back};
const dial_app_t app_casa_sp = {.name = "Casa São Paulo", .subtitle = "Home Assistant", .icon = DIAL_ICON_HOME,
                                .color = 0x14B8A6, .open = open_sp, .on_knob = on_knob, .close = on_close,
                                .back = on_back};
