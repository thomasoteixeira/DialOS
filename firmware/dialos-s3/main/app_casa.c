/*
 * Casa Araruama / Casa São Paulo: one Home Assistant app per house, in rings
 * (docs/10-casa-anel.md).
 *
 *   Início      slices: Luzes, Clima, Segurança, Mídia, Utilidades (only the
 *               ones the house has), each with a live number
 *   Luzes       rooms (bars by floor: share of lights on), then the lights of
 *               one room (bars: brightness), then the brightness ring
 *   Clima       air conditioners (bars by floor), then the temperature ring
 *   Câmeras     the cameras around the ring (Interfones | Muro | Casa | Interno),
 *               the one in focus in the middle; tap = full screen, knob still
 *               switches cameras
 *   Energia     pages in slices: Agora, Bateria, Hoje, Fases, Cargas (what the
 *               HA energy dashboard has; nothing to set up on the Dial)
 *   Segurança   alarm (arm: one tap; disarm: Dial PIN), gates and locks (hold
 *               to open, no PIN unless HA asks for a code)
 *   Mídia       players; one player opens straight in the volume ring
 *   Utilidades  everything else labelled "dial"
 *
 * Same gestures everywhere: knob = focus, tap on the centre = the item's main
 * action, hold the centre = go deeper (an editor or a sub-ring), tap on a
 * segment = focus it (on slices: act on it), ‹ / swipe = one level up.
 */
#include "esp_attr.h" /* EXT_RAM_BSS_ATTR: big tables in PSRAM, internal RAM is for TLS */
#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "casa_cam.h"
#include "casa_ring.h"
#include "esp_timer.h"
#include "idle.h"
#include "ha.h"
#include "pin.h"
#include "knob_dyn.h"
#include "ui.h"

/* ------------------------------------------------------------ categories */

typedef enum { CAT_LUZ, CAT_CLIMA, CAT_CAM, CAT_ENER, CAT_SEG, CAT_MIDIA, CAT_UTIL, CAT_IRR, CAT_N } cat_t;

static const struct {
    const char *name;
    const char *icon;
    uint32_t color;
} CATS[CAT_N] = {
    [CAT_LUZ] = {"Luzes", DIAL_SYM_BULB, 0xFFC24A},
    [CAT_CLIMA] = {"Clima", DIAL_SYM_THERMO, 0x4AA3FF},
    [CAT_CAM] = {"Câmeras", LV_SYMBOL_VIDEO, 0xB49BFF},
    [CAT_ENER] = {"Energia", LV_SYMBOL_CHARGE, 0x3DDC97},
    [CAT_SEG] = {"Segurança", DIAL_SYM_SHIELD, 0xFF5D6C},
    [CAT_MIDIA] = {"Mídia", LV_SYMBOL_AUDIO, 0xFF7EC2},
    [CAT_UTIL] = {"Utilidades", DIAL_SYM_PLUG, 0xC9D36A},
    [CAT_IRR] = {"Irrigação", DIAL_SYM_DROP, 0x38BDF8},
};

#define C_OFF 0x3A4352
#define C_OK 0x3DDC97
#define C_WARN 0xFFB547
#define C_BAD 0xFF5D6C

/* ------------------------------------------------------------ state */

typedef enum { V_HOME, V_ROOMS, V_LIGHTS, V_CLIMA, V_CAMS, V_CAMFULL, V_ENER, V_SEC, V_ALARM, V_PIN, V_MEDIA, V_UTIL, V_IRR, V_EDIT } view_t;

/* Energia pages */
typedef enum { EP_NOW, EP_BAT, EP_TODAY, EP_PHASES, EP_LOADS, EP_N } epage_t;
static const struct {
    const char *name;
    const char *icon;
    uint32_t color;
} EPAGES[EP_N] = {
    [EP_NOW] = {"Agora", LV_SYMBOL_CHARGE, 0x3DDC97},
    [EP_BAT] = {"Bateria", LV_SYMBOL_BATTERY_FULL, 0x5BD1D7},
    [EP_TODAY] = {"Hoje", LV_SYMBOL_LIST, 0xFFC24A},
    [EP_PHASES] = {"Fases", LV_SYMBOL_SHUFFLE, 0x4AA3FF},
    [EP_LOADS] = {"Cargas", DIAL_SYM_PLUG, 0xC9D36A},
};

typedef struct {
    view_t v;
    int sel;
    int room;    /* V_LIGHTS: index in s_rooms, -1 = every light that is on */
    char id[64]; /* V_EDIT, V_ALARM: the entity */
    char key[72]; /* what sel points at (entity id, area id...): kept when the list reorders */
} level_t;

#define DEPTH 6
static level_t s_st[DEPTH];
static int s_depth;

typedef struct {
    char name[32];
    char floor[24];
    const char *ids[2]; /* area ids (into s_ha_rooms): the room and its bathroom */
    int nids;
    int n, on;
    uint8_t group;
} room_t;

static int s_house;
EXT_RAM_BSS_ATTR static ha_entity_t s_ent[HA_MAX_ENT];
static int s_n_ent;
EXT_RAM_BSS_ATTR static ha_room_t s_ha_rooms[HA_MAX_ROOMS];
static int s_n_ha_rooms;
static room_t s_rooms[HA_MAX_ROOMS];
static int s_n_rooms;
static char s_floors[6][24]; /* floor order, from the rooms template */
static int s_n_floors;
static uint32_t s_gen;
static ha_energy_t s_en;
static ha_camera_t s_cams[HA_MAX_CAMS];
static int s_n_cams;

/* camera view: a round window with the newest frame */
static lv_obj_t *s_cam_box, *s_cam_img, *s_cam_lbl;
/* full screen: tap toggles zoom; zoomed, a drag pans the picture */
static bool s_cam_zoom;
static int s_cam_ox, s_cam_oy;
#define CAM_BIG 330 /* the window with the ring collapsed to a line */
static lv_image_dsc_t s_cam_dsc[2]; /* alternated, so a new frame is always a new source */
static int s_cam_di;
static cam_frame_t s_cam_frame; /* the one on screen (px owned here) */
static bool s_cam_on;

/* what the ring shows now */
typedef enum { R_CAT, R_ALL, R_ROOM, R_ENT, R_OPT, R_DIGIT, R_PAGE, R_IRR } ref_kind_t;
typedef struct {
    uint8_t kind;
    int16_t idx;
} ref_t;
static ring_item_t s_items[RING_MAX];
static ref_t s_refs[RING_MAX];
static int s_n_items;

/* widgets */
static lv_obj_t *s_ring, *s_arc, *s_hold, *s_col, *s_kick, *s_title, *s_big, *s_bigt, *s_sub, *s_sub2, *s_chip,
    *s_chip_lbl, *s_hint;
static lv_timer_t *s_timer;
static int s_press_hit;
static bool s_press_open; /* the ring was open when the finger went down */
static char s_press_key[72]; /* what was under the finger when it went down */
static bool s_sel_moved;     /* the user moved sel: render keeps it, else it follows the key */
static bool s_using;         /* ha_use held (released after a minute with the screen dark) */
static int64_t s_dark_since;
static char s_alarm_state[24]; /* V_ALARM: the state its options were made for */

/* alarm options and the action waiting for the PIN */
typedef struct {
    const char *label;
    const char *service;
    bool pin;
} sec_action_t;
static sec_action_t s_opts[4];
static int s_n_opts;
static struct {
    char id[64];
    char domain[24];
    char service[32];
    char label[32];
    bool code; /* HA wants the code with the call */
    uint32_t epoch;  /* the HA session it was prepared in */
    char state[24];  /* the state it was prepared for */
} s_pend;
static char s_pin_buf[8];
static int s_pin_len;

/* editor */
typedef struct {
    float min, max, step;
    const char *service;
    const char *fmt_data; /* printf with one float */
    const char *unit;
    float scale; /* value sent = shown * scale */
} edit_kind_t;
static const edit_kind_t *s_ed_kind;
static float s_ed_v;
static int64_t s_ed_dirty_us, s_ed_sent_us; /* dirty: 0 = nothing to send */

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

static bool dom_is(const ha_entity_t *e, const char *d)
{
    size_t l = strlen(d);
    return !strncmp(e->id, d, l) && e->id[l] == '.';
}

static bool is_secure(const ha_entity_t *e)
{
    if (dom_is(e, "alarm_control_panel") || dom_is(e, "lock")) return true;
    if (dom_is(e, "cover")) return is(e->dclass, "garage") || is(e->dclass, "gate") || is(e->dclass, "door");
    return false;
}

static cat_t cat_of(const ha_entity_t *e)
{
    if (dom_is(e, "light")) return CAT_LUZ;
    if (dom_is(e, "climate") || dom_is(e, "water_heater")) return CAT_CLIMA;
    if (is_secure(e)) return CAT_SEG;
    if (dom_is(e, "media_player")) return CAT_MIDIA;
    return CAT_UTIL;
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

static const char *icon_for(const ha_entity_t *e)
{
    char d[24];
    domain_of(e->id, d, sizeof(d));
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
    if (is(d, "sensor") && (is(e->dclass, "power") || is(e->dclass, "energy"))) return LV_SYMBOL_CHARGE;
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
        {"standby", "em espera"},  {"heat", "Quente"},          {"cool", "Frio"},
        {"heat_cool", "Auto"},     {"auto", "Auto"},            {"dry", "Seco"},
        {"fan_only", "Ventilar"},  {"home", "em casa"},         {"not_home", "fora"},
        {"cleaning", "limpando"},  {"docked", "na base"},       {"", "…"},
    };
    for (size_t i = 0; i < sizeof(map) / sizeof(map[0]); i++) {
        if (is(s, map[i][0])) return map[i][1];
    }
    return s;
}

