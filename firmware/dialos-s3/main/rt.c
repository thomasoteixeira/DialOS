/*
 * Declarative runtime v0 (see rt.h).
 *
 * A package screen is a list of rows, drawn like the Casa panel: the knob
 * moves the focus, a tap acts, back returns to the previous screen.
 *
 *   {"type":"text",   "text":"Piscina"}
 *   {"type":"status", "label":"Água", "bind":"ha:sensor.piscina_temp.state", "unit":"°C", "round":1,
 *                     "map":{"on":"ligada"}}
 *   {"type":"toggle", "label":"Bomba", "entity":"switch.bomba"}
 *   {"type":"button", "label":"Filtrar 2 h", "icon":"play",
 *                     "on_tap":{"action":"ha.call","service":"script.turn_on","entity":"script.filtrar"}}
 *   {"type":"button", "label":"Luzes", "on_tap":{"goto":"luzes"}}
 *   {"type":"dial",   "label":"Brilho", "entity":"light.sala", "min":0, "max":100, "step":5, "unit":"%",
 *                     "service":"light.turn_on", "field":"brightness_pct"}
 *
 * Every Home Assistant call is checked against the package's permissions
 * ("ha.call:light.*"). Alarm, locks and gates are never driven from a
 * package: those stay in the Casa app, behind the PIN.
 */
#include "rt.h"

#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_timer.h"
#include "ha.h"
#include "ui.h"

#define STACK_MAX 6

typedef struct {
    const cJSON *it;
} rt_row_t;

static const dpk_t *s_p;
static const char *s_stack[STACK_MAX];
static int s_depth;
static lv_obj_t *s_scr, *s_view;
static rt_row_t s_rows[RT_MAX_ITEMS];
static int s_n_rows;
static ui_ring_menu_t s_menu; /* every row is a card (docs/13) */
static ui_ring_item_t s_items[RT_MAX_ITEMS];
static char s_title[48];
static uint32_t s_gen;
static lv_timer_t *s_timer;
static int64_t s_ev_seen;

/* ring editor */
static lv_obj_t *s_ed_box, *s_ed_arc, *s_ed_val;
static const cJSON *s_ed_it;
static float s_ed_v, s_ed_min, s_ed_max, s_ed_step;
static int64_t s_ed_dirty_us;

/* ------------------------------------------------------------ package helpers */

static const char *str(const cJSON *o, const char *k)
{
    const cJSON *v = cJSON_GetObjectItem(o, k);
    return cJSON_IsString(v) ? v->valuestring : NULL;
}

static float numf(const cJSON *o, const char *k, float dflt)
{
    const cJSON *v = cJSON_GetObjectItem(o, k);
    return cJSON_IsNumber(v) ? (float)v->valuedouble : dflt;
}

static bool is(const char *a, const char *b)
{
    return a && b && !strcmp(a, b);
}

bool rt_widget_known(const char *t)
{
    return is(t, "text") || is(t, "status") || is(t, "toggle") || is(t, "button") || is(t, "dial");
}

const char *rt_icon_big(const char *n)
{
    static const char *const map[][2] = {
        {"home", DIAL_ICON_HOME},   {"probe", DIAL_ICON_PROBE},       {"settings", DIAL_ICON_SETTINGS},
        {"chip", DIAL_ICON_CHIP},   {"link", DIAL_ICON_LINK},         {"chart", DIAL_ICON_CHART},
        {"download", DIAL_ICON_DOWNLOAD}, {"sync", DIAL_ICON_SYNC},   {"wifi", DIAL_ICON_WIFI},
        {"power", DIAL_ICON_POWER}, {"info", DIAL_ICON_INFO},         {"thermo", DIAL_ICON_THERMO},
        {"ok", DIAL_ICON_OK},       {"warn", DIAL_ICON_WARN},
    };
    for (size_t i = 0; n && i < sizeof(map) / sizeof(map[0]); i++) {
        if (is(n, map[i][0])) return map[i][1];
    }
    return DIAL_ICON_HOME;
}