static void fmt_value(const ha_entity_t *e, char *out, size_t n)
{
    char d[24];
    domain_of(e->id, d, sizeof(d));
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

/* "[Sala] Spots Mesa" or "Sala Spots Mesa" in the room Sala -> "Spots Mesa" */
static void clean_name(const ha_entity_t *e, char *out, size_t n)
{
    const char *s = e->name;
    if (s[0] == '[') {
        const char *c = strchr(s, ']');
        if (c) s = c + 1;
    }
    size_t al = strlen(e->area);
    if (al && !strncmp(s, e->area, al) && s[al] == ' ' && s[al + 1]) s += al + 1;
    while (*s == ' ') s++;
    snprintf(out, n, "%s", *s ? s : e->name);
}

static void dec1(float v, char *out, size_t n)
{
    char b[24];
    int t = (int)lroundf(v * 10);
    snprintf(b, sizeof(b), "%d,%d", t / 10, abs(t % 10));
    size_t l = strlen(b); /* copied by hand: callers pass small fields and the value always fits */
    if (l >= n) l = n - 1;
    memcpy(out, b, l);
    out[l] = 0;
}

/* 380 -> "380" + "W"; 2400 -> "2,4" + "kW" (dial_font_56 has digits and the comma only) */
static const char *pw(int32_t w, char *out, size_t n)
{
    int32_t a = w < 0 ? -w : w;
    if (a < 1000) {
        snprintf(out, n, "%s%d", w < 0 ? "-" : "", (int)a);
        return "W";
    }
    char b[16];
    dec1(a / 1000.0f, b, sizeof(b));
    snprintf(out, n, "%s%.12s", w < 0 ? "-" : "", b);
    return "kW";
}

static void pw_text(int32_t w, char *out, size_t n)
{
    char b[16];
    const char *u = pw(w, b, sizeof(b));
    snprintf(out, n, "%s %s", b, u);
}

static bool page_has(int p)
{
    switch (p) {
    case EP_NOW: return s_en.ok;
    case EP_BAT: return s_en.has_bat || s_en.has_soc;
    case EP_TODAY: return s_en.has_today;
    case EP_PHASES: return s_en.n_ph >= 2;
    case EP_LOADS: return s_en.n_loads > 0;
    default: return false;
    }
}

static ha_entity_t *ent(const char *id)
{
    for (int i = 0; i < s_n_ent; i++) {
        if (!strcmp(s_ent[i].id, id)) return &s_ent[i];
    }
    return NULL;
}

static level_t *top(void)
{
    return &s_st[s_depth - 1];
}

static bool call(const char *domain, const char *service, const char *id, const char *data)
{
    esp_err_t r = ha_call(s_house, domain, service, id, data);
    if (r == ESP_OK) {
        dial_haptic_play(DIAL_HAPTIC_CLICK);
        return true;
    }
    ui_toast("Fila cheia, tente de novo");
    return false;
}

static bool call_ent(const ha_entity_t *e, const char *service, const char *data)
{
    char d[24];
    domain_of(e->id, d, sizeof(d));
    if (is(e->state, "unavailable")) {
        ui_toast("Indisponível no HA");
        return false;
    }
    return call(d, service, e->id, data);
}

/* State-dependent or critical actions wait for this session's states:
 * the cache may be from the last time the app was open. */
static bool need_sync(void)
{
    if (ha_synced(s_house)) return true;
    dial_haptic_play(DIAL_HAPTIC_BUZZ);
    ui_toast(ha_status(s_house, NULL, 0) == HA_ONLINE ? "Sincronizando com o HA…" : "Sem conexão com o HA");
    return false;
}

static bool call_areas(const char *domain, const char *service, const char *const *areas, int n)
{
    esp_err_t r = ha_call_target(s_house, domain, service, "area_id", areas, n, "");
    if (r == ESP_OK) {
        dial_haptic_play(DIAL_HAPTIC_CLICK);
        return true;
    }
    ui_toast("Fila cheia, tente de novo");
    return false;
}

/* ------------------------------------------------------------ model */

static int floor_index(const char *f)
{
    for (int i = 0; i < s_n_floors; i++) {
        if (!strcmp(s_floors[i], f)) return i;
    }
    return s_n_floors; /* areas without a floor go last */
}

/* Rooms: the HA areas with lights; "Banheiro X" joins "X" when X exists. */
static void build_rooms(void)
{
    int n = s_n_ha_rooms = ha_rooms(s_house, s_ha_rooms, HA_MAX_ROOMS);
    s_n_floors = 0;
    for (int i = 0; i < n; i++) {
        if (!s_ha_rooms[i].floor[0]) continue;
        bool known = false;
        for (int k = 0; k < s_n_floors && !known; k++) known = !strcmp(s_floors[k], s_ha_rooms[i].floor);
        if (!known && s_n_floors < 6) snprintf(s_floors[s_n_floors++], sizeof(s_floors[0]), "%s", s_ha_rooms[i].floor);
    }
    s_n_rooms = 0;
    for (int i = 0; i < n; i++) {
        const ha_room_t *h = &s_ha_rooms[i];
        if (!strncmp(h->name, "Banheiro ", 9)) {
            bool joined = false;
            for (int k = 0; k < n && !joined; k++) {
                if (k != i && !strcmp(s_ha_rooms[k].name, h->name + 9) && !strcmp(s_ha_rooms[k].floor, h->floor))
                    joined = true; /* same floor only: two floors may have rooms of the same name */
            }
            if (joined) continue; /* added to its room below */
        }
        room_t *r = &s_rooms[s_n_rooms++];
        memset(r, 0, sizeof(*r));
        snprintf(r->name, sizeof(r->name), "%s", h->name);
        snprintf(r->floor, sizeof(r->floor), "%s", h->floor);
        r->ids[r->nids++] = h->area_id;
        r->n = h->n;
        r->on = h->on;
        r->group = (uint8_t)(floor_index(h->floor) + 1);
        for (int k = 0; k < n; k++) {
            const ha_room_t *b = &s_ha_rooms[k];
            if (k != i && !strncmp(b->name, "Banheiro ", 9) && !strcmp(b->name + 9, h->name) &&
                !strcmp(b->floor, h->floor) && r->nids < 2) {
                r->ids[r->nids++] = b->area_id;
                r->n += b->n;
                r->on += b->on;
            }
        }
    }
}

/* The HA room an area id of a room_t points into. */
static const ha_room_t *ha_room_of(const char *area_id)
{
    return (const ha_room_t *)(area_id - offsetof(ha_room_t, area_id));
}

/* light.<service> to the lights in comma lists, a few calls when many
 * (named lights only: an area target would also hit groups and repeat). */
static int lights_call(const char *service, const char *const *csv, int n_csv)
{
    static char pool[1024];
    const char *ids[48];
    size_t used = 0, len = 0;
    int n = 0, sent = 0;
    bool fail = false;
    for (int c = 0; c <= n_csv; c++) {
        const char *p = c < n_csv ? csv[c] : "";
        while (c < n_csv && *p) {
            size_t l = strcspn(p, ",");
            if (l && l < 64) {
                if (n == 48 || len + l + 6 > 900 || used + l + 1 > sizeof(pool)) {
                    fail |= ha_call_target(s_house, "light", service, "entity_id", ids, n, "") != ESP_OK;
                    n = 0, len = 0, used = 0;
                }
                memcpy(pool + used, p, l);
                pool[used + l] = 0;
                ids[n++] = pool + used;
                used += l + 1;
                len += l + 6;
                sent++;
            }
            p += l + (p[l] == ',');
        }
    }
    if (n) fail |= ha_call_target(s_house, "light", service, "entity_id", ids, n, "") != ESP_OK;
    if (fail) ui_toast("Fila cheia: parte não foi enviada");
    return sent;
}

/* A room on or off: its lights by name (the area only if HA listed too many). */
static bool room_lights(const room_t *rm, bool off)
{
    const char *csv[2];
    int nc = 0;
    bool partial = false;
    for (int k = 0; k < rm->nids; k++) {
        const ha_room_t *h = ha_room_of(rm->ids[k]);
        partial |= h->partial;
        csv[nc++] = off ? h->ids_on : h->ids;
    }
    const char *svc = off ? "turn_off" : "turn_on";
    if (partial) return call_areas("light", svc, rm->ids, rm->nids);
    if (!lights_call(svc, csv, nc)) return false;
    dial_haptic_play(DIAL_HAPTIC_CLICK);
    return true;
}

static void lights_total(int *on, int *rooms_on)
{
    *on = *rooms_on = 0;
    for (int i = 0; i < s_n_rooms; i++) {
        *on += s_rooms[i].on;
        *rooms_on += s_rooms[i].on > 0;
    }
    if (!s_n_rooms) { /* no rooms template (old HA): the panel's lights */
        for (int i = 0; i < s_n_ent; i++) {
            if (s_ent[i].in_panel && dom_is(&s_ent[i], "light") && is(s_ent[i].state, "on")) (*on)++;
        }
    }
}

static int count_cat(cat_t c)
{
    int n = 0;
    for (int i = 0; i < s_n_ent; i++) {
        if (s_ent[i].in_panel && cat_of(&s_ent[i]) == c) n++;
    }
    return n;
}

static void add_item(uint8_t kind, int idx, const ring_item_t *it)
{
    if (s_n_items >= RING_MAX) return;
    s_items[s_n_items] = *it;
    s_refs[s_n_items].kind = kind;
    s_refs[s_n_items].idx = (int16_t)idx;
    s_n_items++;
}

static uint32_t climate_color(const ha_entity_t *e)
{
    const char *s = e->state;
    if (is(s, "cool")) return 0x4AA3FF;
    if (is(s, "heat")) return 0xFF8A3D;
    if (is(s, "dry")) return 0x5BD1D7;
    if (is(s, "fan_only")) return 0xC5CCD8;
    if (is(s, "auto") || is(s, "heat_cool")) return 0xB49BFF;
    return C_OFF;
}

static int light_level(const ha_entity_t *e)
{
    if (!is(e->state, "on")) return 0;
    return e->has_n1 ? (int)lroundf(e->n1) : 100;
}

/* entity indexes of one category, sorted for the ring */
static int s_order[HA_MAX_ENT];

static int cmp_climate(const void *a, const void *b)
{
    const ha_entity_t *x = &s_ent[*(const int *)a], *y = &s_ent[*(const int *)b];
    int fx = floor_index(x->floor), fy = floor_index(y->floor);
    if (fx != fy) return fx - fy;
    int c = strcmp(x->area, y->area);
    return c ? c : strcmp(x->name, y->name);
}

static int cmp_watch(const void *a, const void *b)
{
    return s_ent[*(const int *)a].watch_idx - s_ent[*(const int *)b].watch_idx;
}

/* ------------------------------------------------------------ irrigation */

/* The board's entities (ha_irrigation), found by the end of their id. */
static ha_irr_t s_irr[HA_MAX_IRR];
static int s_n_irr;

enum { IK_STATUS, IK_ZONE, IK_CYCLE, IK_STOP, IK_SKIP, IK_SCHED, IK_RELAY, IK_LEVEL, IK_PUMP, IK_OTHER };

static bool ends(const char *s, const char *suf)
{
    size_t a = strlen(s), b = strlen(suf);
    return a >= b && !strcmp(s + a - b, suf);
}

static int irr_kind(const ha_irr_t *x)
{
    const char *id = x->id;
    if (!strncmp(id, "switch.", 7)) {
        if (strstr(id, "_rele_")) return IK_RELAY;
        if (ends(id, "_rega_ciclo_completo")) return IK_CYCLE;
        if (ends(id, "_agenda_pular_proxima_rega")) return IK_SKIP;
        if (ends(id, "_agenda_ativa")) return IK_SCHED;
        const char *z = strstr(id, "_zona_");
        if (z && strlen(z) == 7) return IK_ZONE;
    }
    if (!strncmp(id, "button.", 7)) return IK_STOP;
    if (!strncmp(id, "sensor.", 7) && strstr(id, "_nivel_")) return IK_LEVEL;
    if (!strncmp(id, "binary_sensor.", 14) && strstr(id, "bomba")) return IK_PUMP;
    return IK_OTHER;
}

static const ha_irr_t *irr_find(const char *suffix)
{
    for (int i = 0; i < s_n_irr; i++) {
        if (ends(s_irr[i].id, suffix)) return &s_irr[i];
    }
    return NULL;
}

static const char *irr_state(const char *suffix)
{
    const ha_irr_t *x = irr_find(suffix);
    return x ? x->state : "";
}

/* "Rega — ciclo completo" -> "Ciclo completo"; "Relé 1 — Zona 1 (válvula)" kept */
static void irr_name(const ha_irr_t *x, char *o, size_t n)
{
    const char *s = x->name;
    if (!strncmp(s, "Rega \xE2\x80\x94 ", 9) || !strncmp(s, "Agenda \xE2\x80\x94 ", 11)) s = strstr(s, "\xE2\x80\x94 ") + 4;
    if (!strncmp(s, "Painel \xE2\x80\x94 ", 11)) s += 11;
    snprintf(o, n, "%s", s);
    if (o[0] >= 'a' && o[0] <= 'z') o[0] = (char)(o[0] - 32);
    char *p = strstr(o, " \xE2\x80\x94 n\xC3\xADvel (painel)"); /* "Cisterna — nível (painel)" -> "Cisterna" */
    if (p) *p = 0;
}

/* the panel's level words, short: "Intermediária" -> "média", "Cheia" -> "cheia" */
static void irr_level(const char *s, char *o, size_t n)
{
    if (!s[0] || is(s, "unknown") || is(s, "unavailable")) snprintf(o, n, "?");
    else if (!strncmp(s, "Interm", 6)) snprintf(o, n, "média");
    else {
        snprintf(o, n, "%s", s);
        if (o[0] >= 'A' && o[0] <= 'Z') o[0] = (char)(o[0] + 32);
    }
}

static bool irr_on(const ha_irr_t *x)
{
    return is(x->state, "on");
}

/* a zone's duration: "number.…_zona_N_duracao" next to "switch.…_zona_N" */
static const ha_irr_t *irr_duration(const ha_irr_t *zone)
{
    const char *z = strstr(zone->id, "_zona_");
    if (!z) return NULL;
    char suf[24];
    snprintf(suf, sizeof(suf), "%.7s_duracao", z);
    return irr_find(suf);
}

static int irr_order(int k)
{
    static const int order[] = {IK_ZONE, IK_CYCLE, IK_STOP, IK_SKIP, IK_SCHED, IK_RELAY, IK_LEVEL, IK_PUMP};
    for (int i = 0; i < (int)(sizeof(order) / sizeof(order[0])); i++) {
        if (order[i] == k) return i;
    }
    return 99;
}

static int select_cat(cat_t c)
{
    int n = 0;
    for (int i = 0; i < s_n_ent; i++) {
        if (s_ent[i].in_panel && cat_of(&s_ent[i]) == c) s_order[n++] = i;
    }
    return n;
}

static ring_mode_t items_for(const level_t *t)
{
    s_n_items = 0;
    ring_item_t it;
    switch (t->v) {
    case V_HOME: {
        int on, ron;
        lights_total(&on, &ron);
        for (int c = 0; c < CAT_N; c++) {
            bool have = c == CAT_LUZ    ? (s_n_rooms > 0 || count_cat(CAT_LUZ) > 0)
                        : c == CAT_ENER ? s_en.ok
                        : c == CAT_CAM  ? s_n_cams > 0
                        : c == CAT_IRR  ? s_n_irr > 0
                                        : count_cat(c) > 0;
            if (!have) continue;
            memset(&it, 0, sizeof(it));
            it.color = CATS[c].color;
            it.icon = CATS[c].icon;
            int act = 0;
            for (int i = 0; i < s_n_ent; i++) {
                if (!s_ent[i].in_panel || cat_of(&s_ent[i]) != (cat_t)c) continue;
                act += is_active(&s_ent[i]);
            }
            if (c == CAT_IRR) {
                const char *z = irr_state("_rega_zona_ativa");
                bool any = false;
                for (int i = 0; i < s_n_irr; i++) any |= irr_kind(&s_irr[i]) == IK_ZONE && irr_on(&s_irr[i]);
                snprintf(it.val, sizeof(it.val), "%s", any || (z[0] && !is(z, "Nenhuma")) ? "on" : "—");
            } else if (c == CAT_LUZ) snprintf(it.val, sizeof(it.val), "%d", on);
            else if (c == CAT_CAM) snprintf(it.val, sizeof(it.val), "%u", (unsigned)(uint8_t)s_n_cams);
            else if (c == CAT_ENER) {
                char b[12];
                const char *u = pw(s_en.home, b, sizeof(b));
                if (s_en.home_ok) snprintf(it.val, sizeof(it.val), "%.5s%s", b, u[0] == 'k' ? "k" : "");
                else snprintf(it.val, sizeof(it.val), "—");
            }
            else if (c == CAT_SEG) {
                const char *w = "ok";
                for (int i = 0; i < s_n_ent; i++) {
                    const ha_entity_t *e = &s_ent[i];
                    if (!e->in_panel || !dom_is(e, "alarm_control_panel")) continue;
                    w = is(e->state, "triggered") ? "!!" : is(e->state, "disarmed") ? "off" : "on";
                }
                snprintf(it.val, sizeof(it.val), "%s", w);
            } else if (c == CAT_MIDIA) snprintf(it.val, sizeof(it.val), "%s", act ? LV_SYMBOL_PLAY : "—");
            else snprintf(it.val, sizeof(it.val), act ? "%d" : "—", act);
            add_item(R_CAT, c, &it);
        }
        return RING_SLICES;
    }
    case V_ROOMS: {
        memset(&it, 0, sizeof(it));
        int on, ron, total = 0;
        lights_total(&on, &ron);
        for (int i = 0; i < s_n_rooms; i++) total += s_rooms[i].n;
        it.color = CATS[CAT_LUZ].color;
        it.level = total ? (uint8_t)(on * 100 / total) : (on ? 100 : 0);
        it.on = on > 0;
        add_item(R_ALL, 0, &it);
        for (int i = 0; i < s_n_rooms; i++) {
            const room_t *r = &s_rooms[i];
            memset(&it, 0, sizeof(it));
            it.color = CATS[CAT_LUZ].color;
            it.level = r->n ? (uint8_t)(r->on * 100 / r->n) : 0;
            it.on = r->on > 0;
            it.group = r->group;
            add_item(R_ROOM, i, &it);
        }
        /* panel lights without an area (whole-house groups), or all of them without rooms */
        for (int i = 0; i < s_n_ent; i++) {
            const ha_entity_t *e = &s_ent[i];
            if (!e->in_panel || !dom_is(e, "light") || (s_n_rooms && e->area_id[0])) continue;
            memset(&it, 0, sizeof(it));
            it.color = CATS[CAT_LUZ].color;
            it.level = (uint8_t)light_level(e);
            it.on = is(e->state, "on");
            it.group = 200;
            add_item(R_ENT, i, &it);
        }
        return RING_BARS;
    }
    case V_LIGHTS: {
        int n = 0;
        for (int i = 0; i < s_n_ent; i++) {
            if (s_ent[i].watch_idx >= 0 && dom_is(&s_ent[i], "light") && !s_ent[i].group) s_order[n++] = i;
        }
        qsort(s_order, n, sizeof(int), cmp_watch);
        for (int k = 0; k < n; k++) {
            const ha_entity_t *e = &s_ent[s_order[k]];
            memset(&it, 0, sizeof(it));
            it.color = CATS[CAT_LUZ].color;
            it.level = (uint8_t)light_level(e);
            it.on = is(e->state, "on");
            add_item(R_ENT, s_order[k], &it);
        }
        return RING_BARS;
    }
    case V_CLIMA: {
        int n = select_cat(CAT_CLIMA);
        qsort(s_order, n, sizeof(int), cmp_climate);
        for (int k = 0; k < n; k++) {
            const ha_entity_t *e = &s_ent[s_order[k]];
            memset(&it, 0, sizeof(it));
            bool on = !is(e->state, "off") && !is(e->state, "unavailable");
            it.color = climate_color(e);
            int warm = e->has_n1 ? (int)lroundf((e->n1 - 18.0f) * 100.0f / 17.0f) : 15;
            it.level = (uint8_t)(on ? 100 : warm < 15 ? 15 : warm > 100 ? 100 : warm);
            it.on = on;
            it.group = (uint8_t)floor_index(e->floor);
            add_item(R_ENT, s_order[k], &it);
        }
        return RING_BARS;
    }
    case V_CAMS:
    case V_CAMFULL:
        for (int k = 0; k < s_n_cams; k++) {
            memset(&it, 0, sizeof(it));
            it.color = CATS[CAT_CAM].color;
            it.level = 100;
            it.on = true;
            it.group = s_cams[k].gidx;
            add_item(R_ENT, k, &it);
        }
        return t->v == V_CAMS ? RING_BARS : RING_NONE;
    case V_ENER:
        for (int p = 0; p < EP_N; p++) {
            if (!page_has(p)) continue;
            memset(&it, 0, sizeof(it));
            it.color = EPAGES[p].color;
            it.icon = EPAGES[p].icon;
            char b[12];
            const char *u;
            switch (p) {
            case EP_NOW:
                u = pw(s_en.home, b, sizeof(b));
                if (s_en.home_ok) snprintf(it.val, sizeof(it.val), "%.5s%s", b, u[0] == 'k' ? "k" : "");
                else snprintf(it.val, sizeof(it.val), "—");
                break;
            case EP_BAT:
                if (s_en.has_soc) snprintf(it.val, sizeof(it.val), "%d%%", s_en.soc);
                break;
            case EP_TODAY:
                if (!isnan(s_en.t_pv)) dec1(s_en.t_pv, it.val, sizeof(it.val));
                break;
            case EP_PHASES:
                snprintf(it.val, sizeof(it.val), "%u", (unsigned)(uint8_t)s_en.n_ph);
                break;
            case EP_LOADS:
                snprintf(it.val, sizeof(it.val), "%u", (unsigned)(uint8_t)s_en.n_loads);
                break;
            }
            add_item(R_PAGE, p, &it);
        }
        return RING_SLICES;
    case V_SEC:
    case V_MEDIA:
    case V_UTIL: {
        cat_t c = t->v == V_SEC ? CAT_SEG : t->v == V_MEDIA ? CAT_MIDIA : CAT_UTIL;
        int n = select_cat(c);
        for (int k = 0; k < n; k++) {
            const ha_entity_t *e = &s_ent[s_order[k]];
            memset(&it, 0, sizeof(it));
            it.icon = icon_for(e);
            it.on = is_active(e);
            it.level = it.on ? 100 : 25;
            if (c == CAT_SEG) {
                bool alarm = dom_is(e, "alarm_control_panel");
                bool alert = is(e->state, "triggered") || is(e->state, "jammed");
                it.color = alert ? C_BAD
                           : alarm ? (is(e->state, "disarmed") ? C_OK : C_BAD)
                           : it.on ? C_WARN
                                   : CATS[c].color;
            } else {
                it.color = it.on ? CATS[c].color : C_OFF;
                if (c == CAT_MIDIA) snprintf(it.val, sizeof(it.val), "%s", is(e->state, "playing") ? LV_SYMBOL_PLAY : "");
                else if (dom_is(e, "switch") || dom_is(e, "input_boolean") || dom_is(e, "fan") || dom_is(e, "light"))
                    snprintf(it.val, sizeof(it.val), "%s", it.on ? "on" : "off");
            }
            add_item(R_ENT, s_order[k], &it);
        }
        return n > RING_SLICE_MAX ? RING_BARS : RING_SLICES;
    }
    case V_IRR: {
        /* first the state of it all, then zones, commands, relays and readings */
        memset(&it, 0, sizeof(it));
        it.color = CATS[CAT_IRR].color;
        it.level = 100;
        it.on = true;
        add_item(R_IRR, -1, &it);
        for (int g = 0; g < 8; g++) {
            for (int i = 0; i < s_n_irr; i++) {
                int k = irr_kind(&s_irr[i]);
                if (irr_order(k) != g) continue;
                memset(&it, 0, sizeof(it));
                bool on = irr_on(&s_irr[i]);
                it.on = k == IK_STOP || k == IK_LEVEL || on;
                it.level = it.on ? 100 : 25;
                it.color = k == IK_STOP ? C_BAD
                           : k == IK_LEVEL ? (strstr(s_irr[i].state, "Vazi") ? C_BAD : 0x38BDF8)
                           : k == IK_PUMP ? (on ? C_WARN : C_OFF)
                           : on ? CATS[CAT_IRR].color : C_OFF;
                it.group = (uint8_t)(k == IK_ZONE ? 1 : k == IK_RELAY ? 3 : k == IK_LEVEL || k == IK_PUMP ? 4 : 2);
                add_item(R_IRR, i, &it);
            }
        }
        return RING_BARS;
    }
    case V_ALARM:
        for (int k = 0; k < s_n_opts; k++) {
            memset(&it, 0, sizeof(it));
            bool dis = is(s_opts[k].service, "alarm_disarm");
            it.color = dis ? C_OK : is(s_opts[k].service, "alarm_arm_home") ? C_WARN : C_BAD;
            it.icon = dis ? DIAL_SYM_LOCK : DIAL_SYM_SHIELD;
            add_item(R_OPT, k, &it);
        }
        return RING_SLICES;
    case V_PIN: {
        static const char *const dig[10] = {"0", "1", "2", "3", "4", "5", "6", "7", "8", "9"};
        for (int k = 0; k < 10; k++) {
            memset(&it, 0, sizeof(it));
            it.color = 0x24406A;
            it.icon = dig[k];
            add_item(R_DIGIT, k, &it);
        }
        return RING_SLICES;
    }
    case V_EDIT:
        return RING_NONE;
    }
    return RING_NONE;
}

/* ------------------------------------------------------------ centre */

typedef struct {
    char kick[48];
    char title[48];
    char big[16]; /* dial_font_56: digits, "%", "°", ",", space */
    char bigt[32];
    char sub[48];
    char sub2[48];
    char hint[48];
    char chip[24];
    bool chip_on;
    uint32_t color;
    uint32_t hint_color;
} center_t;

static void show(lv_obj_t *l, const char *t)
{
    lv_obj_set_hidden(l, !t[0]);
    if (t[0] && strcmp(lv_label_get_text(l), t)) lv_label_set_text(l, t); /* the same text: a scroll goes on */
}

/* The hint lives in the band under the core: only with the ring collapsed (docs/13 §1.5). */
static bool s_hint_on;

static void cam_size(void);

static void band_update(void)
{
    if (s_hint) lv_obj_set_hidden(s_hint, !s_hint_on || !ring_band());
    cam_size();
}

/* The centre column inside the core (r <= RING_CORE): too tall, the least
 * important lines go (kicker, then the second line, then the first); then each
 * line gets the width the circle allows at its height. */
#define COL_MAX_H 196

static void fit_center(void)
{
    lv_obj_t *const drop[] = {s_kick, s_sub2, s_sub};
    for (int k = 0; k < 3; k++) {
        lv_obj_update_layout(s_col);
        if (lv_obj_get_height(s_col) <= COL_MAX_H) break;
        lv_obj_set_hidden(drop[k], true);
    }
    lv_obj_update_layout(s_col);
    lv_area_t sc;
    lv_obj_get_coords(lv_obj_get_screen(s_col), &sc);
    int cy = (sc.y1 + sc.y2) / 2;
    lv_obj_t *const lines[] = {s_kick, s_title, s_big, s_bigt, s_sub, s_sub2};
    for (int k = 0; k < 6; k++) {
        if (lv_obj_is_hidden(lines[k])) continue;
        lv_area_t a;
        lv_obj_get_coords(lines[k], &a);
        int dy = LV_MAX(LV_ABS(a.y1 - cy), LV_ABS(a.y2 - cy));
        int w = dy < RING_CORE ? 2 * (int)sqrtf((float)(RING_CORE * RING_CORE - dy * dy)) - 8 : 60;
        ui_width(lines[k], LV_MIN(w, 236));
    }
}

static void center_apply(const center_t *c, uint32_t chip_color)
{
    show(s_kick, c->kick);
    show(s_title, c->title);
    show(s_big, c->big);
    show(s_bigt, c->bigt);
    show(s_sub, c->sub);
    show(s_sub2, c->sub2);
    s_hint_on = c->hint[0] != 0;
    if (s_hint_on && strcmp(lv_label_get_text(s_hint), c->hint)) lv_label_set_text(s_hint, c->hint);
    band_update();
    ui_text_color(s_big, lv_color_hex(c->color));
    ui_text_color(s_bigt, lv_color_hex(c->color));
    ui_text_color(s_title, c->big[0] || c->bigt[0] ? DIAL_COLOR_TEXT : lv_color_hex(c->color));
    ui_text_color(s_hint, lv_color_hex(c->hint_color ? c->hint_color : 0x8A94A6));
    lv_obj_set_hidden(s_chip, !c->chip[0]);
    if (c->chip[0]) {
        lv_label_set_text(s_chip_lbl, c->chip);
        lv_obj_set_style_bg_color(s_chip, c->chip_on ? lv_color_hex(chip_color) : DIAL_COLOR_SURFACE, 0);
        lv_obj_set_style_text_color(s_chip_lbl, c->chip_on ? DIAL_COLOR_BG : DIAL_COLOR_TEXT, 0);
    }
    fit_center();
}

static const ha_entity_t *sel_ent(void)
{
    level_t *t = top();
    if (t->v == V_EDIT) return ent(t->id);
    if (t->sel < 0 || t->sel >= s_n_items || s_refs[t->sel].kind != R_ENT) return NULL;
    return &s_ent[s_refs[t->sel].idx];
}

static void home_center(center_t *c, cat_t cat)
{
    char b[16];
    switch (cat) {
    case CAT_LUZ: {
        int on, ron;
        lights_total(&on, &ron);
        if (on) {
            snprintf(c->sub, sizeof(c->sub), "%d acesa%s", on, on > 1 ? "s" : "");
            if (s_n_rooms) snprintf(c->sub2, sizeof(c->sub2), "em %d cômodo%s", ron, ron > 1 ? "s" : "");
        } else {
            snprintf(c->sub, sizeof(c->sub), "tudo apagado");
        }
        break;
    }
    case CAT_CLIMA: {
        int on = 0;
        const ha_entity_t *hot = NULL;
        for (int i = 0; i < s_n_ent; i++) {
            const ha_entity_t *e = &s_ent[i];
            if (!e->in_panel || cat_of(e) != CAT_CLIMA) continue;
            on += !is(e->state, "off") && !is(e->state, "unavailable");
            if (e->has_n1 && (!hot || e->n1 > hot->n1)) hot = e;
        }
        if (on) snprintf(c->sub, sizeof(c->sub), "%d ligado%s", on, on > 1 ? "s" : "");
        else snprintf(c->sub, sizeof(c->sub), "todos desligados");
        if (hot) {
            dec1(hot->n1, b, sizeof(b));
            snprintf(c->sub2, sizeof(c->sub2), "%.28s %s°", hot->area[0] ? hot->area : "máx", b);
        }
        break;
    }
    case CAT_CAM: {
        int ng = s_n_cams ? s_cams[s_n_cams - 1].gidx + 1 : 0;
        snprintf(c->sub, sizeof(c->sub), "%d câmera%s", s_n_cams, s_n_cams > 1 ? "s" : "");
        if (ng > 1) snprintf(c->sub2, sizeof(c->sub2), "em %d grupos", ng);
        break;
    }
    case CAT_ENER: {
        char t[24];
        pw_text(s_en.home, t, sizeof(t));
        snprintf(c->sub, sizeof(c->sub), "casa %s", s_en.home_ok ? t : "—");
        if (s_en.has_pv) {
            pw_text(s_en.pv, t, sizeof(t));
            snprintf(c->sub2, sizeof(c->sub2), "solar %s", t);
        }
        break;
    }
    case CAT_SEG: {
        int closed = 0, n = 0;
        for (int i = 0; i < s_n_ent; i++) {
            const ha_entity_t *e = &s_ent[i];
            if (!e->in_panel || cat_of(e) != CAT_SEG) continue;
            if (dom_is(e, "alarm_control_panel")) {
                snprintf(c->sub, sizeof(c->sub), "alarme %.32s", state_word(e->state));
                continue;
            }
            n++;
            closed += is(e->state, "locked") || is(e->state, "closed");
        }
        if (n) snprintf(c->sub2, sizeof(c->sub2), "%d de %d fechado%s", closed, n, n > 1 ? "s" : "");
        break;
    }
    case CAT_MIDIA:
    case CAT_UTIL: {
        int n = 0, act = 0;
        const ha_entity_t *first = NULL;
        for (int i = 0; i < s_n_ent; i++) {
            const ha_entity_t *e = &s_ent[i];
            if (!e->in_panel || cat_of(e) != cat) continue;
            n++;
            act += is_active(e);
            if (!first) first = e;
        }
        if (cat == CAT_MIDIA && n == 1 && first) {
            clean_name(first, c->sub, sizeof(c->sub));
            snprintf(c->sub2, sizeof(c->sub2), "%s", state_word(first->state));
        } else {
            snprintf(c->sub, sizeof(c->sub), "%d ite%s", n, n > 1 ? "ns" : "m");
            if (act) snprintf(c->sub2, sizeof(c->sub2), "%d ligado%s", act, act > 1 ? "s" : "");
        }
        break;
    }
    default:
        break;
    }
}

static void climate_line(const ha_entity_t *e, char *out, size_t n)
{
    char b[16];
    if (is(e->state, "off") || is(e->state, "unavailable") || !e->has_n2) {
        snprintf(out, n, "%s", state_word(e->state));
        return;
    }
    dec1(e->n2, b, sizeof(b));
    snprintf(out, n, "%.20s → %s°", state_word(e->state), b);
}

static void editor_value_text(char *big, size_t n);

static void kwh(float v, char *out, size_t n)
{
    if (isnan(v)) snprintf(out, n, "—");
    else dec1(v, out, n);
}

static void energy_center(epage_t p, center_t *c)
{
    char b[16], t[24];
    const char *u;
    snprintf(c->kick, sizeof(c->kick), "%s", EPAGES[p].name);
    c->color = EPAGES[p].color;
    switch (p) {
    case EP_NOW:
        if (s_en.home_ok) {
            u = pw(s_en.home, c->big, sizeof(c->big));
            snprintf(c->sub, sizeof(c->sub), "%s na casa", u);
        } else {
            snprintf(c->big, sizeof(c->big), "—");
            snprintf(c->sub, sizeof(c->sub), "casa: falta uma medição");
        }
        if (s_en.has_pv) {
            pw_text(s_en.pv, t, sizeof(t));
            snprintf(c->sub2, sizeof(c->sub2), "solar %s", t);
        }
        if (s_en.has_grid) {
            pw_text(s_en.grid < 0 ? -s_en.grid : s_en.grid, t, sizeof(t));
            if (s_en.grid < -20) snprintf(c->hint, sizeof(c->hint), "exportando %s", t);
            else if (s_en.grid > 20) snprintf(c->hint, sizeof(c->hint), "importando %s", t);
            else snprintf(c->hint, sizeof(c->hint), "rede parada");
            c->hint_color = s_en.grid > 20 ? C_WARN : C_OK;
        }
        if (s_en.partial) {
            snprintf(c->hint, sizeof(c->hint), "dados parciais: confira no HA");
            c->hint_color = C_WARN;
        }
        break;
    case EP_BAT:
        if (s_en.has_soc) snprintf(c->big, sizeof(c->big), "%d%%", s_en.soc);
        else snprintf(c->bigt, sizeof(c->bigt), "Bateria");
        if (s_en.has_bat) {
            pw_text(s_en.bat < 0 ? -s_en.bat : s_en.bat, t, sizeof(t));
            if (s_en.bat < -20) snprintf(c->sub, sizeof(c->sub), "carregando %s", t);
            else if (s_en.bat > 20) snprintf(c->sub, sizeof(c->sub), "descarregando %s", t);
            else snprintf(c->sub, sizeof(c->sub), "parada");
        }
        if (s_en.has_today && (!isnan(s_en.t_bc) || !isnan(s_en.t_bd))) {
            char a[12];
            kwh(s_en.t_bc, a, sizeof(a));
            kwh(s_en.t_bd, b, sizeof(b));
            snprintf(c->sub2, sizeof(c->sub2), "hoje +%s / -%s kWh", a, b);
        }
        break;
    case EP_TODAY:
        if (!isnan(s_en.t_pv)) {
            dec1(s_en.t_pv, c->big, sizeof(c->big));
            snprintf(c->sub, sizeof(c->sub), "kWh gerados");
        } else {
            kwh(s_en.t_home, c->big, sizeof(c->big));
            snprintf(c->sub, sizeof(c->sub), "kWh na casa");
        }
        if (!isnan(s_en.t_pv) && !isnan(s_en.t_home)) {
            kwh(s_en.t_home, b, sizeof(b));
            snprintf(c->sub2, sizeof(c->sub2), "casa %s kWh", b);
        }
        if (!isnan(s_en.t_exp) || !isnan(s_en.t_imp)) {
            char a[12];
            kwh(s_en.t_exp, a, sizeof(a));
            kwh(s_en.t_imp, b, sizeof(b));
            snprintf(c->hint, sizeof(c->hint), "exportou %.10s · importou %.10s", a, b);
        }
        if (s_en.today_partial) {
            snprintf(c->hint, sizeof(c->hint), "parcial: o HA não deu todos os totais");
            c->hint_color = C_WARN;
        }
        break;
    case EP_PHASES: {
        int32_t sum = 0;
        size_t l = 0;
        bool all = true;
        for (int i = 0; i < s_en.n_ph; i++) {
            if (s_en.ph[i] == INT32_MIN) { /* unavailable: its letter stays, no number */
                all = false;
                snprintf(b, sizeof(b), "—");
            } else {
                sum += s_en.ph[i];
                u = pw(s_en.ph[i], b, sizeof(b));
            }
            l += (size_t)snprintf(c->sub + l, sizeof(c->sub) - l, "%s%c %s", i ? " · " : "", 'A' + i, b);
            if (l >= sizeof(c->sub)) break;
        }
        (void)u;
        if (all) pw_text(sum, c->bigt, sizeof(c->bigt));
        else snprintf(c->bigt, sizeof(c->bigt), "—");
        /* under each phase: its voltage, then the frequency (one number when they agree) */
        size_t lv = 0;
        int nv = 0;
        for (int i = 0; i < s_en.n_ph && lv < sizeof(c->sub2); i++) {
            if (s_en.ph_v[i]) nv++;
            lv += (size_t)snprintf(c->sub2 + lv, sizeof(c->sub2) - lv, "%s%c %d V", i ? " · " : "", 'A' + i, s_en.ph_v[i]);
        }
        if (!nv) c->sub2[0] = 0;
        int hz = 0;
        bool same = true;
        for (int i = 0; i < s_en.n_ph; i++) {
            if (!s_en.ph_hz10[i]) continue;
            if (hz && s_en.ph_hz10[i] != hz) same = false;
            if (!hz) hz = s_en.ph_hz10[i];
        }
        const char *note = !all ? "uma fase sem leitura" : sum < 0 ? "exportando" : "da rede";
        if (hz && same) snprintf(c->hint, sizeof(c->hint), "%d,%d Hz · %s", hz / 10, hz % 10, note);
        else if (hz) {
            size_t lh = 0;
            for (int i = 0; i < s_en.n_ph && lh < sizeof(c->hint); i++)
                lh += (size_t)snprintf(c->hint + lh, sizeof(c->hint) - lh, "%s%d,%d", i ? " · " : "",
                                       s_en.ph_hz10[i] / 10, s_en.ph_hz10[i] % 10);
            if (lh < sizeof(c->hint)) snprintf(c->hint + lh, sizeof(c->hint) - lh, " Hz");
        } else snprintf(c->sub2[0] ? c->hint : c->sub2, sizeof(c->hint), "%s", note);
        break;
    }
    case EP_LOADS: {
        char *lines[3] = {c->sub, c->sub2, c->hint};
        size_t sizes[3] = {sizeof(c->sub), sizeof(c->sub2), sizeof(c->hint)};
        for (int i = 0; i < s_en.n_loads && i < 3; i++) {
            if (s_en.loads[i].w == INT32_MIN) snprintf(t, sizeof(t), "—");
            else pw_text(s_en.loads[i].w, t, sizeof(t));
            snprintf(lines[i], sizes[i], "%.24s %s", s_en.loads[i].name, t);
        }
        c->hint_color = 0xC5CCD8;
        break;
    }
    default:
        break;
    }
}

static void center_for(const level_t *t, center_t *c, uint32_t *chip_color)
{
    memset(c, 0, sizeof(*c));
    c->color = 0xF2F5FA;
    *chip_color = 0xF2F5FA;
    const ref_t *r = t->sel >= 0 && t->sel < s_n_items ? &s_refs[t->sel] : NULL;
    const ha_entity_t *e = r && r->kind == R_ENT ? &s_ent[r->idx] : NULL;
    char nm[48];
    if (!ha_synced(s_house) && t->v != V_HOME) {
        /* the last known state, not the current one: say so */
        ha_conn_t conn = ha_status(s_house, NULL, 0);
        snprintf(c->hint, sizeof(c->hint), "%s", conn == HA_ONLINE || conn == HA_CONNECTING ? "sincronizando…" : "sem conexão: estado antigo");
        c->hint_color = conn == HA_ONLINE || conn == HA_CONNECTING ? C_WARN : C_BAD;
    }
    switch (t->v) {
    case V_HOME: {
        snprintf(c->kick, sizeof(c->kick), "%s", s_house ? "São Paulo" : "Araruama");
        char msg[64];
        ha_conn_t conn = ha_status(s_house, msg, sizeof(msg));
        if (conn == HA_ONLINE && !ha_synced(s_house)) {
            snprintf(c->hint, sizeof(c->hint), "sincronizando…");
            c->hint_color = C_WARN;
        } else if (conn != HA_ONLINE || !s_n_items) {
            snprintf(c->hint, sizeof(c->hint), "%.47s", msg);
            c->hint_color = conn == HA_ONLINE ? 0x8A94A6 : conn == HA_CONNECTING || conn == HA_WAIT_WIFI ? C_WARN : C_BAD;
        }
        if (!r) {
            snprintf(c->title, sizeof(c->title), "Casa");
            break;
        }
        snprintf(c->title, sizeof(c->title), "%s", CATS[r->idx].name);
        c->color = CATS[r->idx].color;
        home_center(c, (cat_t)r->idx);
        break;
    }
    case V_ROOMS: {
        uint32_t col = CATS[CAT_LUZ].color;
        *chip_color = col;
        if (!r) break;
        if (r->kind == R_ALL) {
            int on, ron;
            lights_total(&on, &ron);
            snprintf(c->kick, sizeof(c->kick), "todas as luzes");
            snprintf(c->title, sizeof(c->title), "Casa toda");
            if (on) snprintf(c->bigt, sizeof(c->bigt), "%d acesa%s", on, on > 1 ? "s" : "");
            else snprintf(c->bigt, sizeof(c->bigt), "tudo apagado");
            c->color = on ? col : 0x8A94A6;
            if (on) snprintf(c->chip, sizeof(c->chip), "Apagar tudo"), c->chip_on = true;
            snprintf(c->hint, sizeof(c->hint), "segure: ver as acesas");
        } else if (r->kind == R_ROOM) {
            const room_t *rm = &s_rooms[r->idx];
            snprintf(c->kick, sizeof(c->kick), "%s", rm->floor);
            snprintf(c->title, sizeof(c->title), "%s", rm->name);
            if (rm->on) snprintf(c->bigt, sizeof(c->bigt), "%d de %d", rm->on, rm->n);
            else snprintf(c->bigt, sizeof(c->bigt), "apagado");
            if (rm->on) snprintf(c->sub, sizeof(c->sub), "acesa%s", rm->on > 1 ? "s" : "");
            else snprintf(c->sub, sizeof(c->sub), "%d luz%s", rm->n, rm->n > 1 ? "es" : "");
            c->color = rm->on ? col : 0x8A94A6;
            snprintf(c->chip, sizeof(c->chip), "%s", rm->on ? "Apagar" : "Acender");
            c->chip_on = rm->on > 0;
            snprintf(c->hint, sizeof(c->hint), "segure: luz por luz");
        } else if (e) {
            clean_name(e, c->title, sizeof(c->title));
            snprintf(c->kick, sizeof(c->kick), "grupo");
            int lv = light_level(e);
            if (lv && e->dimmable) snprintf(c->big, sizeof(c->big), "%d%%", lv);
            else snprintf(c->bigt, sizeof(c->bigt), "%s", state_word(e->state));
            c->color = lv ? col : 0x8A94A6;
            snprintf(c->hint, sizeof(c->hint), "%s", e->dimmable ? "segure: intensidade" : "toque: liga/desliga");
        }
        break;
    }
    case V_LIGHTS: {
        uint32_t col = CATS[CAT_LUZ].color;
        const char *room = t->room >= 0 && t->room < s_n_rooms ? s_rooms[t->room].name : "Acesas";
        if (!ha_watch_ready(s_house)) {
            snprintf(c->kick, sizeof(c->kick), "%s", room);
            snprintf(c->title, sizeof(c->title), "Carregando…");
            break;
        }
        if (!e) {
            snprintf(c->kick, sizeof(c->kick), "%s", room);
            snprintf(c->title, sizeof(c->title), t->room < 0 ? "Nada aceso" : "Sem luzes");
            break;
        }
        snprintf(c->kick, sizeof(c->kick), "%.24s · %d/%d", t->room < 0 ? (e->area[0] ? e->area : "Acesas") : room,
                 t->sel + 1, s_n_items);
        clean_name(e, c->title, sizeof(c->title));
        int lv = light_level(e);
        if (lv && e->dimmable) snprintf(c->big, sizeof(c->big), "%d%%", lv);
        else snprintf(c->bigt, sizeof(c->bigt), "%s", is(e->state, "off") ? "apagada" : is(e->state, "on") ? "acesa" : state_word(e->state));
        c->color = lv ? col : 0x8A94A6;
        snprintf(c->hint, sizeof(c->hint), "%s", e->dimmable ? "segure: intensidade" : "toque: liga/desliga");
        break;
    }
    case V_CLIMA: {
        if (!e) break;
        clean_name(e, nm, sizeof(nm));
        if (e->area[0] && strcmp(nm, e->area) && strcmp(e->name, e->area)) snprintf(c->kick, sizeof(c->kick), "%.20s · %.20s", e->area, nm);
        else snprintf(c->kick, sizeof(c->kick), "%s", e->area[0] ? e->area : nm);
        char b[16];
        if (e->has_n1) {
            dec1(e->n1, b, sizeof(b));
            snprintf(c->big, sizeof(c->big), "%.8s°", b);
        } else {
            snprintf(c->bigt, sizeof(c->bigt), "%.31s", nm);
        }
        climate_line(e, c->sub, sizeof(c->sub));
        /* the room's own thermometer, small, to check the air conditioner's reading */
        int t10, hum;
        if (ha_area_th(s_house, e->area_id, &t10, &hum) && (t10 != INT16_MIN || hum >= 0)) {
            char t[16] = "", u[12] = "";
            if (t10 != INT16_MIN) snprintf(t, sizeof(t), "%d,%d°", t10 / 10, abs(t10 % 10));
            if (hum >= 0) snprintf(u, sizeof(u), "%d%%", hum);
            snprintf(c->sub2, sizeof(c->sub2), "sensor %s%s%s", t, t[0] && u[0] ? " · " : "", u);
        }
        c->color = 0xF2F5FA;
        snprintf(c->hint, sizeof(c->hint), "segure: liga/desliga o cômodo");
        break;
    }
    case V_ENER:
        if (r) energy_center((epage_t)r->idx, c);
        break;
    case V_CAMS:
    case V_CAMFULL:
        break; /* the picture and its label (cam_render) */
    case V_SEC: {
        if (!e) break;
        clean_name(e, c->title, sizeof(c->title));
        snprintf(c->sub, sizeof(c->sub), "%s", state_word(e->state));
        c->color = s_items[t->sel].color;
        if (dom_is(e, "alarm_control_panel")) snprintf(c->hint, sizeof(c->hint), "toque: opções");
        else if (is(e->state, "opening") || is(e->state, "closing")) snprintf(c->hint, sizeof(c->hint), "toque: parar");
        else if (is(e->state, "locked") || is(e->state, "closed")) snprintf(c->hint, sizeof(c->hint), "segure: abrir");
        else snprintf(c->hint, sizeof(c->hint), "toque: %s", dom_is(e, "lock") ? "trancar" : "fechar");
        break;
    }
    case V_ALARM: {
        if (!r) break;
        const sec_action_t *o = &s_opts[r->idx];
        snprintf(c->kick, sizeof(c->kick), "Alarme");
        snprintf(c->title, sizeof(c->title), "%s", o->label);
        c->color = s_items[t->sel].color;
        snprintf(c->sub, sizeof(c->sub), "%s", o->pin ? "pede o PIN" : "um toque");
        snprintf(c->hint, sizeof(c->hint), "toque: confirmar");
        break;
    }
    case V_PIN: {
        snprintf(c->kick, sizeof(c->kick), "%s", s_pend.label);
        snprintf(c->big, sizeof(c->big), "%d", t->sel);
        int total = pin_length();
        size_t l = 0;
        for (int i = 0; i < total && l + 5 < sizeof(c->sub); i++)
            l += (size_t)snprintf(c->sub + l, sizeof(c->sub) - l, "%s", i < s_pin_len ? "\xE2\x80\xA2 " : "\xE2\x80\x93 ");
        snprintf(c->hint, sizeof(c->hint), "toque: confirma o dígito");
        break;
    }
    case V_IRR: {
        if (!r) break;
        c->color = s_items[t->sel].color;
        if (r->idx < 0) { /* the overview */
            snprintf(c->kick, sizeof(c->kick), "Irrigação");
            const char *z = irr_state("_rega_zona_ativa");
            bool on = z[0] && !is(z, "Nenhuma");
            snprintf(c->title, sizeof(c->title), "%s", on ? z : "Parada");
            const ha_irr_t *left = irr_find("_rega_tempo_restante_da_zona");
            if (on && left) {
                char m[12];
                dec1(strtof(left->state, NULL), m, sizeof(m));
                snprintf(c->sub, sizeof(c->sub), "faltam %s min", m);
            }
            char a[16], b[16];
            irr_level(irr_state("_cisterna_nivel_painel"), a, sizeof(a));
            irr_level(irr_state("_caixa_reserva_nivel_painel"), b, sizeof(b));
            snprintf(c->sub2, sizeof(c->sub2), "cist. %s · cx. %s", a, b);
            if (!is(irr_state("_agenda_ativa"), "on")) snprintf(c->hint, sizeof(c->hint), "agenda desligada");
            else snprintf(c->hint, sizeof(c->hint), "agenda %.5s%s", irr_state("_agenda_horario_1"),
                          is(irr_state("_agenda_pular_proxima_rega"), "on") ? " · pula" : "");
            break;
        }
        const ha_irr_t *x = &s_irr[r->idx];
        int k = irr_kind(x);
        if (k == IK_SCHED) snprintf(c->title, sizeof(c->title), "Agenda");
        else irr_name(x, c->title, sizeof(c->title));
        bool on = irr_on(x);
        switch (k) {
        case IK_ZONE: {
            snprintf(c->bigt, sizeof(c->bigt), "%s", on ? "regando" : "parada");
            const ha_irr_t *d = irr_duration(x);
            if (d) {
                float v = strtof(d->state, NULL);
                char m[12];
                if (v == (int)v) snprintf(m, sizeof(m), "%d", (int)v);
                else dec1(v, m, sizeof(m));
                snprintf(c->sub, sizeof(c->sub), "%s min por rega", m);
            }
            snprintf(c->hint, sizeof(c->hint), "%s", on ? "toque: parar" : "segure: regar (liga a bomba)");
            break;
        }
        case IK_CYCLE:
            snprintf(c->bigt, sizeof(c->bigt), "%s", on ? "rodando" : "parado");
            snprintf(c->sub, sizeof(c->sub), "todas as zonas");
            snprintf(c->hint, sizeof(c->hint), "%s", on ? "toque: parar" : "segure: começar");
            break;
        case IK_STOP:
            snprintf(c->sub, sizeof(c->sub), "desliga zonas, relés e bomba");
            snprintf(c->hint, sizeof(c->hint), "toque: parar tudo");
            break;
        case IK_SKIP:
        case IK_SCHED:
            snprintf(c->bigt, sizeof(c->bigt), "%s", on ? "sim" : "não");
            if (k == IK_SCHED) snprintf(c->sub, sizeof(c->sub), "horário %.5s", irr_state("_agenda_horario_1"));
            snprintf(c->hint, sizeof(c->hint), "toque: liga/desliga");
            break;
        case IK_RELAY:
            snprintf(c->kick, sizeof(c->kick), "relé direto");
            snprintf(c->bigt, sizeof(c->bigt), "%s", on ? "ligado" : "desligado");
            snprintf(c->hint, sizeof(c->hint), "%s", on ? "toque: desligar" : "segure: ligar");
            break;
        case IK_PUMP:
            snprintf(c->bigt, sizeof(c->bigt), "%s", on ? "ligada" : "desligada");
            break;
        default:
            snprintf(c->bigt, sizeof(c->bigt), "%.31s", x->state);
            break;
        }
        break;
    }
    case V_MEDIA:
    case V_UTIL: {
        if (!e) break;
        clean_name(e, c->title, sizeof(c->title));
        fmt_value(e, c->sub, sizeof(c->sub));
        c->color = s_items[t->sel].color;
        if (t->v == V_MEDIA) snprintf(c->hint, sizeof(c->hint), "toque: play/pausa · segure: volume");
        else if (dom_is(e, "sensor") || dom_is(e, "binary_sensor")) c->hint[0] = 0;
        else if (dom_is(e, "fan") || dom_is(e, "cover")) snprintf(c->hint, sizeof(c->hint), "segure: ajustar");
        else snprintf(c->hint, sizeof(c->hint), "toque: %s", dom_is(e, "script") || dom_is(e, "scene") ? "rodar" : dom_is(e, "button") || dom_is(e, "input_button") ? "apertar" : "liga/desliga");
        break;
    }
    case V_EDIT: {
        const ha_entity_t *x = ent(t->id);
        if (!x || !s_ed_kind) break;
        snprintf(c->kick, sizeof(c->kick), "%s", x->area);
        clean_name(x, c->title, sizeof(c->title));
        editor_value_text(c->big, sizeof(c->big));
        bool climate = dom_is(x, "climate");
        bool media = dom_is(x, "media_player");
        bool on = !is(x->state, "off") && !is(x->state, "unavailable");
        if (climate) {
            char b[16];
            if (x->has_n1) dec1(x->n1, b, sizeof(b)), snprintf(c->sub, sizeof(c->sub), "agora %s°", b);
            snprintf(c->chip, sizeof(c->chip), "%s", on ? state_word(x->state) : "Desligado");
            c->chip_on = on;
            *chip_color = climate_color(x);
            c->color = on ? 0xF2F5FA : 0x8A94A6;
            snprintf(c->hint, sizeof(c->hint), "toque no centro: %s", on ? "desliga" : "liga");
        } else if (media) {
            snprintf(c->sub, sizeof(c->sub), "%.24s · volume", state_word(x->state));
            snprintf(c->hint, sizeof(c->hint), "toque: play/pausa");
            c->color = 0xF2F5FA;
        } else {
            snprintf(c->sub, sizeof(c->sub), "%s", s_ed_v <= 0 && (s_ed_kind->unit[0] == '%') ? "desligado" : "");
            c->color = s_ed_v > 0 ? CATS[cat_of(x)].color : 0x8A94A6;
            snprintf(c->hint, sizeof(c->hint), "toque: liga/desliga");
        }
        break;
    }
    }
}

/* ------------------------------------------------------------ editor */

static const edit_kind_t ED_LIGHT = {0, 100, 5, "turn_on", "{\"brightness_pct\":%.0f}", "%", 1};
static const edit_kind_t ED_COVER = {0, 100, 10, "set_cover_position", "{\"position\":%.0f}", "%", 1};
static const edit_kind_t ED_FAN = {0, 100, 10, "set_percentage", "{\"percentage\":%.0f}", "%", 1};
static const edit_kind_t ED_CLIMATE = {16, 30, 0.5f, "set_temperature", "{\"temperature\":%.1f}", "°", 1};
static const edit_kind_t ED_VOLUME = {0, 100, 5, "volume_set", "{\"volume_level\":%.2f}", "%", 0.01f};

static const edit_kind_t *edit_kind(const ha_entity_t *e, float *v)
{
    bool on = is(e->state, "on");
    if (dom_is(e, "light")) {
        if (!e->dimmable) return NULL; /* on/off only: no brightness to edit */
        *v = on ? (e->has_n1 ? e->n1 : 100) : 0;
        return &ED_LIGHT;
    }
    if (dom_is(e, "cover") && e->has_n1 && !is_secure(e)) {
        *v = e->n1;
        return &ED_COVER;
    }
    if (dom_is(e, "fan")) {
        *v = on ? (e->has_n1 ? e->n1 : 100) : 0;
        return &ED_FAN;
    }
    if (dom_is(e, "climate")) {
        *v = e->has_n2 ? e->n2 : 22;
        return &ED_CLIMATE;
    }
    if (dom_is(e, "media_player")) {
        *v = e->has_n1 ? e->n1 : 0;
        return &ED_VOLUME;
    }
    return NULL;
}

static void editor_value_text(char *big, size_t n)
{
    if (!s_ed_kind) {
        big[0] = 0;
        return;
    }
    if (s_ed_kind->step < 1) {
        char b[16];
        dec1(s_ed_v, b, sizeof(b));
        snprintf(big, n, "%s%s", b, s_ed_kind->unit);
    } else {
        snprintf(big, n, "%d%s", (int)lroundf(s_ed_v), s_ed_kind->unit);
    }
}

static void editor_send(void)
{
    if (!s_ed_dirty_us || !s_ed_kind || s_depth < 1 || top()->v != V_EDIT) return;
    s_ed_dirty_us = 0;
    s_ed_sent_us = esp_timer_get_time();
    const ha_entity_t *e = ent(top()->id);
    if (!e) return;
    const edit_kind_t *k = s_ed_kind;
    char d[24];
    domain_of(e->id, d, sizeof(d));
    if ((k == &ED_LIGHT || k == &ED_FAN) && s_ed_v <= 0) {
        ha_call(s_house, d, "turn_off", e->id, "");
        return;
    }
    char data[64];
    snprintf(data, sizeof(data), k->fmt_data, s_ed_v * k->scale);
    ha_call(s_house, d, k->service, e->id, data);
}

static void render(void);

static void editor_set(float v, bool from_arc)
{
    const edit_kind_t *k = s_ed_kind;
    if (!k) return;
    if (v < k->min) v = k->min;
    if (v > k->max) v = k->max;
    if (v == s_ed_v) return;
    s_ed_v = v;
    s_ed_dirty_us = esp_timer_get_time();
    dial_haptic_play(DIAL_HAPTIC_TICK);
    if (!from_arc) lv_arc_set_value(s_arc, (int32_t)lroundf((s_ed_v - k->min) / k->step));
    render();
}

static void arc_cb(lv_event_t *e)
{
    if (s_ed_kind) editor_set(s_ed_kind->min + lv_arc_get_value(s_arc) * s_ed_kind->step, true);
}

/* the entity changed in HA and nothing is pending here: follow it */
static void editor_sync(void)
{
    const ha_entity_t *e = ent(top()->id);
    if (!e || s_ed_dirty_us || esp_timer_get_time() - s_ed_sent_us < 1500000) return;
    float v;
    const edit_kind_t *k = edit_kind(e, &v);
    if (k != s_ed_kind) return;
    if (v != s_ed_v) {
        s_ed_v = v;
        lv_arc_set_value(s_arc, (int32_t)lroundf((v - k->min) / k->step));
    }
}

static void editor_prepare(const ha_entity_t *e)
{
    float v;
    s_ed_kind = edit_kind(e, &v);
    s_ed_v = v;
    s_ed_dirty_us = s_ed_sent_us = 0;
    if (!s_ed_kind) return;
    const edit_kind_t *k = s_ed_kind;
    lv_arc_set_range(s_arc, 0, (int32_t)lroundf((k->max - k->min) / k->step));
    lv_arc_set_value(s_arc, (int32_t)lroundf((v - k->min) / k->step));
    lv_obj_set_style_arc_color(s_arc, lv_color_hex(dom_is(e, "climate") ? 0x4AA3FF : CATS[cat_of(e)].color),
                               LV_PART_INDICATOR);
}

/* ------------------------------------------------------------ navigation */

/* ------------------------------------------------------------ cameras */

static bool cam_view(view_t v)
{
    return v == V_CAMS || v == V_CAMFULL;
}

/* the picture centred, moved by the pan (kept inside the window) */
static void cam_place(void)
{
    int bw = lv_obj_get_width(s_cam_box), bh = lv_obj_get_height(s_cam_box);
    /* zoom: the frame on screen drawn at 2x (no new, bigger download) */
    int z = s_cam_zoom ? 2 : 1;
    lv_image_set_scale(s_cam_img, s_cam_zoom ? 512 : 256);
    int mx = s_cam_frame.w * z > bw ? (s_cam_frame.w * z - bw) / 2 : 0;
    int my = s_cam_frame.h * z > bh ? (s_cam_frame.h * z - bh) / 2 : 0;
    if (!s_cam_zoom) s_cam_ox = s_cam_oy = 0;
    s_cam_ox = s_cam_ox < -mx ? -mx : s_cam_ox > mx ? mx : s_cam_ox;
    s_cam_oy = s_cam_oy < -my ? -my : s_cam_oy > my ? my : s_cam_oy;
    lv_obj_align(s_cam_img, LV_ALIGN_CENTER, s_cam_ox, s_cam_oy);
}

/* moved only when it really moves: a restyle restarts its scroll */
static void cam_label_at(int w, int y)
{
    static int last_w = -1, last_y = -1;
    if (w == last_w && y == last_y && lv_obj_get_width(s_cam_lbl) == w) return;
    last_w = w, last_y = y;
    lv_obj_set_width(s_cam_lbl, w);
    lv_obj_align(s_cam_lbl, LV_ALIGN_CENTER, 0, y);
}

/* the window follows the ring: bigger once it collapses to a line */
static void cam_size(void)
{
    if (!s_cam_box || lv_obj_is_hidden(s_cam_box) || top()->v != V_CAMS) return;
    int t = ring_amount();
    int d = CAM_BIG + (RING_CORE * 2 - CAM_BIG) * t / 1000;
    if (lv_obj_get_width(s_cam_box) == d) return;
    lv_obj_set_size(s_cam_box, d, d);
    lv_obj_center(s_cam_box);
    cam_label_at(136, d / 2 - 30);
    if (s_cam_frame.px) cam_place();
}

static void do_tap(void);
static int s_cam_moved; /* how far this press dragged: a drag is not a tap */

static void cam_drag_ev(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    lv_indev_t *in = lv_indev_active();
    if (!in) return;
    if (code == LV_EVENT_PRESSED) {
        s_cam_moved = 0;
    } else if (code == LV_EVENT_PRESSING) {
        lv_point_t v;
        lv_indev_get_vect(in, &v);
        s_cam_moved += abs(v.x) + abs(v.y);
        s_cam_ox += v.x;
        s_cam_oy += v.y;
        cam_place();
    } else if (code == LV_EVENT_SHORT_CLICKED && s_cam_moved < 12) {
        do_tap(); /* back to the whole picture */
    }
}

static void cam_show_frame(void)
{
    if (!s_cam_frame.px) {
        lv_obj_set_hidden(s_cam_img, true);
        return;
    }
    s_cam_di ^= 1;
    lv_image_dsc_t *d = &s_cam_dsc[s_cam_di];
    memset(d, 0, sizeof(*d));
    d->header.magic = LV_IMAGE_HEADER_MAGIC;
    d->header.cf = LV_COLOR_FORMAT_RGB565;
    d->header.w = s_cam_frame.w;
    d->header.h = s_cam_frame.h;
    d->header.stride = s_cam_frame.w * 2;
    d->data_size = (uint32_t)s_cam_frame.w * s_cam_frame.h * 2;
    d->data = s_cam_frame.px;
    lv_image_set_src(s_cam_img, d);
    cam_place();
    lv_obj_set_hidden(s_cam_img, false);
}

static void cam_drop_frame(void)
{
    lv_image_set_src(s_cam_img, NULL);
    free(s_cam_frame.px);
    memset(&s_cam_frame, 0, sizeof(s_cam_frame));
    lv_obj_set_hidden(s_cam_img, true);
}

static void cam_off(void)
{
    if (!s_cam_on) return;
    s_cam_on = false;
    cam_stop();
    cam_drop_frame();
    lv_obj_set_hidden(s_cam_box, true);
    lv_obj_set_hidden(s_cam_lbl, true);
}

static const ha_camera_t *cam_sel(void)
{
    level_t *t = top();
    return t->sel >= 0 && t->sel < s_n_cams ? &s_cams[t->sel] : NULL;
}

/* One line under the picture: the name; "carregando" or the error only
 * while there is no picture; a picture that stopped says how old it is. */
static void cam_label(void)
{
    const ha_camera_t *c = cam_sel();
    if (!c) return;
    char m[96];
    bool shown = s_cam_frame.px && !strcmp(s_cam_frame.id, c->id) && s_cam_frame.house == s_house;
    int age = shown ? (int)((esp_timer_get_time() - s_cam_frame.at_us) / 1000000) : 0;
    if (!shown) {
        char err[48];
        cam_error(err, sizeof(err));
        snprintf(m, sizeof(m), "%.24s · %.40s", c->name, err[0] ? err : "carregando…");
    } else if (age >= 10) {
        if (age < 120) snprintf(m, sizeof(m), "%.28s · há %d s", c->name, age);
        else snprintf(m, sizeof(m), "%.28s · há %d min", c->name, age / 60);
    } else {
        snprintf(m, sizeof(m), "%.40s", c->name);
    }
    if (strcmp(lv_label_get_text(s_cam_lbl), m)) lv_label_set_text(s_cam_lbl, m);
}

/* the window: inside the ring, or the whole screen */
static void cam_render(void)
{
    level_t *t = top();
    if (!cam_view(t->v)) {
        cam_off();
        return;
    }
    bool full = t->v == V_CAMFULL;
    if (!full) s_cam_zoom = false;
    int d = full ? DIAL_LCD_W : CAM_BIG + (RING_CORE * 2 - CAM_BIG) * ring_amount() / 1000;
    lv_obj_set_size(s_cam_box, d, d);
    lv_obj_center(s_cam_box);
    lv_obj_set_hidden(s_cam_box, false);
    lv_obj_set_hidden(s_cam_lbl, s_cam_zoom);
    cam_label_at(full ? 220 : 136, full ? 132 : d / 2 - 30);
    /* zoomed: the window takes the touch (drag = pan, tap = whole picture), the swipe back included */
    lv_obj_set_clickable(s_cam_box, s_cam_zoom);
    lv_obj_set_gesture_bubble(s_cam_box, !s_cam_zoom);
    if (s_cam_frame.px) cam_place();
    if (!s_cam_on) {
        s_cam_on = true;
        cam_start(s_house);
    }
    const ha_camera_t *c = cam_sel();
    /* never leave another camera's (or house's) picture up while this one loads */
    if (s_cam_frame.px && (!c || strcmp(s_cam_frame.id, c->id) || s_cam_frame.house != s_house)) cam_drop_frame();
    /* HA scales the snapshot down to about this width; 16:9 fills the circle's height */
    cam_set(c ? c->id : "", full ? 640 : (CAM_BIG * 16 / 9 + 15) / 16 * 16);
    cam_label();
}

static void cam_poll(void)
{
    if (!s_cam_on || !s_depth) return;
    cam_frame_t f;
    if (cam_take(&f)) {
        const ha_camera_t *c = cam_sel();
        if (c && !strcmp(f.id, c->id) && f.house == s_house) {
            uint8_t *old = s_cam_frame.px;
            s_cam_frame = f;
            cam_show_frame(); /* points the image at the new frame before the old one goes */
            free(old);
        } else {
            free(f.px); /* a camera no longer in focus */
        }
    }
    cam_label();
}

/* What item i is, independent of its position in the ring. */
static void item_key(int i, char *out, size_t n)
{
    if (i < 0 || i >= s_n_items) {
        out[0] = 0;
        return;
    }
    const ref_t *r = &s_refs[i];
    if (r->kind == R_ENT) snprintf(out, n, "e:%s", s_ent[r->idx].id);
    else if (r->kind == R_ROOM) snprintf(out, n, "r:%s", s_rooms[r->idx].ids[0]);
    else snprintf(out, n, "%d:%d", r->kind, r->idx);
}

static void render(void)
{
    if (!s_depth) return;
    level_t *t = top();
    ring_mode_t m = items_for(t);
    ring_set(m, s_items, s_n_items);
    ring_set_pinned(t->v == V_PIN); /* the PIN's digits are the keypad: always open */
    if (!s_sel_moved && t->key[0]) {
        /* the list may have been rebuilt: stay on the same thing, not the same position */
        char k[72];
        for (int i = 0; i < s_n_items; i++) {
            item_key(i, k, sizeof(k));
            if (!strcmp(k, t->key)) {
                t->sel = i;
                break;
            }
        }
    }
    s_sel_moved = false;
    if (t->sel >= s_n_items) t->sel = s_n_items ? s_n_items - 1 : 0;
    if (t->sel < 0) t->sel = 0;
    item_key(t->sel, t->key, sizeof(t->key));
    ring_set_sel(t->sel);
    bool edit = t->v == V_EDIT;
    /* a value (light %, setpoint): no coast; the PIN: one digit per detent */
    dial_ui_set_knob_mode(t->v == V_PIN ? KD_PRECISE : edit ? KD_VALUE : KD_FREE);
    lv_obj_set_hidden(s_arc, !edit);
    if (edit) {
        const ha_entity_t *e = ent(t->id);
        bool on = e && !is(e->state, "off") && !is(e->state, "unavailable");
        if (e && dom_is(e, "climate"))
            lv_obj_set_style_arc_color(s_arc, lv_color_hex(on ? climate_color(e) : C_OFF), LV_PART_INDICATOR);
    }
    center_t c;
    uint32_t chip_color;
    center_for(t, &c, &chip_color);
    center_apply(&c, chip_color);
    cam_render();
}

static void push(view_t v, int room, const char *id)
{
    if (s_depth >= DEPTH) return;
    dial_ui_knob_stop(); /* a new level: the old list's coast must not scroll it */
    level_t *l = &s_st[s_depth++];
    memset(l, 0, sizeof(*l));
    l->v = v;
    l->room = room;
    if (id) snprintf(l->id, sizeof(l->id), "%s", id);
    if (v == V_CAMFULL && s_depth >= 2) { /* the camera in focus */
        l->sel = s_st[s_depth - 2].sel;
        memcpy(l->key, s_st[s_depth - 2].key, sizeof(l->key));
    }
    dial_haptic_play(DIAL_HAPTIC_CLICK);
    if (v == V_LIGHTS) {
        if (room < 0) ha_watch_lights(s_house, NULL, 0);
        else ha_watch_lights(s_house, s_rooms[room].ids, s_rooms[room].nids);
    }
    if (v == V_EDIT) {
        const ha_entity_t *e = ent(l->id);
        if (e) editor_prepare(e);
    }
    render();
}

static void pop(void)
{
    if (s_depth <= 1) return;
    level_t *t = top();
    if (t->v == V_EDIT) {
        editor_send();
        s_ed_kind = NULL;
    }
    if (t->v == V_LIGHTS) ha_unwatch(s_house);
    if (t->v == V_CAMFULL) s_cam_zoom = false;
    if (t->v == V_CAMFULL && s_depth >= 2) { /* back on the ring at that camera */
        s_st[s_depth - 2].sel = t->sel;
        memcpy(s_st[s_depth - 2].key, t->key, sizeof(t->key));
    }
    if (t->v == V_PIN) {
        memset(s_pin_buf, 0, sizeof(s_pin_buf));
        s_pin_len = 0;
    }
    dial_ui_knob_stop();
    s_depth--;
    render();
}

static void pop_to(view_t v)
{
    while (s_depth > 1 && top()->v != v) pop();
}

/* ------------------------------------------------------------ security */

static void opt_add(const char *label, const char *service, bool pin)
{
    if (s_n_opts < 4) s_opts[s_n_opts++] = (sec_action_t){label, service, pin};
}

static void run_pending(const char *pin)
{
    /* prepared for this entity, in this state, in this HA session: or nothing */
    const ha_entity_t *e = ent(s_pend.id);
    if (!ha_synced(s_house) || ha_epoch(s_house) != s_pend.epoch || !e || strcmp(e->state, s_pend.state)) {
        dial_haptic_play(DIAL_HAPTIC_BUZZ);
        ui_toast("O estado mudou: nada foi feito");
        return;
    }
    char data[40] = "";
    if (pin && s_pend.code) snprintf(data, sizeof(data), "{\"code\":\"%s\"}", pin);
    if (ha_call(s_house, s_pend.domain, s_pend.service, s_pend.id, data) == ESP_OK) {
        dial_haptic_play(DIAL_HAPTIC_SOFT);
        ui_toast(s_pend.label);
    } else {
        ui_toast("Fila cheia, tente de novo");
    }
}

/* the Dial PIN: always for disarming; for the rest only when HA wants a code */
static void secure_run(const ha_entity_t *e, const char *service, const char *label, bool pin)
{
    if (!need_sync()) return;
    s_pend.epoch = ha_epoch(s_house);
    snprintf(s_pend.state, sizeof(s_pend.state), "%s", e->state);
    snprintf(s_pend.id, sizeof(s_pend.id), "%s", e->id);
    domain_of(e->id, s_pend.domain, sizeof(s_pend.domain));
    snprintf(s_pend.service, sizeof(s_pend.service), "%s", service);
    snprintf(s_pend.label, sizeof(s_pend.label), "%s", label);
    s_pend.code = e->needs_code;
    if (!pin && !e->needs_code) {
        if (is(e->state, "unavailable")) {
            ui_toast("Indisponível no HA");
            return;
        }
        run_pending(NULL);
        pop_to(V_SEC);
        return;
    }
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
    memset(s_pin_buf, 0, sizeof(s_pin_buf));
    s_pin_len = 0;
    push(V_PIN, 0, NULL);
}

static void pin_digit(int d)
{
    if (s_pin_len >= (int)sizeof(s_pin_buf) - 1) return;
    s_pin_buf[s_pin_len++] = (char)('0' + d);
    s_pin_buf[s_pin_len] = 0;
    dial_haptic_play(DIAL_HAPTIC_CLICK);
    if (s_pin_len < pin_length()) {
        render();
        return;
    }
    pin_result_t r = pin_check(s_pin_buf);
    if (r == PIN_OK) {
        char pin[8];
        memcpy(pin, s_pin_buf, sizeof(pin));
        memset(s_pin_buf, 0, sizeof(s_pin_buf));
        s_pin_len = 0;
        run_pending(pin);
        memset(pin, 0, sizeof(pin));
        pop_to(V_SEC);
        return;
    }
    dial_haptic_play(DIAL_HAPTIC_BUZZ);
    memset(s_pin_buf, 0, sizeof(s_pin_buf));
    s_pin_len = 0;
    if (r == PIN_LOCKED) {
        char m[48];
        snprintf(m, sizeof(m), "Bloqueado por %d min", (pin_locked_seconds() + 59) / 60);
        ui_toast(m);
        pop_to(V_SEC);
        return;
    }
    ui_toast("PIN errado");
    render();
}

static void alarm_open(const ha_entity_t *e)
{
    if (!need_sync()) return;
    if (is(e->state, "unavailable") || is(e->state, "unknown") || !e->state[0]) {
        /* never assume armed or disarmed */
        dial_haptic_play(DIAL_HAPTIC_BUZZ);
        ui_toast("Alarme sem estado no HA");
        return;
    }
    snprintf(s_alarm_state, sizeof(s_alarm_state), "%s", e->state);
    s_n_opts = 0;
    if (is(e->state, "disarmed")) {
        uint32_t f = e->features & (1 | 2 | 4 | 32);
        if (!f) f = 1 | 2; /* the panel reports no arming mode: offer the usual two */
        if (f & 1) opt_add("Armar casa", "alarm_arm_home", false);
        if (f & 2) opt_add("Armar fora", "alarm_arm_away", false);
        if (f & 4) opt_add("Armar noite", "alarm_arm_night", false);
        if (f & 32) opt_add("Armar férias", "alarm_arm_vacation", false);
    } else {
        opt_add("Desarmar", "alarm_disarm", true);
    }
    push(V_ALARM, 0, e->id);
}

/* tap on a gate/lock/alarm: alarm options, close, lock or stop; opening is a hold */
static void sec_tap(const ha_entity_t *e)
{
    const char *s = e->state;
    if (dom_is(e, "alarm_control_panel")) {
        alarm_open(e);
    } else if (is(s, "opening") || is(s, "closing")) {
        if (dom_is(e, "cover")) secure_run(e, "stop_cover", "Parar", false);
    } else if (is(s, "locked") || is(s, "closed")) {
        dial_haptic_play(DIAL_HAPTIC_SOFT);
        ui_toast("Segure para abrir");
    } else if (dom_is(e, "lock")) {
        secure_run(e, "lock", "Trancar", false);
    } else {
        secure_run(e, "close_cover", "Fechar", false);
    }
}

static void sec_hold(const ha_entity_t *e)
{
    if (dom_is(e, "alarm_control_panel")) {
        alarm_open(e);
    } else if (dom_is(e, "lock")) {
        if (is(e->state, "locked") || is(e->state, "locking")) secure_run(e, "unlock", "Abrindo", false);
        else secure_run(e, "lock", "Trancar", false);
    } else if (!is(e->state, "open")) {
        secure_run(e, "open_cover", "Abrindo", false);
    }
}

/* ------------------------------------------------------------ actions */

static void climate_power(const ha_entity_t *e, bool on)
{
    if (!need_sync()) return;
    if (on) {
        if (e->features & 128) call_ent(e, "turn_on", "");
        else call_ent(e, "set_hvac_mode", (e->modes & HA_MODE_COOL) || !e->modes ? "{\"hvac_mode\":\"cool\"}" : "{\"hvac_mode\":\"auto\"}");
    } else {
        if (e->features & 256) call_ent(e, "turn_off", "");
        else call_ent(e, "set_hvac_mode", "{\"hvac_mode\":\"off\"}");
    }
}

static void climate_next_mode(const ha_entity_t *e)
{
    if (!need_sync()) return;
    static const struct {
        uint8_t bit;
        const char *name;
    } order[] = {{HA_MODE_COOL, "cool"}, {HA_MODE_DRY, "dry"}, {HA_MODE_FAN, "fan_only"},
                 {HA_MODE_HEAT, "heat"}, {HA_MODE_HEAT_COOL, "heat_cool"}, {HA_MODE_AUTO, "auto"}};
    const int n = sizeof(order) / sizeof(order[0]);
    uint8_t modes = e->modes ? e->modes : (HA_MODE_COOL | HA_MODE_DRY | HA_MODE_FAN | HA_MODE_HEAT | HA_MODE_AUTO);
    int cur = -1;
    for (int i = 0; i < n; i++) {
        if (is(e->state, order[i].name)) cur = i;
    }
    for (int k = 1; k <= n; k++) {
        int i = (cur + k + n) % n;
        if (modes & order[i].bit) {
            char data[48];
            snprintf(data, sizeof(data), "{\"hvac_mode\":\"%s\"}", order[i].name);
            if (call_ent(e, "set_hvac_mode", data)) ui_toast(state_word(order[i].name));
            return;
        }
    }
}

/* Utilidades / Mídia: the main action of one entity */
static void act(const ha_entity_t *e)
{
    char d[24];
    domain_of(e->id, d, sizeof(d));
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
    }
    if (!svc) {
        dial_haptic_play(DIAL_HAPTIC_SOFT);
        return;
    }
    call_ent(e, svc, "");
}