static const char *icon_small(const char *n)
{
    static const char *const map[][2] = {
        {"bulb", DIAL_SYM_BULB},    {"light", DIAL_SYM_BULB},     {"thermo", DIAL_SYM_THERMO},
        {"lock", DIAL_SYM_LOCK},    {"shield", DIAL_SYM_SHIELD},  {"plug", DIAL_SYM_PLUG},
        {"door", DIAL_SYM_DOOR},    {"scene", DIAL_SYM_MAGIC},    {"magic", DIAL_SYM_MAGIC},
        {"play", LV_SYMBOL_PLAY},   {"pause", LV_SYMBOL_PAUSE},   {"stop", LV_SYMBOL_STOP},
        {"audio", LV_SYMBOL_AUDIO}, {"fan", LV_SYMBOL_REFRESH},   {"refresh", LV_SYMBOL_REFRESH},
        {"ok", LV_SYMBOL_OK},       {"eye", LV_SYMBOL_EYE_OPEN},  {"list", LV_SYMBOL_LIST},
        {"home", LV_SYMBOL_HOME},   {"power", LV_SYMBOL_POWER},   {"wifi", LV_SYMBOL_WIFI},
        {"bell", LV_SYMBOL_BELL},   {"charge", LV_SYMBOL_CHARGE}, {"settings", LV_SYMBOL_SETTINGS},
        {"battery", LV_SYMBOL_BATTERY_2}, {"up", LV_SYMBOL_UP},   {"down", LV_SYMBOL_DOWN},
        {"next", LV_SYMBOL_RIGHT},  {"warn", LV_SYMBOL_WARNING},  {"image", LV_SYMBOL_IMAGE},
    };
    for (size_t i = 0; n && i < sizeof(map) / sizeof(map[0]); i++) {
        if (is(n, map[i][0])) return map[i][1];
    }
    return NULL;
}

static void domain_of(const char *id, char *d, size_t n)
{
    const char *dot = strchr(id, '.');
    size_t l = dot ? (size_t)(dot - id) : strlen(id);
    if (l >= n) l = n - 1;
    memcpy(d, id, l);
    d[l] = 0;
}

/* "ha:sensor.x.state" / "ha:climate.y.attr.temperature" -> entity + attr ("" = state) */
static bool parse_bind(const char *b, char *ent, size_t el, char *attr, size_t al)
{
    if (!b || strncmp(b, "ha:", 3)) return false;
    b += 3;
    const char *a = strstr(b, ".attr.");
    const char *st = strstr(b, ".state");
    size_t l = a ? (size_t)(a - b) : st ? (size_t)(st - b) : strlen(b);
    if (!l || l >= el) return false;
    memcpy(ent, b, l);
    ent[l] = 0;
    snprintf(attr, al, "%s", a ? a + 6 : "");
    return true;
}

/* The entity an item is about (for reading its state). */
static bool item_entity(const cJSON *it, char *ent, size_t el, char *attr, size_t al)
{
    const char *e = str(it, "entity");
    attr[0] = 0;
    if (e) {
        snprintf(ent, el, "%s", e);
        return true;
    }
    if (parse_bind(str(it, "bind"), ent, el, attr, al)) return true;
    const cJSON *tap = cJSON_GetObjectItem(it, "on_tap");
    if ((e = str(tap, "entity"))) {
        snprintf(ent, el, "%s", e);
        return true;
    }
    return false;
}

static void add_unique(char (*out)[64], int *n, int max, const char *id)
{
    if (!id || !*id || strlen(id) >= 64 || *n >= max) return;
    for (int i = 0; i < *n; i++) {
        if (!strcmp(out[i], id)) return;
    }
    strcpy(out[(*n)++], id);
}

int rt_collect_entities(const dpk_t *p, char (*out)[64], int max)
{
    int n = 0;
    const cJSON *sc, *it;
    cJSON_ArrayForEach(sc, cJSON_GetObjectItem(p->root, "screens"))
    {
        cJSON_ArrayForEach(it, cJSON_GetObjectItem(sc, "items"))
        {
            char ent[64], attr[32];
            add_unique(out, &n, max, str(it, "entity"));
            if (parse_bind(str(it, "bind"), ent, sizeof(ent), attr, sizeof(attr))) add_unique(out, &n, max, ent);
            add_unique(out, &n, max, str(cJSON_GetObjectItem(it, "on_tap"), "entity"));
        }
    }
    return n;
}