static void enter_cat(cat_t c)
{
    switch (c) {
    case CAT_LUZ: push(V_ROOMS, 0, NULL); break;
    case CAT_CLIMA: push(V_CLIMA, 0, NULL); break;
    case CAT_ENER: push(V_ENER, 0, NULL); break;
    case CAT_CAM: push(V_CAMS, 0, NULL); break;
    case CAT_SEG: push(V_SEC, 0, NULL); break;
    case CAT_UTIL: push(V_UTIL, 0, NULL); break;
    case CAT_IRR: push(V_IRR, 0, NULL); break;
    case CAT_MIDIA:
        if (count_cat(CAT_MIDIA) == 1) {
            for (int i = 0; i < s_n_ent; i++) {
                if (s_ent[i].in_panel && cat_of(&s_ent[i]) == CAT_MIDIA) {
                    push(V_EDIT, 0, s_ent[i].id);
                    return;
                }
            }
        }
        push(V_MEDIA, 0, NULL);
        break;
    default:
        break;
    }
}

static bool has_hold(void)
{
    level_t *t = top();
    const ref_t *r = t->sel < s_n_items ? &s_refs[t->sel] : NULL;
    switch (t->v) {
    case V_ROOMS:
        /* a room: its lights; a single light: an editor only if it dims */
        return r != NULL && (r->kind != R_ENT || s_ent[r->idx].dimmable);
    case V_LIGHTS:
        return r != NULL && r->kind == R_ENT && s_ent[r->idx].dimmable; /* on/off only: the tap is all */
    case V_CLIMA:
        return r != NULL;
    case V_SEC: {
        const ha_entity_t *e = sel_ent();
        return e && (is(e->state, "locked") || is(e->state, "closed") || dom_is(e, "alarm_control_panel"));
    }
    case V_MEDIA:
    case V_UTIL: {
        const ha_entity_t *e = sel_ent();
        float v;
        return e && edit_kind(e, &v);
    }
    case V_IRR: {
        /* turning water or a relay on is a hold (the pump starts); off is a tap */
        if (!r || r->kind != R_IRR || r->idx < 0) return false;
        int k = irr_kind(&s_irr[r->idx]);
        return (k == IK_ZONE || k == IK_CYCLE || k == IK_RELAY) && !irr_on(&s_irr[r->idx]);
    }
    default:
        return false;
    }
}

static void do_tap(void)
{
    level_t *t = top();
    const ref_t *r = t->sel < s_n_items ? &s_refs[t->sel] : NULL;
    const ha_entity_t *e = r && r->kind == R_ENT ? &s_ent[r->idx] : NULL;
    switch (t->v) {
    case V_ENER:
        break;
    case V_CAMS:
        if (r) push(V_CAMFULL, 0, NULL);
        break;
    case V_CAMFULL: /* the whole picture <-> zoomed in (drag to look around) */
        s_cam_zoom = !s_cam_zoom;
        s_cam_ox = s_cam_oy = 0;
        dial_haptic_play(DIAL_HAPTIC_CLICK);
        cam_render();
        break;
    case V_HOME:
        if (r) enter_cat((cat_t)r->idx);
        break;
    case V_ROOMS:
        if (!r) break;
        if (r->kind == R_ALL) {
            int on, ron;
            lights_total(&on, &ron);
            if (!on) {
                ui_toast("Já está tudo apagado");
                break;
            }
            if (!need_sync()) break;
            /* the lights on in the rooms listed here, by name: no "all", no groups */
            const char *csv[HA_MAX_ROOMS] = {0}, *areas[HA_MAX_ROOMS] = {0};
            int nc = 0, na = 0;
            for (int i = 0; i < s_n_ha_rooms; i++) {
                const ha_room_t *h = &s_ha_rooms[i];
                if (!h->on) continue;
                if (h->partial) areas[na++] = h->area_id;
                else csv[nc++] = h->ids_on;
            }
            int n = lights_call("turn_off", csv, nc);
            if (na) call_areas("light", "turn_off", areas, na);
            if (n || na) {
                dial_haptic_play(DIAL_HAPTIC_CLICK);
                char m[40];
                snprintf(m, sizeof(m), "Apagando %d luz%s", on, on > 1 ? "es" : "");
                ui_toast(m);
            }
        } else if (r->kind == R_ROOM) {
            if (!need_sync()) break;
            const room_t *rm = &s_rooms[r->idx];
            room_lights(rm, rm->on > 0);
        } else if (e) {
            call_ent(e, "toggle", "");
        }
        break;
    case V_LIGHTS:
        if (e) call_ent(e, "toggle", "");
        break;
    case V_CLIMA:
        if (e) push(V_EDIT, 0, e->id);
        break;
    case V_SEC:
        if (e) sec_tap(e);
        break;
    case V_ALARM: {
        const ha_entity_t *a = ent(t->id);
        if (!r || !a) break;
        const sec_action_t *o = &s_opts[r->idx];
        secure_run(a, o->service, o->label, o->pin);
        break;
    }
    case V_PIN:
        pin_digit(t->sel);
        break;
    case V_MEDIA:
    case V_UTIL:
        if (e) act(e);
        break;
    case V_IRR: {
        if (!r || r->kind != R_IRR || r->idx < 0) break;
        const ha_irr_t *x = &s_irr[r->idx];
        int k = irr_kind(x);
        if (is(x->state, "unavailable")) {
            ui_toast("Indisponível no HA");
            break;
        }
        if (k == IK_STOP) call("button", "press", x->id, "");
        else if (k == IK_SKIP || k == IK_SCHED) call("switch", "toggle", x->id, "");
        else if ((k == IK_ZONE || k == IK_CYCLE || k == IK_RELAY) && irr_on(x)) call("switch", "turn_off", x->id, "");
        else if (k == IK_ZONE || k == IK_CYCLE || k == IK_RELAY) ui_toast("Segure para ligar");
        break;
    }
    case V_EDIT: {
        const ha_entity_t *x = ent(t->id);
        if (!x) break;
        bool on = !is(x->state, "off") && !is(x->state, "unavailable");
        if (dom_is(x, "climate")) climate_power(x, !on);
        else if (dom_is(x, "media_player")) call_ent(x, "media_play_pause", "");
        else if (dom_is(x, "cover")) call_ent(x, is(x->state, "opening") || is(x->state, "closing") ? "stop_cover" : "toggle", "");
        else call_ent(x, "toggle", "");
        s_ed_dirty_us = 0;
        s_ed_sent_us = esp_timer_get_time();
        break;
    }
    }
}