/* ------------------------------------------------------------ values */

static bool attr_value(const ha_entity_t *e, const char *attr, float *v)
{
    if (is(attr, "temperature")) {
        *v = e->n2;
        return e->has_n2;
    }
    if (is(attr, "brightness") || is(attr, "current_position") || is(attr, "percentage") ||
        is(attr, "current_temperature") || is(attr, "volume_level")) {
        *v = e->n1;
        return e->has_n1;
    }
    return false;
}

static const char *state_word(const char *s)
{
    static const char *const map[][2] = {
        {"on", "ligado"},       {"off", "desligado"}, {"unavailable", "indisponível"}, {"unknown", "—"},
        {"open", "aberto"},     {"closed", "fechado"}, {"opening", "abrindo"},        {"closing", "fechando"},
        {"playing", "tocando"}, {"paused", "pausado"}, {"idle", "parado"},            {"home", "em casa"},
        {"not_home", "fora"},   {"heat", "aquecer"},   {"cool", "resfriar"},          {"", "…"},
    };
    for (size_t i = 0; i < sizeof(map) / sizeof(map[0]); i++) {
        if (is(s, map[i][0])) return map[i][1];
    }
    return s;
}

/* Text for the value line of a row; *on says whether to light it up. */
static void item_value(const cJSON *it, char *out, size_t n, bool *on)
{
    const char *t = str(it, "type");
    char ent[64], attr[32];
    out[0] = 0;
    *on = false;
    if (is(t, "button")) {
        const cJSON *tap = cJSON_GetObjectItem(it, "on_tap");
        if (str(tap, "goto")) snprintf(out, n, LV_SYMBOL_RIGHT);
        else snprintf(out, n, "%s", str(it, "hint") ? str(it, "hint") : "tocar");
        if (!str(tap, "entity")) return;
    }
    if (!item_entity(it, ent, sizeof(ent), attr, sizeof(attr))) return;
    ha_entity_t e;
    if (ha_entity_get(s_p->house, ent, &e) < 0 || !e.state[0]) {
        snprintf(out, n, "…");
        return;
    }
    *on = is(e.state, "on") || is(e.state, "open") || is(e.state, "playing") || is(e.state, "heat") ||
          is(e.state, "cool") || is(e.state, "home");
    if (is(t, "button")) return; /* keeps its hint, only lights up */
    const cJSON *map = cJSON_GetObjectItem(it, "map");
    const char *unit = str(it, "unit");
    if (is(t, "dial")) {
        float v;
        const char *da = str(it, "attr");
        bool have = attr_value(&e, da ? da : "brightness", &v);
        if (!have) have = (v = strtof(e.state, NULL)) != 0 || is(e.state, "0");
        if (have && !is(e.state, "off")) snprintf(out, n, "%g%s", roundf(v / numf(it, "step", 1)) * numf(it, "step", 1), unit ? unit : "");
        else snprintf(out, n, "%s", state_word(e.state));
        return;
    }
    if (attr[0]) {
        float v;
        if (!attr_value(&e, attr, &v)) {
            snprintf(out, n, "—");
            return;
        }
        snprintf(out, n, "%.*f%s%s", (int)numf(it, "round", 0), v, unit ? " " : "", unit ? unit : "");
        return;
    }
    const char *m = str(map, e.state);
    if (m) {
        snprintf(out, n, "%s", m);
        return;
    }
    char *end;
    float v = strtof(e.state, &end);
    if (end != e.state && !*end) {
        const char *u = unit ? unit : e.unit;
        snprintf(out, n, "%.*f%s%s", (int)numf(it, "round", 1), v, u[0] ? " " : "", u);
        return;
    }
    snprintf(out, n, "%s", state_word(e.state));
}

/* ------------------------------------------------------------ actions */

static bool allowed(const char *entity)
{
    char d[24];
    domain_of(entity, d, sizeof(d));
    ha_entity_t e;
    bool secure = is(d, "alarm_control_panel") || is(d, "lock");
    if (is(d, "cover") && ha_entity_get(s_p->house, entity, &e) >= 0)
        secure = is(e.dclass, "garage") || is(e.dclass, "gate") || is(e.dclass, "door");
    if (secure) {
        ui_toast("Use o app Casa (pede PIN)");
        return false;
    }
    if (!apps_allowed(s_p, "ha.call", entity)) {
        ui_toast("Sem permissão no pacote");
        return false;
    }
    return true;
}