static void do_hold(void)
{
    level_t *t = top();
    const ref_t *r = t->sel < s_n_items ? &s_refs[t->sel] : NULL;
    const ha_entity_t *e = r && r->kind == R_ENT ? &s_ent[r->idx] : NULL;
    switch (t->v) {
    case V_ROOMS:
        if (!r) break;
        if (r->kind == R_ALL) push(V_LIGHTS, -1, NULL);
        else if (r->kind == R_ROOM) push(V_LIGHTS, r->idx, NULL);
        else if (e && e->dimmable) push(V_EDIT, 0, e->id);
        break;
    case V_LIGHTS:
        if (e && e->dimmable) push(V_EDIT, 0, e->id);
        break;
    case V_CLIMA: {
        if (!e) break;
        if (!e->area_id[0]) {
            climate_power(e, is(e->state, "off"));
            break;
        }
        bool any = false;
        int n = 0;
        for (int i = 0; i < s_n_ent; i++) {
            const ha_entity_t *x = &s_ent[i];
            if (!x->in_panel || cat_of(x) != CAT_CLIMA || strcmp(x->area_id, e->area_id)) continue;
            n++;
            any |= !is(x->state, "off") && !is(x->state, "unavailable");
        }
        if (!need_sync()) break;
        const char *ids[1] = {e->area_id};
        if (call_areas("climate", any ? "turn_off" : "turn_on", ids, 1)) {
            char m[64];
            snprintf(m, sizeof(m), "%.30s: %s%s", e->area, any ? "desligando" : "ligando", n > 1 ? " todos" : "");
            ui_toast(m);
        }
        break;
    }
    case V_SEC:
        if (e) sec_hold(e);
        break;
    case V_MEDIA:
    case V_UTIL:
        if (e) push(V_EDIT, 0, e->id);
        break;
    case V_IRR:
        if (r && r->kind == R_IRR && r->idx >= 0 && !irr_on(&s_irr[r->idx])) call("switch", "turn_on", s_irr[r->idx].id, "");
        break;
    default:
        break;
    }
}