static void call(const char *service, const char *entity, const char *data)
{
    char dom[24], svc[32];
    const char *dot = service ? strchr(service, '.') : NULL;
    if (!dot || dot - service >= (int)sizeof(dom)) {
        ui_toast("Serviço inválido");
        return;
    }
    memcpy(dom, service, dot - service);
    dom[dot - service] = 0;
    snprintf(svc, sizeof(svc), "%s", dot + 1);
    if (!allowed(entity)) return;
    esp_err_t r = ha_call(s_p->house, dom, svc, entity, data);
    if (r == ESP_ERR_INVALID_ARG) ui_toast("Ação inválida no pacote");
    else if (r != ESP_OK) ui_toast("Fila cheia, tente de novo");
    else dial_haptic_play(DIAL_HAPTIC_CLICK);
}

static void show_screen(const char *id);

static void run_tap(const cJSON *tap)
{
    const char *go = str(tap, "goto");
    if (go) {
        if (s_depth >= STACK_MAX) return;
        dial_haptic_play(DIAL_HAPTIC_CLICK);
        s_stack[s_depth++] = go;
        show_screen(go);
        return;
    }
    const char *a = str(tap, "action"), *ent = str(tap, "entity");
    if (!ent) return;
    if (is(a, "ha.toggle")) {
        char d[24], svc[40];
        domain_of(ent, d, sizeof(d));
        snprintf(svc, sizeof(svc), "%s.%s", d,
                 is(d, "scene") || is(d, "script") ? "turn_on" : is(d, "button") || is(d, "input_button") ? "press" : "toggle");
        call(svc, ent, "");
    } else if (is(a, "ha.call")) {
        char *data = NULL;
        const cJSON *dj = cJSON_GetObjectItem(tap, "data");
        if (cJSON_IsObject(dj)) data = cJSON_PrintUnformatted(dj);
        call(str(tap, "service"), ent, data ? data : "");
        cJSON_free(data);
    }
}

/* ------------------------------------------------------------ ring editor (dial widget) */

static void editor_show(void)
{
    lv_arc_set_value(s_ed_arc, (int32_t)lroundf((s_ed_v - s_ed_min) / s_ed_step));
    char b[16];
    if (s_ed_step < 1) snprintf(b, sizeof(b), "%.1f", s_ed_v);
    else snprintf(b, sizeof(b), "%d", (int)lroundf(s_ed_v));
    lv_label_set_text(s_ed_val, b);
}

static void editor_send(void)
{
    if (!s_ed_dirty_us || !s_ed_it) return;
    s_ed_dirty_us = 0;
    const char *field = str(s_ed_it, "field"), *svc = str(s_ed_it, "service"), *ent = str(s_ed_it, "entity");
    char data[64] = "";
    if (field && strlen(field) < 32) {
        for (const char *c = field; *c; c++) {
            if (*c == '"' || *c == '\\') return;
        }
        snprintf(data, sizeof(data), "{\"%s\":%g}", field, s_ed_v * numf(s_ed_it, "scale", 1));
    }
    call(svc, ent, data);
}

static void editor_close(void)
{
    if (!s_ed_box) return;
    editor_send();
    lv_obj_delete(s_ed_box);
    s_ed_box = NULL;
    s_ed_it = NULL;
}

static void editor_set(float v)
{
    if (v < s_ed_min) v = s_ed_min;
    if (v > s_ed_max) v = s_ed_max;
    if (v == s_ed_v) return;
    s_ed_v = v;
    s_ed_dirty_us = esp_timer_get_time();
    dial_haptic_play(DIAL_HAPTIC_TICK);
    editor_show();
}

static void editor_arc_cb(lv_event_t *e)
{
    editor_set(s_ed_min + lv_arc_get_value(s_ed_arc) * s_ed_step);
}

static void editor_ok_cb(lv_event_t *e)
{
    editor_close();
}