static void tap_item(int i, bool act)
{
    level_t *t = top();
    if (i < 0 || i >= s_n_items) return;
    bool slices = t->v == V_HOME || t->v == V_PIN || t->v == V_ALARM;
    if (t->v == V_ENER) slices = false; /* a page: the tap only shows it */
    if (i != t->sel) {
        t->sel = i;
        s_sel_moved = true;
        dial_haptic_play(DIAL_HAPTIC_TICK);
        render();
    }
    if (slices && act) do_tap(); /* big wedges: a tap on one acts on it (the ring open) */
}

/* ------------------------------------------------------------ input */

static void hold_exec(void *obj, int32_t v)
{
    lv_arc_set_value(obj, v);
}

static void hold_start(void)
{
    lv_arc_set_value(s_hold, 0);
    lv_obj_set_hidden(s_hold, false);
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, s_hold);
    lv_anim_set_exec_cb(&a, hold_exec);
    lv_anim_set_values(&a, 0, 100);
    lv_anim_set_duration(&a, 400); /* LVGL's long press time */
    lv_anim_start(&a);
}

static void hold_stop(void)
{
    lv_anim_delete(s_hold, hold_exec);
    lv_obj_set_hidden(s_hold, true);
}

/* The item under the press is still the one there now (the list may have
 * been rebuilt while the finger was down): else the gesture is dropped. */