static void editor_open(const cJSON *it)
{
    const char *ent = str(it, "entity");
    if (!ent || !str(it, "service")) return;
    if (!allowed(ent)) return;
    s_ed_it = it;
    s_ed_min = numf(it, "min", 0);
    s_ed_max = numf(it, "max", 100);
    s_ed_step = numf(it, "step", 1);
    if (s_ed_step <= 0) s_ed_step = 1;
    if (s_ed_max <= s_ed_min) s_ed_max = s_ed_min + s_ed_step;
    s_ed_v = s_ed_min;
    ha_entity_t e;
    const char *attr = str(it, "attr");
    if (ha_entity_get(s_p->house, ent, &e) >= 0) {
        float v;
        if (attr_value(&e, attr ? attr : "brightness", &v) || attr_value(&e, "temperature", &v)) s_ed_v = v;
        else if ((v = strtof(e.state, NULL)) != 0) s_ed_v = v;
    }
    if (s_ed_v < s_ed_min) s_ed_v = s_ed_min;
    if (s_ed_v > s_ed_max) s_ed_v = s_ed_max;
    s_ed_dirty_us = 0;

    s_ed_box = lv_obj_create(s_scr);
    lv_obj_remove_style_all(s_ed_box);
    lv_obj_set_size(s_ed_box, DIAL_LCD_W, DIAL_LCD_H);
    lv_obj_set_style_bg_color(s_ed_box, DIAL_COLOR_BG, 0);
    lv_obj_set_style_bg_opa(s_ed_box, LV_OPA_COVER, 0);
    lv_obj_set_scrollable(s_ed_box, false);
    lv_obj_set_clickable(s_ed_box, true);
    lv_obj_move_to_index(s_ed_box, (int32_t)lv_obj_get_child_count(s_scr) - 2); /* under the back button */

    s_ed_arc = lv_arc_create(s_ed_box);
    lv_obj_set_size(s_ed_arc, 330, 330);
    lv_obj_center(s_ed_arc);
    lv_arc_set_rotation(s_ed_arc, 270);
    lv_arc_set_bg_angles(s_ed_arc, 32, 328);
    lv_arc_set_range(s_ed_arc, 0, (int32_t)lroundf((s_ed_max - s_ed_min) / s_ed_step));
    lv_obj_set_style_arc_width(s_ed_arc, 16, LV_PART_MAIN);
    lv_obj_set_style_arc_width(s_ed_arc, 16, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(s_ed_arc, DIAL_COLOR_SURFACE, LV_PART_MAIN);
    lv_obj_set_style_arc_color(s_ed_arc, lv_color_hex(s_p->app.color), LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(s_ed_arc, DIAL_COLOR_TEXT, LV_PART_KNOB);
    lv_obj_set_style_pad_all(s_ed_arc, 2, LV_PART_KNOB);
    lv_obj_add_event_cb(s_ed_arc, editor_arc_cb, LV_EVENT_VALUE_CHANGED, NULL);

    lv_obj_t *t = ui_label(s_ed_box, &dial_font_20, DIAL_COLOR_MUTED, str(it, "label"));
    lv_obj_set_width(t, 220);
    lv_label_set_long_mode(t, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_align(t, LV_ALIGN_CENTER, 0, -66);
    s_ed_val = ui_label(s_ed_box, &dial_font_56, DIAL_COLOR_TEXT, "");
    lv_obj_align(s_ed_val, LV_ALIGN_CENTER, 0, -4);
    lv_obj_t *u = ui_label(s_ed_box, &dial_font_20, DIAL_COLOR_MUTED, str(it, "unit"));
    lv_obj_align(u, LV_ALIGN_CENTER, 0, 46);
    lv_obj_t *ok = ui_button(s_ed_box, LV_SYMBOL_OK, DIAL_COLOR_SURFACE, editor_ok_cb);
    lv_obj_align(ok, LV_ALIGN_CENTER, 0, 104);
    dial_haptic_play(DIAL_HAPTIC_CLICK);
    editor_show();
}

/* ------------------------------------------------------------ rows */

static void act(int i)
{
    const cJSON *it = s_rows[i].it;
    const char *t = str(it, "type");
    if (is(t, "toggle")) {
        cJSON *tap = cJSON_CreateObject();
        cJSON_AddStringToObject(tap, "action", "ha.toggle");
        cJSON_AddStringToObject(tap, "entity", str(it, "entity") ? str(it, "entity") : "");
        run_tap(tap);
        cJSON_Delete(tap);
    } else if (is(t, "button")) {
        run_tap(cJSON_GetObjectItem(it, "on_tap"));
    } else if (is(t, "dial")) {
        editor_open(it);
    } else if (cJSON_GetObjectItem(it, "on_tap")) {
        run_tap(cJSON_GetObjectItem(it, "on_tap"));
    } else {
        dial_haptic_play(DIAL_HAPTIC_SOFT);
    }
}

/* The focused card's value under its name; the card's colour follows on/off. */
static void update_rows(void)
{
    if (!s_menu.root) return;
    for (int i = 0; i < s_n_rows; i++) {
        char v[48];
        bool on;
        if (is(str(s_rows[i].it, "type"), "text")) continue;
        item_value(s_rows[i].it, v, sizeof(v), &on);
        ui_ring_menu_set_color(&s_menu, i, on ? s_p->app.color : 0x3A4352);
        if (i == s_menu.focus) ui_ring_menu_sub(&s_menu, v, on ? DIAL_COLOR_TEXT : DIAL_COLOR_MUTED);
    }
    if (s_n_rows && is(str(s_rows[s_menu.focus].it, "type"), "text"))
        ui_ring_menu_sub(&s_menu, str(s_rows[s_menu.focus].it, "text"), DIAL_COLOR_MUTED);
}

static const char *default_icon(const cJSON *it)
{
    char ent[64], attr[32], d[24];
    if (is(str(it, "type"), "button") && str(cJSON_GetObjectItem(it, "on_tap"), "goto")) return LV_SYMBOL_LIST;
    if (!item_entity(it, ent, sizeof(ent), attr, sizeof(attr))) return LV_SYMBOL_PLAY;
    domain_of(ent, d, sizeof(d));
    if (is(d, "light")) return DIAL_SYM_BULB;
    if (is(d, "switch") || is(d, "input_boolean")) return DIAL_SYM_PLUG;
    if (is(d, "climate") || is(d, "water_heater") || is(attr, "temperature") || is(attr, "current_temperature") ||
        is(str(it, "unit"), "°C"))
        return DIAL_SYM_THERMO;
    if (is(d, "cover")) return DIAL_SYM_DOOR;
    if (is(d, "scene")) return DIAL_SYM_MAGIC;
    if (is(d, "media_player")) return LV_SYMBOL_AUDIO;
    if (is(d, "fan")) return LV_SYMBOL_REFRESH;
    if (is(d, "binary_sensor")) return LV_SYMBOL_EYE_OPEN;
    if (is(d, "script") || is(d, "button") || is(d, "input_button")) return LV_SYMBOL_PLAY;
    return LV_SYMBOL_LIST;
}

static void make_row(int i, const cJSON *it)
{
    s_rows[i].it = it;
    if (is(str(it, "type"), "text")) { /* a note: a card that only shows its text */
        s_items[i] = (ui_ring_item_t){DIAL_ICON_INFO, str(it, "text") ? str(it, "text") : "", 0x8A94A6};
        return;
    }
    const char *ic = icon_small(str(it, "icon"));
    s_items[i] = (ui_ring_item_t){ic ? ic : default_icon(it), str(it, "label") ? str(it, "label") : "",
                                  s_p->app.color};
}

static void row_open(int i)
{
    if (i >= 0 && i < s_n_rows) act(i);
}

static void refresh(bool force)
{
    uint32_t g = ha_generation(s_p->house);
    if (!force && g == s_gen) return;
    s_gen = g;
    char msg[64];
    ha_conn_t c = ha_status(s_p->house, msg, sizeof(msg));
    char line[100];
    snprintf(line, sizeof(line), "%.40s · %.40s", s_title, c == HA_ONLINE ? ha_house_name(s_p->house) : msg);
    ui_ring_menu_status(&s_menu, c == HA_ONLINE ? DIAL_COLOR_OK
                                 : c == HA_CONNECTING || c == HA_WAIT_WIFI ? DIAL_COLOR_WARN
                                 : c == HA_UNCONFIGURED ? DIAL_COLOR_MUTED : DIAL_COLOR_BAD, line);
    update_rows();
    int64_t ev = ha_event_us(s_p->house);
    if (!force && ev != s_ev_seen) dial_ui_mark_event(ev); /* a new entity change, now on screen */
    s_ev_seen = ev;
    char err[64];
    if (ha_take_error(s_p->house, err, sizeof(err))) {
        dial_haptic_play(DIAL_HAPTIC_BUZZ);
        ui_toast(err);
    }
}

static void show_screen(const char *id)
{
    const cJSON *sc = cJSON_GetObjectItem(cJSON_GetObjectItem(s_p->root, "screens"), id);
    if (s_view) lv_obj_delete(s_view);
    s_n_rows = 0;
    s_view = lv_obj_create(s_scr);
    lv_obj_remove_style_all(s_view);
    lv_obj_set_size(s_view, 360, 360);
    lv_obj_center(s_view);
    lv_obj_set_scrollable(s_view, false);
    lv_obj_move_to_index(s_view, 0); /* under the back button */
    const char *title = str(sc, "title");
    snprintf(s_title, sizeof(s_title), "%s", title ? title : s_p->name);
    const cJSON *it;
    cJSON_ArrayForEach(it, cJSON_GetObjectItem(sc, "items"))
    {
        if (s_n_rows >= RT_MAX_ITEMS || s_n_rows >= UI_RING_MAX - 1) break;
        make_row(s_n_rows++, it);
    }
    if (!s_n_rows) { /* an empty screen still shows where it is */
        s_items[0] = (ui_ring_item_t){DIAL_ICON_INFO, s_title, 0x8A94A6};
        s_rows[0].it = NULL;
    }
    int focus = 0;
    for (int i = 0; i < s_n_rows; i++) {
        if (!is(str(s_rows[i].it, "type"), "text")) {
            focus = i;
            break;
        }
    }
    ui_ring_menu(&s_menu, s_view, s_items, s_n_rows ? s_n_rows : 1, focus, row_open, NULL);
    refresh(true);
}

static void timer_cb(lv_timer_t *t)
{
    refresh(false);
    if (s_ed_dirty_us && esp_timer_get_time() - s_ed_dirty_us > 400000) editor_send();
}

/* ------------------------------------------------------------ app callbacks */

static void rt_open(lv_obj_t *scr)
{
    const dial_app_t *a = ui_shell_app();
    s_p = (const dpk_t *)((const char *)a - offsetof(dpk_t, app));
    s_scr = scr;
    s_view = NULL;
    memset(&s_menu, 0, sizeof(s_menu));
    s_ed_box = NULL;
    s_ed_it = NULL;
    s_ed_dirty_us = 0;
    s_depth = 1;
    s_stack[0] = str(s_p->root, "entry");
    ha_use(s_p->house, true);
    show_screen(s_stack[0]);
    s_timer = lv_timer_create(timer_cb, 100, NULL);
}

static void rt_knob(int steps)
{
    if (s_ed_box) {
        editor_set(s_ed_v + steps * s_ed_step);
        return;
    }
    if (ui_ring_menu_knob(&s_menu, steps)) update_rows();
}

static bool rt_back(void)
{
    if (s_ed_box) {
        editor_close();
        return true;
    }
    if (s_depth > 1) {
        s_depth--;
        show_screen(s_stack[s_depth - 1]);
        return true;
    }
    return false;
}

static void rt_close(void)
{
    editor_close();
    if (s_p) ha_use(s_p->house, false);
    if (s_timer) lv_timer_delete(s_timer);
    s_timer = NULL;
    s_view = NULL;
    memset(&s_menu, 0, sizeof(s_menu));
    s_n_rows = 0;
    s_p = NULL;
}

static int rt_depth(void)
{
    return s_depth;
}

void rt_bind_app(dpk_t *p)
{
    p->app.depth = rt_depth;
    p->app.open = rt_open;
    p->app.on_knob = rt_knob;
    p->app.back = rt_back;
    p->app.close = rt_close;
    p->app.tick = NULL;
}