static bool press_same(int hit)
{
    char k[72];
    item_key(hit == RING_HIT_CENTER ? top()->sel : hit, k, sizeof(k));
    if (!strcmp(k, s_press_key)) return true;
    dial_haptic_play(DIAL_HAPTIC_BUZZ);
    ui_toast("A lista mudou: toque de novo");
    return false;
}

static void ring_ev(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    lv_indev_t *in = lv_indev_active();
    if (!in) return;
    lv_point_t p;
    lv_indev_get_point(in, &p);
    int hit = ring_hit(&p);
    switch (code) {
    case LV_EVENT_PRESSED:
        s_press_open = ring_open(); /* a collapsed ring: a tap on an item only opens it */
        ring_touch();
        s_press_hit = hit;
        item_key(hit == RING_HIT_CENTER ? top()->sel : hit, s_press_key, sizeof(s_press_key));
        if (hit == RING_HIT_CENTER && has_hold()) hold_start();
        break;
    case LV_EVENT_RELEASED:
    case LV_EVENT_PRESS_LOST:
        hold_stop();
        break;
    case LV_EVENT_SHORT_CLICKED:
        if (lv_indev_get_gesture_dir(in) != LV_DIR_NONE) break; /* a swipe (back), not a tap */
        if (!press_same(s_press_hit)) break;
        if (hit == RING_HIT_CENTER && s_press_hit == RING_HIT_CENTER) do_tap();
        else if (hit >= 0 && hit == s_press_hit) tap_item(hit, s_press_open);
        break;
    case LV_EVENT_LONG_PRESSED:
        hold_stop();
        if (!press_same(s_press_hit)) {
            lv_indev_wait_release(in);
            break;
        }
        if (s_press_hit >= 0 && hit == s_press_hit && top()->v != V_HOME && top()->v != V_PIN && top()->v != V_ALARM) {
            top()->sel = s_press_hit; /* hold on a segment: that item's hold */
            s_sel_moved = true;
            render();
        }
        if (s_press_hit == RING_HIT_CENTER || (s_press_hit >= 0 && hit == s_press_hit && s_press_open)) {
            if (has_hold()) do_hold();
        }
        lv_indev_wait_release(in); /* no click after the long press */
        break;
    default:
        break;
    }
}

static void chip_cb(lv_event_t *e)
{
    level_t *t = top();
    if (t->v == V_EDIT) {
        const ha_entity_t *x = ent(t->id);
        if (x && dom_is(x, "climate")) {
            if (is(x->state, "off")) climate_power(x, true);
            else climate_next_mode(x);
        }
        return;
    }
    do_tap();
}

static void on_knob(int steps)
{
    if (!s_depth) return;
    level_t *t = top();
    if (t->v == V_EDIT) {
        if (s_ed_kind) editor_set(s_ed_v + steps * s_ed_kind->step, false);
        return;
    }
    if (!s_n_items) return;
    ring_touch(); /* a collapsed ring opens and the step still counts */
    int s = t->sel + steps;
    if (t->v == V_PIN) s = ((s % 10) + 10) % 10; /* digits go round */
    if (s < 0) s = 0;
    if (s >= s_n_items) s = s_n_items - 1;
    if (s == t->sel) return; /* end stop */
    t->sel = s;
    s_sel_moved = true;
    dial_haptic_play(DIAL_HAPTIC_TICK);
    render();
}

static bool on_back(void)
{
    if (!s_depth) return false;
    if (top()->v == V_PIN && s_pin_len) {
        s_pin_buf[--s_pin_len] = 0; /* back = erase a digit */
        render();
        return true;
    }
    if (s_depth <= 1) return false;
    pop();
    return true;
}

/* ------------------------------------------------------------ refresh */

static void reload(void)
{
    s_n_ent = ha_entities(s_house, s_ent, HA_MAX_ENT);
    build_rooms();
    ha_energy(s_house, &s_en);
    s_n_cams = ha_cameras(s_house, s_cams, HA_MAX_CAMS);
    s_n_irr = ha_irrigation(s_house, s_irr, HA_MAX_IRR);
}

/* Screen dark for a minute: let the house go (the Wi-Fi and HA rest); the
 * camera stops at once. Lit again: connect again. */
#define CASA_DARK_RELEASE_US (60LL * 1000000)

static void dark_check(void)
{
    int64_t now = esp_timer_get_time();
    if (idle_screen_dark()) {
        if (!s_dark_since) {
            s_dark_since = now;
            cam_off();
        }
        if (s_using && now - s_dark_since > CASA_DARK_RELEASE_US) {
            s_using = false;
            ha_use(s_house, false);
        }
    } else if (s_dark_since) {
        s_dark_since = 0;
        if (!s_using) {
            s_using = true;
            ha_use(s_house, true);
        }
        render(); /* the camera comes back */
    }
}

static void timer_cb(lv_timer_t *t)
{
    if (s_ed_dirty_us && esp_timer_get_time() - s_ed_dirty_us > 400000) editor_send();
    dark_check();
    cam_poll();
    uint32_t g = ha_generation(s_house);
    if (g != s_gen) {
        s_gen = g;
        reload();
        if (s_depth && top()->v == V_EDIT) editor_sync();
        if (s_depth && top()->v == V_ALARM) {
            const ha_entity_t *a = ent(top()->id);
            if (!a || strcmp(a->state, s_alarm_state)) { /* its options were for another state */
                pop();
                ui_toast("O alarme mudou: veja de novo");
            }
        }
        render();
        dial_ui_mark_event(ha_event_us(s_house));
        char err[64];
        if (ha_take_error(s_house, err, sizeof(err))) {
            dial_haptic_play(DIAL_HAPTIC_BUZZ);
            ui_toast(err);
        }
    }
}

/* ------------------------------------------------------------ app */

static lv_obj_t *label(lv_obj_t *parent, const lv_font_t *f, lv_color_t c)
{
    lv_obj_t *l = ui_label(parent, f, c, "");
    ui_marquee(l); /* "…" past the width, then it scrolls */
    lv_obj_set_height(l, lv_font_get_line_height(f)); /* one line: "…" past the width */
    return l;
}

static void on_close(void)
{
    cam_off();
    if (s_using) ha_use(s_house, false);
    s_using = false;
    s_dark_since = 0;
    if (s_depth && top()->v == V_EDIT) editor_send();
    for (int i = 0; i < s_depth; i++) {
        if (s_st[i].v == V_LIGHTS) ha_unwatch(s_house);
    }
    s_depth = 0;
    s_ed_kind = NULL;
    memset(s_pin_buf, 0, sizeof(s_pin_buf));
    s_pin_len = 0;
    if (s_timer) lv_timer_delete(s_timer);
    s_timer = NULL;
}

static void open_house(lv_obj_t *scr, int house)
{
    s_house = house;
    s_depth = 0;
    s_ed_kind = NULL;
    s_n_items = 0;

    s_ring = ring_create(scr);
    lv_obj_add_event_cb(s_ring, ring_ev, LV_EVENT_ALL, NULL);

    /* camera window: round, clips the picture; taps go through to the ring */
    s_cam_box = lv_obj_create(scr);
    lv_obj_remove_style_all(s_cam_box);
    lv_obj_set_style_radius(s_cam_box, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_clip_corner(s_cam_box, true, 0);
    lv_obj_set_style_bg_color(s_cam_box, DIAL_COLOR_SURFACE, 0);
    lv_obj_set_style_bg_opa(s_cam_box, LV_OPA_COVER, 0);
    lv_obj_set_scrollable(s_cam_box, false);
    lv_obj_set_clickable(s_cam_box, false);
    lv_obj_add_event_cb(s_cam_box, cam_drag_ev, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(s_cam_box, cam_drag_ev, LV_EVENT_PRESSING, NULL);
    lv_obj_add_event_cb(s_cam_box, cam_drag_ev, LV_EVENT_SHORT_CLICKED, NULL);
    s_cam_zoom = false;
    s_cam_img = lv_image_create(s_cam_box);
    lv_obj_set_clickable(s_cam_img, false);
    lv_obj_set_hidden(s_cam_img, true);
    lv_obj_set_hidden(s_cam_box, true);
    memset(&s_cam_frame, 0, sizeof(s_cam_frame));
    s_cam_on = false;

    /* editor ring: drawn over the (empty) ring, takes drags on its band only */
    s_arc = lv_arc_create(scr);
    lv_obj_set_size(s_arc, 330, 330);
    lv_obj_center(s_arc);
    lv_arc_set_rotation(s_arc, 270);
    lv_arc_set_bg_angles(s_arc, 32, 328);
    lv_obj_set_style_arc_width(s_arc, 16, LV_PART_MAIN);
    lv_obj_set_style_arc_width(s_arc, 16, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(s_arc, DIAL_COLOR_SURFACE, LV_PART_MAIN);
    lv_obj_set_style_bg_color(s_arc, DIAL_COLOR_TEXT, LV_PART_KNOB);
    lv_obj_set_style_pad_all(s_arc, 2, LV_PART_KNOB);
    lv_obj_set_adv_hittest(s_arc, true); /* the band only: the centre stays the ring's */
    lv_obj_add_event_cb(s_arc, arc_cb, LV_EVENT_VALUE_CHANGED, NULL);
    lv_obj_set_hidden(s_arc, true);

    /* hold feedback: fills while the centre is held */
    s_hold = lv_arc_create(scr);
    lv_obj_set_size(s_hold, 256, 256); /* between the core and the cards */
    lv_obj_center(s_hold);
    lv_arc_set_rotation(s_hold, 270);
    lv_arc_set_bg_angles(s_hold, 0, 360);
    lv_arc_set_range(s_hold, 0, 100);
    lv_obj_remove_style(s_hold, NULL, LV_PART_KNOB);
    lv_obj_set_clickable(s_hold, false);
    lv_obj_set_style_arc_opa(s_hold, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_arc_width(s_hold, 3, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(s_hold, DIAL_COLOR_TEXT, LV_PART_INDICATOR);
    lv_obj_set_hidden(s_hold, true);

    /* centre: one column, hidden lines take no room, so it stays centred */
    s_col = lv_obj_create(scr);
    lv_obj_remove_style_all(s_col);
    lv_obj_set_size(s_col, 240, LV_SIZE_CONTENT);
    lv_obj_align(s_col, LV_ALIGN_CENTER, 0, 0);
    lv_obj_set_clickable(s_col, false);
    lv_obj_set_scrollable(s_col, false);
    lv_obj_set_flex_flow(s_col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(s_col, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(s_col, 4, 0);
    s_kick = label(s_col, &dial_font_16, DIAL_COLOR_MUTED);
    s_title = label(s_col, &dial_font_28, DIAL_COLOR_TEXT);
    s_big = label(s_col, &dial_font_56, DIAL_COLOR_TEXT);
    s_bigt = label(s_col, &dial_font_28, DIAL_COLOR_TEXT);
    s_sub = label(s_col, &dial_font_20, lv_color_hex(0xC5CCD8));
    s_sub2 = label(s_col, &dial_font_16, DIAL_COLOR_MUTED);
    s_chip = lv_button_create(s_col);
    lv_obj_set_size(s_chip, 150, 42);
    lv_obj_set_style_radius(s_chip, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_shadow_width(s_chip, 0, 0);
    lv_obj_set_style_margin_top(s_chip, 6, 0);
    lv_obj_add_event_cb(s_chip, chip_cb, LV_EVENT_CLICKED, NULL);
    s_chip_lbl = ui_label(s_chip, &dial_font_20, DIAL_COLOR_TEXT, "");
    lv_obj_center(s_chip_lbl);

    s_hint = label(scr, &dial_font_16, DIAL_COLOR_MUTED);
    lv_obj_set_width(s_hint, UI_BAND_W);
    lv_obj_align(s_hint, LV_ALIGN_CENTER, 0, UI_BAND_Y);
    lv_obj_set_hidden(s_hint, true);
    s_hint_on = false;
    ring_on_state(band_update);

    s_cam_lbl = label(scr, &dial_font_16, DIAL_COLOR_TEXT);
    lv_obj_set_style_text_align(s_cam_lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(s_cam_lbl, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_width(s_cam_lbl, 220);
    lv_obj_set_style_bg_color(s_cam_lbl, DIAL_COLOR_BG, 0);
    lv_obj_set_style_bg_opa(s_cam_lbl, LV_OPA_70, 0);
    lv_obj_set_style_radius(s_cam_lbl, 10, 0);
    lv_obj_set_style_pad_hor(s_cam_lbl, 8, 0);
    lv_obj_set_style_pad_ver(s_cam_lbl, 3, 0);
    lv_obj_set_height(s_cam_lbl, lv_font_get_line_height(&dial_font_16) + 6); /* the padding on top of the line */
    lv_obj_set_hidden(s_cam_lbl, true);

    s_st[0] = (level_t){.v = V_HOME};
    s_depth = 1;
    s_gen = ha_generation(house) - 1;
    reload();
    render();
    s_timer = lv_timer_create(timer_cb, 100, NULL);
    ha_use(house, true);  /* connects now; hangs up 15 s after the app closes */
    s_using = true;
    s_dark_since = 0;
    ha_refresh(house); /* picks up entities labelled in HA since the last time */
}

static void open_ara(lv_obj_t *scr)
{
    open_house(scr, 0);
}

static void open_sp(lv_obj_t *scr)
{
    open_house(scr, 1);
}

static int depth(void)
{
    return s_depth;
}

const dial_app_t app_casa_araruama = {.name = "Casa Araruama", .subtitle = "Home Assistant", .icon = DIAL_ICON_HOME,
                                      .color = 0xF59E0B, .open = open_ara, .on_knob = on_knob,
                                      .close = on_close, .back = on_back, .depth = depth};
const dial_app_t app_casa_sp = {.name = "Casa São Paulo", .subtitle = "Home Assistant", .icon = DIAL_ICON_HOME,
                                .color = 0x14B8A6, .open = open_sp, .on_knob = on_knob, .close = on_close,
                                .back = on_back, .depth = depth};
