/*
 * Home Assistant engine (see ha.h).
 *
 * Per house: one engine task (config, Wi-Fi wait, outgoing calls) and the
 * esp_websocket_client task, whose event handler parses what HA sends and
 * updates the entity cache. The UI only copies the cache.
 *
 *   -> auth_required          <- auth {access_token}
 *   -> auth_ok                <- render_template "meta": the panel's ids (label "dial", or the list
 *                                saved in the web UI) with area and floor
 *                             <- render_template "rooms": lights per area, kept live
 *   -> event (meta)           <- subscribe_entities with that list
 *   -> event {a, c, r}        cache: add / change (diff) / remove
 *
 * Energy (from the HA energy dashboard settings):
 *                             <- energy/get_prefs
 *   -> result (prefs)         <- render_template "discover" (one shot: battery %, grid phases)
 *   -> event (discover)       <- render_template "energy" with those ids, kept live
 *                             <- recorder/statistic_during_period (today), every 5 min
 *
 * Watch (the lights of one room, only while the Casa app shows it):
 *                             <- render_template "watch" (one shot: the ids)
 *   -> event (watch)          <- subscribe_entities with those ids (a second subscription)
 */
#include "ha.h"

#include "esp_attr.h" /* EXT_RAM_BSS_ATTR: big tables in PSRAM, internal RAM is for TLS */
#include <ctype.h>
#include <math.h>
#include <time.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_websocket_client.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "net.h"
#include "bus.h"
#include "nvs.h"

static const char *TAG = "ha";

#define HA_URL_LEN 128
#define HA_TOK_LEN 320
#define HA_ENT_LEN 1024
#define HA_RX_MAX (512 * 1024)

enum { CMD_CALL, CMD_RECONFIG, CMD_REFRESH, CMD_RESUB, CMD_WATCH, CMD_UNWATCH, CMD_USE };

#define HA_LINGER_US (15LL * 1000000) /* kept after the last screen using it closes */

typedef struct {
    uint8_t kind;
    bool critical;    /* CALL: alarm, lock, gate...: never held for later, never sent late */
    char domain[24];
    char service[32];
    char target[160]; /* WATCH: area ids "a,b" ("" = lights that are on) */
    char *tgt;        /* CALL: the "target" JSON object (PSRAM, freed by the engine) */
    char data[96];
    int64_t t_us;     /* CALL: when it was asked */
} cmd_t;

#define HA_HOLD_US (3LL * 1000000) /* a light command waits this long for the connection, then is dropped */
#define HA_REPLY_US (6LL * 1000000) /* HA must answer a call within this */
#define HA_HELD 4
#define HA_INFLIGHT 6

typedef struct {
    char id[64];
    char area_id[32];
    char area[32];
    char floor[24];
} base_t;

enum { EN_PV, EN_GRID, EN_BAT, EN_KINDS };
enum { EN_T_PV, EN_T_IMP, EN_T_EXP, EN_T_BD, EN_T_BC, EN_T_N };
#define EN_SRC 3
#define EN_STATS (EN_SRC * EN_T_N)

typedef struct {
    int house;
    SemaphoreHandle_t mtx;
    TaskHandle_t task; /* engine, for the stack watermark (web UI) */
    SemaphoreHandle_t proto; /* protocol state: ws task vs engine task (recursive) */
    QueueHandle_t q;
    esp_websocket_client_handle_t ws;
    volatile ha_conn_t conn;
    char msg[64];
    volatile uint32_t gen;
    char err[64];
    bool has_err;

    /* config, owned by the engine task (read by the ws task while it runs) */
    char url[HA_URL_LEN];
    char token[HA_TOK_LEN];
    char ents_cfg[HA_ENT_LEN];

    /* connection state, ws task */
    int next_id, sub_id, tpl_id;
    char *rx;
    size_t rx_cap;

    ha_entity_t ent[HA_MAX_ENT];
    int n_ent;

    /* what the panel lists (config or label), kept to resubscribe with new extras */
    base_t base[HA_MAX_BASE];
    int n_base;
    bool have_base;
    bool meta_failed; /* the meta template was refused (HA too old): plain list, no areas */

    /* lights per area (the "rooms" template, kept live by HA) */
    int rooms_id;
    /* the room's own thermometer next to each air conditioner (live template) */
    int th_id;
    struct {
        char area[32];
        int16_t t10; /* °C x 10, INT16_MIN = none */
        int8_t hum;  /* %, -1 = none */
    } th[HA_MAX_TH];
    int n_th;
    int irr_id;
    ha_irr_t *irr; /* PSRAM, HA_MAX_IRR */
    int n_irr;
    int cams_id; /* one-shot template */
    ha_camera_t cams[HA_MAX_CAMS];
    int n_cams;
    ha_room_t rooms[HA_MAX_ROOMS];
    int n_rooms;

    /* watched lights: the room open in the Casa app */
    bool watch_on;
    bool watch_ready;
    char watch_areas[160];
    int watch_tpl_id, watch_sub_id;
    char watch[HA_MAX_WATCH][64];
    int n_watch;
    /* entities the installed app packages use (mtx) */
    char extra[HA_MAX_EXTRA][64];
    int n_extra;

    /* energy: ids from the HA energy settings, numbers from a live template */
    int en_prefs_id, en_disc_id, en_tpl_id;
    /* every source of each kind (HA allows several): its power sensor, or
       import/export pair, or an inverted sensor (HA power_config) */
    struct en_rate {
        char r[64], f[64], t[64];
        bool inv;
    } en_src[EN_KINDS][EN_SRC];
    int n_en_src[EN_KINDS];
    /* today: one statistic per source and direction (pv, import, export, discharge, charge) */
    struct en_stat {
        char id[64];
        uint8_t kind; /* EN_T_* */
        int req;      /* request id, 0 = answered */
        float kwh;    /* NAN = unknown */
    } en_stat[EN_STATS];
    int n_en_stat;
    int en_stat_day;
    /* telemetry (ha_stats) */
    uint32_t st_connects, st_drops, st_msgs, st_calls, st_err, st_lost, st_rn, st_rmax;
    uint64_t st_rsum;
    int64_t st_online_us;
    char en_loads[HA_MAX_LOADS][64];
    int n_en_loads;
    int64_t en_stat_us;
    ha_energy_t en; /* mtx */

    /* sync: the cache is the HA state of this session only after the first
     * subscribe_entities event (proto) */
    volatile bool synced;
    volatile uint32_t epoch; /* bumped at every authenticated session */
    cmd_t held[HA_HELD];     /* light commands waiting for the sync (engine, proto) */
    int n_held;
    struct {
        int id;
        int64_t t;
    } inflight[HA_INFLIGHT]; /* calls sent, waiting for HA's result (proto) */

    volatile int users;      /* screens open on this house (ha_use) */
    volatile int64_t unused_us; /* when the last one closed */

    int64_t rx_us; /* when the message being handled arrived */
    int64_t ev_us; /* when the last entity change arrived (event -> pixel) */
} house_t;

EXT_RAM_BSS_ATTR static house_t s_h[HA_HOUSES];
static const char *const s_names[HA_HOUSES] = {"Casa Araruama", "Casa São Paulo"};

/* ------------------------------------------------------------ helpers */

static void *psram_malloc(size_t n)
{
    return heap_caps_malloc_prefer(n, 2, MALLOC_CAP_SPIRAM, MALLOC_CAP_DEFAULT);
}

static void lock(house_t *h)
{
    xSemaphoreTake(h->mtx, portMAX_DELAY);
}

static void unlock(house_t *h)
{
    xSemaphoreGive(h->mtx);
}

static void report(house_t *h, const char *msg)
{
    lock(h);
    snprintf(h->err, sizeof(h->err), "%s", msg);
    h->has_err = true;
    h->gen++;
    unlock(h);
}

static void set_conn(house_t *h, ha_conn_t c, const char *msg)
{
    lock(h);
    bool changed = h->conn != c;
    h->conn = c;
    snprintf(h->msg, sizeof(h->msg), "%s", msg ? msg : "");
    h->gen++;
    unlock(h);
    if (changed) bus_post(BUS_HA, BUS_HA_CONN, &(bus_ha_t){.house = (uint8_t)h->house, .conn = (uint8_t)c}, sizeof(bus_ha_t));
}

/* Entity ids, services and tokens go into JSON by hand: allow only their charsets. */
static bool safe_id(const char *s)
{
    if (!s || !*s) return false;
    for (; *s; s++) {
        if (!(islower((unsigned char)*s) || isdigit((unsigned char)*s) || *s == '_' || *s == '.')) return false;
    }
    return true;
}

static bool safe_token(const char *s)
{
    if (!s || !*s) return false;
    for (; *s; s++) {
        if (!(isalnum((unsigned char)*s) || *s == '-' || *s == '_' || *s == '.')) return false;
    }
    return true;
}

static int ws_send(house_t *h, const char *s)
{
    if (!h->ws) return -1;
    return esp_websocket_client_send_text(h->ws, s, (int)strlen(s), pdMS_TO_TICKS(3000));
}

static int ws_send_json(house_t *h, cJSON *o)
{
    char *s = cJSON_PrintUnformatted(o);
    cJSON_Delete(o);
    int r = s ? ws_send(h, s) : -1;
    cJSON_free(s);
    return r;
}

/* ------------------------------------------------------------ config (NVS) */

static void key(char *k, const char *base, int house)
{
    sprintf(k, "%s%d", base, house);
}

static void load_config(house_t *h)
{
    nvs_handle_t n;
    char k[8];
    h->url[0] = h->token[0] = h->ents_cfg[0] = 0;
    if (nvs_open("ha", NVS_READONLY, &n) != ESP_OK) return;
    size_t l = sizeof(h->url);
    key(k, "url", h->house);
    nvs_get_str(n, k, h->url, &l);
    l = sizeof(h->token);
    key(k, "tok", h->house);
    nvs_get_str(n, k, h->token, &l);
    l = sizeof(h->ents_cfg);
    key(k, "ent", h->house);
    nvs_get_str(n, k, h->ents_cfg, &l);
    nvs_close(n);
}

/* scheme://host:port of a URL, lower case: the token belongs to it. */
static void origin(const char *url, char *out, size_t n)
{
    const char *p = strstr(url, "://");
    p = p ? p + 3 : url;
    size_t l = strcspn(p, "/?#") + (size_t)(p - url);
    if (l >= n) l = n - 1;
    for (size_t i = 0; i < l; i++) out[i] = (char)tolower((unsigned char)url[i]);
    out[l] = 0;
}

esp_err_t ha_config_set(int house, const char *url, const char *token, const char *entities)
{
    if (house < 0 || house >= HA_HOUSES) return ESP_ERR_INVALID_ARG;
    if (url && strlen(url) >= HA_URL_LEN) return ESP_ERR_INVALID_SIZE;
    if (entities && strlen(entities) >= HA_ENT_LEN) return ESP_ERR_INVALID_SIZE;
    if (token && *token && (strlen(token) >= HA_TOK_LEN || !safe_token(token))) return ESP_ERR_INVALID_ARG;
    nvs_handle_t n;
    esp_err_t e = nvs_open("ha", NVS_READWRITE, &n);
    if (e != ESP_OK) return e;
    char k[8];
    if (url && !(token && *token)) {
        /* A new server never gets the old one's token: it must come again. */
        char old[HA_URL_LEN] = "", a[HA_URL_LEN], b[HA_URL_LEN];
        size_t l = sizeof(old);
        key(k, "url", house);
        nvs_get_str(n, k, old, &l);
        origin(old, a, sizeof(a));
        origin(url, b, sizeof(b));
        if (old[0] && strcmp(a, b) != 0) {
            nvs_close(n);
            return ESP_ERR_INVALID_STATE;
        }
    }
    if (url) {
        key(k, "url", house);
        nvs_set_str(n, k, url);
    }
    if (token && *token) {
        key(k, "tok", house);
        nvs_set_str(n, k, token);
    }
    if (entities) {
        key(k, "ent", house);
        nvs_set_str(n, k, entities);
    }
    e = nvs_commit(n);
    nvs_close(n);
    cmd_t c = {.kind = CMD_RECONFIG};
    if (s_h[house].q) xQueueSend(s_h[house].q, &c, 0);
    return e;
}

esp_err_t ha_config_clear(int house)
{
    if (house < 0 || house >= HA_HOUSES) return ESP_ERR_INVALID_ARG;
    nvs_handle_t n;
    esp_err_t e = nvs_open("ha", NVS_READWRITE, &n);
    if (e != ESP_OK) return e;
    char k[8];
    key(k, "url", house);
    nvs_erase_key(n, k);
    key(k, "tok", house);
    nvs_erase_key(n, k);
    key(k, "ent", house);
    nvs_erase_key(n, k);
    e = nvs_commit(n);
    nvs_close(n);
    cmd_t c = {.kind = CMD_RECONFIG};
    if (s_h[house].q) xQueueSend(s_h[house].q, &c, 0);
    return e;
}

void ha_config_get(int house, char *url, size_t url_len, char *entities, size_t ent_len, bool *has_token)
{
    if (url && url_len) url[0] = 0;
    if (entities && ent_len) entities[0] = 0;
    if (has_token) *has_token = false;
    if (house < 0 || house >= HA_HOUSES) return;
    nvs_handle_t n;
    if (nvs_open("ha", NVS_READONLY, &n) != ESP_OK) return;
    char k[8];
    if (url) {
        key(k, "url", house);
        nvs_get_str(n, k, url, &url_len);
    }
    if (entities) {
        key(k, "ent", house);
        nvs_get_str(n, k, entities, &ent_len);
    }
    if (has_token) {
        size_t l = 0;
        key(k, "tok", house);
        *has_token = nvs_get_str(n, k, NULL, &l) == ESP_OK && l > 1;
    }
    nvs_close(n);
}

/* ------------------------------------------------------------ entity cache */

static int find_ent(house_t *h, const char *id)
{
    for (int i = 0; i < h->n_ent; i++) {
        if (strcmp(h->ent[i].id, id) == 0) return i;
    }
    return -1;
}

static void domain_of(const char *id, char *d, size_t n)
{
    const char *dot = strchr(id, '.');
    size_t l = dot ? (size_t)(dot - id) : strlen(id);
    if (l >= n) l = n - 1;
    memcpy(d, id, l);
    d[l] = 0;
}

static bool num(const cJSON *o, const char *k, float *out)
{
    const cJSON *v = cJSON_GetObjectItem(o, k);
    if (cJSON_IsNumber(v)) {
        *out = (float)v->valuedouble;
        return true;
    }
    return false;
}

/* Apply (possibly partial) attributes. */
static void apply_attrs(ha_entity_t *e, const cJSON *a)
{
    if (!cJSON_IsObject(a)) return;
    const cJSON *v;
    if (cJSON_IsString(v = cJSON_GetObjectItem(a, "friendly_name"))) snprintf(e->name, sizeof(e->name), "%s", v->valuestring);
    if (cJSON_IsString(v = cJSON_GetObjectItem(a, "unit_of_measurement"))) snprintf(e->unit, sizeof(e->unit), "%s", v->valuestring);
    if (cJSON_IsString(v = cJSON_GetObjectItem(a, "device_class"))) snprintf(e->dclass, sizeof(e->dclass), "%s", v->valuestring);
    if ((v = cJSON_GetObjectItem(a, "code_format"))) e->needs_code = cJSON_IsString(v);
    if (cJSON_IsNumber(v = cJSON_GetObjectItem(a, "supported_features"))) e->features = (uint32_t)v->valuedouble;
    if (cJSON_IsArray(cJSON_GetObjectItem(a, "entity_id"))) e->group = true;
    if (cJSON_IsArray(v = cJSON_GetObjectItem(a, "supported_color_modes"))) {
        const cJSON *m;
        e->dimmable = false;
        cJSON_ArrayForEach(m, v)
        {
            if (cJSON_IsString(m) && strcmp(m->valuestring, "onoff")) e->dimmable = true;
        }
    }
    if (cJSON_IsArray(v = cJSON_GetObjectItem(a, "hvac_modes"))) {
        static const char *const names[] = {"off", "heat", "cool", "heat_cool", "auto", "dry", "fan_only"};
        const cJSON *m;
        e->modes = 0;
        cJSON_ArrayForEach(m, v)
        {
            for (int k = 0; cJSON_IsString(m) && k < 7; k++) {
                if (!strcmp(m->valuestring, names[k])) e->modes |= (uint8_t)(1u << k);
            }
        }
    }
    char d[24];
    domain_of(e->id, d, sizeof(d));
    float f;
    if (!strcmp(d, "light")) {
        if (num(a, "brightness", &f)) e->n1 = f * 100.0f / 255.0f, e->has_n1 = true;
    } else if (!strcmp(d, "cover")) {
        if (num(a, "current_position", &f)) e->n1 = f, e->has_n1 = true;
    } else if (!strcmp(d, "fan")) {
        if (num(a, "percentage", &f)) e->n1 = f, e->has_n1 = true;
    } else if (!strcmp(d, "climate") || !strcmp(d, "water_heater")) {
        if (num(a, "current_temperature", &f)) e->n1 = f, e->has_n1 = true;
        if (num(a, "temperature", &f)) e->n2 = f, e->has_n2 = true;
    } else if (!strcmp(d, "media_player")) {
        if (num(a, "volume_level", &f)) e->n1 = f * 100.0f, e->has_n1 = true;
    }
}

static void remove_attrs(ha_entity_t *e, const cJSON *list)
{
    const cJSON *k;
    cJSON_ArrayForEach(k, list)
    {
        if (!cJSON_IsString(k)) continue;
        const char *s = k->valuestring;
        if (!strcmp(s, "brightness") || !strcmp(s, "current_position") || !strcmp(s, "percentage") ||
            !strcmp(s, "current_temperature") || !strcmp(s, "volume_level")) {
            e->has_n1 = false;
        } else if (!strcmp(s, "temperature")) {
            e->has_n2 = false;
        } else if (!strcmp(s, "code_format")) {
            e->needs_code = false;
        }
    }
}

static void apply_full(ha_entity_t *e, const cJSON *o)
{
    const cJSON *s = cJSON_GetObjectItem(o, "s");
    if (cJSON_IsString(s)) snprintf(e->state, sizeof(e->state), "%s", s->valuestring);
    e->has_n1 = e->has_n2 = e->needs_code = e->group = false;
    e->features = 0;
    e->modes = 0;
    e->unit[0] = e->dclass[0] = 0;
    apply_attrs(e, cJSON_GetObjectItem(o, "a"));
}

static void flush_held(house_t *h);

static void on_entities_event(house_t *h, const cJSON *ev, bool main_sub)
{
    const cJSON *it;
    lock(h);
    cJSON_ArrayForEach(it, cJSON_GetObjectItem(ev, "a"))
    {
        int i = find_ent(h, it->string);
        if (i >= 0) apply_full(&h->ent[i], it);
    }
    cJSON_ArrayForEach(it, cJSON_GetObjectItem(ev, "c"))
    {
        int i = find_ent(h, it->string);
        if (i < 0) continue;
        const cJSON *plus = cJSON_GetObjectItem(it, "+");
        const cJSON *minus = cJSON_GetObjectItem(it, "-");
        if (minus) remove_attrs(&h->ent[i], cJSON_GetObjectItem(minus, "a"));
        if (plus) {
            const cJSON *s = cJSON_GetObjectItem(plus, "s");
            if (cJSON_IsString(s)) snprintf(h->ent[i].state, sizeof(h->ent[i].state), "%s", s->valuestring);
            apply_attrs(&h->ent[i], cJSON_GetObjectItem(plus, "a"));
        }
    }
    cJSON_ArrayForEach(it, cJSON_GetObjectItem(ev, "r"))
    {
        int i = cJSON_IsString(it) ? find_ent(h, it->valuestring) : -1;
        if (i >= 0) snprintf(h->ent[i].state, sizeof(h->ent[i].state), "unavailable");
    }
    h->ev_us = h->rx_us;
    h->gen++;
    bool first = main_sub && !h->synced && cJSON_GetObjectItem(ev, "a");
    if (first) h->synced = true; /* the full states of this session arrived */
    unlock(h);
    if (first) {
        ESP_LOGI(TAG, "%s: synced", s_names[h->house]);
        flush_held(h);
    }
}

/* ------------------------------------------------------------ protocol */

static ha_entity_t *add_ent(house_t *h, const char *id, bool panel)
{
    int i = find_ent(h, id);
    if (i >= 0) {
        h->ent[i].in_panel |= panel;
        return &h->ent[i];
    }
    if (h->n_ent >= HA_MAX_ENT) return NULL;
    ha_entity_t *e = &h->ent[h->n_ent++];
    memset(e, 0, sizeof(*e));
    snprintf(e->id, sizeof(e->id), "%s", id);
    snprintf(e->name, sizeof(e->name), "%s", id);
    e->in_panel = panel;
    e->watch_idx = -1;
    return e;
}

static void unsubscribe(house_t *h, int *sub)
{
    if (!*sub) return;
    char u[96];
    snprintf(u, sizeof(u), "{\"id\":%d,\"type\":\"unsubscribe_events\",\"subscription\":%d}", h->next_id++, *sub);
    ws_send(h, u);
    *sub = 0;
}

/* render_template subscription; the template goes through cJSON for the escaping. */
static int send_template_vars(house_t *h, const char *tpl, cJSON *vars)
{
    int id = h->next_id++;
    cJSON *o = cJSON_CreateObject();
    cJSON_AddNumberToObject(o, "id", id);
    cJSON_AddStringToObject(o, "type", "render_template");
    cJSON_AddStringToObject(o, "template", tpl);
    if (vars) cJSON_AddItemToObject(o, "variables", vars);
    ws_send_json(h, o);
    return id;
}

static int send_template(house_t *h, const char *tpl)
{
    return send_template_vars(h, tpl, NULL);
}

/* Watched lights: in the cache (watch_idx set) and in their own subscription. */
static void watch_subscribe(house_t *h)
{
    unsubscribe(h, &h->watch_sub_id);
    if (!h->watch_on || !h->watch_ready) return;
    cJSON *o = cJSON_CreateObject();
    cJSON *arr = cJSON_CreateArray();
    lock(h);
    for (int i = 0; i < h->n_watch; i++) {
        bool known = find_ent(h, h->watch[i]) >= 0;
        ha_entity_t *e = add_ent(h, h->watch[i], false);
        if (e) e->watch_idx = (int8_t)i;
        if (e && !known) cJSON_AddItemToArray(arr, cJSON_CreateString(h->watch[i]));
    }
    h->gen++;
    unlock(h);
    if (!cJSON_GetArraySize(arr)) { /* all of them already in the panel */
        cJSON_Delete(arr);
        cJSON_Delete(o);
        return;
    }
    h->watch_sub_id = h->next_id++;
    cJSON_AddNumberToObject(o, "id", h->watch_sub_id);
    cJSON_AddStringToObject(o, "type", "subscribe_entities");
    cJSON_AddItemToObject(o, "entity_ids", arr);
    ws_send_json(h, o);
}

/* Drop the watched entities that nothing else uses (keeps the order of the rest). */
static void watch_drop(house_t *h)
{
    lock(h);
    int k = 0;
    for (int i = 0; i < h->n_ent; i++) {
        ha_entity_t *e = &h->ent[i];
        bool extra = false;
        for (int x = 0; x < h->n_extra && !extra; x++) extra = !strcmp(h->extra[x], e->id);
        if (e->watch_idx >= 0 && !e->in_panel && !extra) continue;
        e->watch_idx = -1;
        if (k != i) h->ent[k] = *e;
        k++;
    }
    h->n_ent = k;
    h->gen++;
    unlock(h);
}

static void watch_request(house_t *h)
{
    unsubscribe(h, &h->watch_tpl_id);
    unsubscribe(h, &h->watch_sub_id);
    watch_drop(h);
    h->watch_ready = false;
    h->n_watch = 0;
    if (!h->watch_on || h->conn != HA_ONLINE) return;
    char sel[240];
    if (!h->watch_areas[0]) {
        snprintf(sel, sizeof(sel), "selectattr('state','eq','on')");
    } else {
        /* "a,b" -> area_entities('a') + area_entities('b') (ids checked by ha_watch_lights) */
        char list[180] = "";
        char buf[160];
        snprintf(buf, sizeof(buf), "%s", h->watch_areas);
        for (char *t = strtok(buf, ","); t; t = strtok(NULL, ",")) {
            size_t l = strlen(list);
            snprintf(list + l, sizeof(list) - l, "%sarea_entities('%s')", l ? " + " : "", t);
        }
        snprintf(sel, sizeof(sel), "selectattr('entity_id','in',%s)", list);
    }
    char *tpl = psram_malloc(512);
    if (!tpl) return;
    snprintf(tpl, 512,
             "{{ (states.light | %s | rejectattr('attributes.entity_id','defined')"
             " | rejectattr('entity_id','search','_led$') | sort(attribute='name')"
             " | map(attribute='entity_id') | list)[:%d] | tojson }}",
             sel, HA_MAX_WATCH);
    h->watch_tpl_id = send_template(h, tpl);
    free(tpl);
}

static void on_watch_result(house_t *h, const cJSON *res)
{
    unsubscribe(h, &h->watch_tpl_id); /* one shot: the list stays as it was when the room opened */
    cJSON *parsed = NULL;
    if (cJSON_IsString(res)) res = parsed = cJSON_Parse(res->valuestring);
    h->n_watch = 0;
    const cJSON *it;
    cJSON_ArrayForEach(it, res)
    {
        if (h->n_watch >= HA_MAX_WATCH) break;
        if (cJSON_IsString(it) && safe_id(it->valuestring) && strlen(it->valuestring) < sizeof(h->watch[0]))
            strcpy(h->watch[h->n_watch++], it->valuestring);
    }
    cJSON_Delete(parsed);
    h->watch_ready = true;
    watch_subscribe(h);
}

/* Subscribe to the stored base list plus the packages' extras. */
static void resubscribe(house_t *h)
{
    lock(h);
    h->n_ent = 0;
    for (int i = 0; i < h->n_base; i++) {
        ha_entity_t *e = add_ent(h, h->base[i].id, true);
        if (!e) continue;
        snprintf(e->area_id, sizeof(e->area_id), "%s", h->base[i].area_id);
        snprintf(e->area, sizeof(e->area), "%s", h->base[i].area);
        snprintf(e->floor, sizeof(e->floor), "%s", h->base[i].floor);
    }
    for (int i = 0; i < h->n_extra; i++) add_ent(h, h->extra[i], false);
    int n = h->n_ent;
    h->gen++;
    unlock(h);

    unsubscribe(h, &h->sub_id);
    h->synced = n == 0; /* the cache was emptied: synced again with the first event */
    if (h->synced) flush_held(h);
    if (!h->n_base) set_conn(h, HA_ONLINE, "nenhuma entidade: marque com o rótulo \"dial\" no HA");
    if (n) {
        cJSON *o = cJSON_CreateObject();
        h->sub_id = h->next_id++;
        cJSON_AddNumberToObject(o, "id", h->sub_id);
        cJSON_AddStringToObject(o, "type", "subscribe_entities");
        cJSON *arr = cJSON_AddArrayToObject(o, "entity_ids");
        lock(h);
        for (int i = 0; i < h->n_ent; i++) cJSON_AddItemToArray(arr, cJSON_CreateString(h->ent[i].id));
        unlock(h);
        ws_send_json(h, o);
    }
    watch_subscribe(h); /* the cache was rebuilt: the watched lights come back */
}

static void base_add(house_t *h, const char *id, const char *area_id, const char *area, const char *floor)
{
    if (h->n_base >= HA_MAX_BASE || !safe_id(id) || strlen(id) >= sizeof(h->base[0].id)) return;
    base_t *b = &h->base[h->n_base++];
    memset(b, 0, sizeof(*b));
    snprintf(b->id, sizeof(b->id), "%s", id);
    snprintf(b->area_id, sizeof(b->area_id), "%s", area_id ? area_id : "");
    snprintf(b->area, sizeof(b->area), "%s", area ? area : "");
    snprintf(b->floor, sizeof(b->floor), "%s", floor ? floor : "");
}

static int cmp_base(const void *a, const void *b)
{
    return strcmp(((const base_t *)a)->id, ((const base_t *)b)->id);
}

/* Entity list from the web UI: "light.sala, switch.bomba\nsensor.x" (no areas: HA without templates) */
static void subscribe_cfg(house_t *h)
{
    h->n_base = 0;
    h->have_base = true;
    char *buf = psram_malloc(HA_ENT_LEN); /* runs on the engine or the websocket task: not on the stack */
    if (!buf) return;
    snprintf(buf, HA_ENT_LEN, "%s", h->ents_cfg);
    for (char *t = strtok(buf, ", \n\r\t;"); t; t = strtok(NULL, ", \n\r\t;")) {
        for (char *p = t; *p; p++) *p = (char)tolower((unsigned char)*p);
        if (strchr(t, '.')) base_add(h, t, "", "", "");
    }
    free(buf);
    resubscribe(h);
}

/* The panel's ids with area and floor: [[id, area_id, area, floor], ...] */
static void request_meta(house_t *h)
{
    unsubscribe(h, &h->tpl_id);
    size_t cap = HA_ENT_LEN * 2 + 640;
    char *ids = psram_malloc(HA_ENT_LEN * 2);
    char *tpl = psram_malloc(cap);
    if (!ids || !tpl) {
        free(ids);
        free(tpl);
        return;
    }
    char *buf = h->ents_cfg[0] ? psram_malloc(HA_ENT_LEN) : NULL; /* off the engine's stack */
    if (!h->ents_cfg[0] || !buf) {
        snprintf(ids, HA_ENT_LEN * 2, "label_entities('dial')");
    } else {
        size_t l = 0;
        snprintf(buf, HA_ENT_LEN, "%s", h->ents_cfg);
        l += snprintf(ids + l, HA_ENT_LEN * 2 - l, "[");
        for (char *t = strtok(buf, ", \n\r\t;"); t && l < HA_ENT_LEN * 2 - 80; t = strtok(NULL, ", \n\r\t;")) {
            for (char *p = t; *p; p++) *p = (char)tolower((unsigned char)*p);
            if (safe_id(t) && strchr(t, '.')) l += snprintf(ids + l, HA_ENT_LEN * 2 - l, "%s'%s'", l > 1 ? "," : "", t);
        }
        snprintf(ids + l, HA_ENT_LEN * 2 - l, "]");
    }
    free(buf);
    snprintf(tpl, cap,
             "{%%- set o = namespace(m={}, r=[]) -%%}"
             "{%%- for f in floors() -%%}{%%- for a in floor_areas(f) -%%}"
             "{%%- set o.m = dict(o.m, **{a: floor_name(f)}) -%%}{%%- endfor -%%}{%%- endfor -%%}"
             "{%%- for e in %s -%%}{%%- set a = area_id(e) or '' -%%}"
             "{%%- set o.r = o.r + [[e, a, area_name(e) or '', o.m.get(a, '')]] -%%}{%%- endfor -%%}"
             "{{ o.r | tojson }}",
             ids);
    h->tpl_id = send_template(h, tpl);
    free(ids);
    free(tpl);
}

/* Lights per area, live: [[area_id, name, floor, n, on, "ids", "ids on"], ...] in floor order, then
 * areas without one. Individual lights only: a group in the area would repeat its members. */
static void request_rooms(house_t *h)
{
    unsubscribe(h, &h->rooms_id);
    h->rooms_id = send_template(
        h, "{%- set ns = namespace(ar=[], fa=[], r=[]) -%}"
           "{%- for f in floors() -%}{%- for a in floor_areas(f) -%}"
           "{%- set ns.ar = ns.ar + [[a, floor_name(f)]] -%}{%- set ns.fa = ns.fa + [a] -%}{%- endfor -%}{%- endfor -%}"
           "{%- for a in areas() -%}{%- if a not in ns.fa -%}{%- set ns.ar = ns.ar + [[a, '']] -%}{%- endif -%}{%- endfor -%}"
           "{%- for p in ns.ar -%}"
           "{%- set l = states.light | selectattr('entity_id','in',area_entities(p[0]))"
           " | rejectattr('attributes.entity_id','defined')"
           " | rejectattr('entity_id','search','_led$') | list -%}" /* LEDs of APs, switches, boards */
           "{%- if l -%}{%- set o = l|selectattr('state','eq','on')|list -%}"
           "{%- set ns.r = ns.r + [[p[0], area_name(p[0]), p[1], l|count, o|count,"
           " l|map(attribute='entity_id')|join(','), o|map(attribute='entity_id')|join(',')]] -%}{%- endif -%}"
           "{%- endfor -%}{{ ns.r | tojson }}");
}

static const char *str_at(const cJSON *arr, int i)
{
    const cJSON *v = cJSON_GetArrayItem(arr, i);
    return cJSON_IsString(v) ? v->valuestring : "";
}

/* Cameras: [[group order, group, name, id], ...]; "[Casa] Fundo Meio High resolution channel" ->
 * group Casa, name Fundo Meio; "Interfone X" -> Interfones; otherwise the area. One shot. */
static void request_cams(house_t *h)
{
    unsubscribe(h, &h->cams_id);
    h->cams_id = send_template(
        h, "{%- set ns = namespace(a=[], r=[], seen=[]) -%}"
           /* one entry per camera (same group and name): its lightest stream first
              (UniFi low, Reolink fluent, then medium), which the Dial plays as MJPEG */
           "{%- for s in states.camera | rejectattr('entity_id', 'search', '_snapshots_')"
           " | rejectattr('state', 'eq', 'unavailable') -%}"
           "{%- set e = s.entity_id -%}"
           "{%- set q = 0 if ('_low_resolution' in e or e.endswith('_fluent')) else (1 if '_medium_resolution' in e else 2) -%}"
           "{%- set n = s.name -%}{%- set m = n | regex_findall('^\\[([^\\]]*)\\]') -%}"
           "{%- set g = 'Interfones' if n.startswith('Interfone') else"
           " (m[0].split(' ')[0] if m else (area_name(s.entity_id) or 'Outras')) -%}"
           "{%- set c = n | regex_replace('^\\[[^\\]]*\\] *', '') | regex_replace('^Interfone +', '')"
           " | regex_replace(' +(High|Low|Medium|Clear|Fluent)( resolution)?( channel)?$', '', ignorecase=True) -%}"
           "{%- set ns.a = ns.a + [[q, g, c, e]] -%}{%- endfor -%}"
           "{%- for x in ns.a | sort(attribute='0') -%}{%- set k = x[1] ~ '|' ~ x[2] -%}"
           "{%- if k not in ns.seen -%}{%- set ns.seen = ns.seen + [k] -%}"
           "{%- set ns.r = ns.r + [[{'Interfones': 0, 'Muro': 1, 'Casa': 2, 'Interno': 3}.get(x[1], 4), x[1][:20],"
           " x[2][:28], x[3]]] -%}{%- endif -%}{%- endfor -%}"
           "{{ (ns.r | sort(attribute='0,1,2'))[:24] | tojson }}");
}

static void on_cams_result(house_t *h, const cJSON *res)
{
    unsubscribe(h, &h->cams_id);
    cJSON *parsed = NULL;
    if (cJSON_IsString(res)) res = parsed = cJSON_Parse(res->valuestring);
    if (cJSON_IsArray(res)) {
        lock(h);
        h->n_cams = 0;
        const cJSON *it;
        int last = -1;
        char last_g[24] = "";
        cJSON_ArrayForEach(it, res)
        {
            if (h->n_cams >= HA_MAX_CAMS || !cJSON_IsArray(it)) continue;
            const char *id = str_at(it, 3);
            if (!safe_id(id) || strlen(id) >= sizeof(h->cams[0].id)) continue;
            ha_camera_t *c = &h->cams[h->n_cams++];
            snprintf(c->id, sizeof(c->id), "%s", id);
            snprintf(c->group, sizeof(c->group), "%s", str_at(it, 1));
            snprintf(c->name, sizeof(c->name), "%s", str_at(it, 2));
            if (strcmp(c->group, last_g)) { /* every group gets its own number (areas share order 4) */
                last++;
                snprintf(last_g, sizeof(last_g), "%s", c->group);
            }
            c->gidx = (uint8_t)last;
        }
        h->gen++;
        unlock(h);
    }
    cJSON_Delete(parsed);
}

/* Per area with a climate entity: the humidity sensor not on an air
 * conditioner and the temperature on that same device (a room thermometer),
 * live: [[area_id, t x 10 | null, humidity], ...]. */
static void request_th(house_t *h)
{
    unsubscribe(h, &h->th_id);
    h->th_id = send_template(
        h, "{%- set cd = states.climate | map(attribute='entity_id') | map('device_id') | list -%}"
           "{%- set ns = namespace(o=[], seen=[]) -%}"
           "{%- for c in states.climate -%}{%- set a = area_id(c.entity_id) -%}"
           "{%- if a and a not in ns.seen -%}{%- set ns.seen = ns.seen + [a] -%}"
           "{%- set hs = namespace(e='') -%}"
           "{%- for e in area_entities(a) | select('match', 'sensor[.]') | select('is_state_attr', 'device_class', 'humidity')"
           " if not hs.e and device_id(e) not in cd and states(e) | is_number -%}{%- set hs.e = e -%}{%- endfor -%}"
           "{%- if hs.e -%}{%- set t = device_entities(device_id(hs.e)) | select('match', 'sensor[.]')"
           " | select('is_state_attr', 'device_class', 'temperature') | map('states') | select('is_number')"
           " | map('float') | list -%}"
           "{%- set ns.o = ns.o + [[a, ((t | first) * 10) | round(0) | int if t else none,"
           " states(hs.e) | float | round(0) | int]] -%}{%- endif -%}{%- endif -%}{%- endfor -%}{{ ns.o | tojson }}");
}

/* The irrigation board, live: only what the Dial shows (zones, relays,
 * commands, the levels and the pumps), not its many diagnostic sensors. */
static void request_irr(house_t *h)
{
    unsubscribe(h, &h->irr_id);
    h->irr_id = send_template(
        h, "{%- set L = states | selectattr('entity_id', 'search', '_(irrigacao|irrigation)_(zona_[0-9]|rele_[0-9][a-z0-9_]*"
           "|rega_ciclo_completo|rega_parar_tudo|agenda_pular_proxima_rega|agenda_ativa|rega_zona_ativa"
           "|rega_tempo_restante_da_zona|cisterna_nivel_painel|caixa_reserva_nivel_painel"
           "|painel_bomba_de_recalque_ligada|bomba_ligada|agenda_horario_1|zona_[0-9]_duracao)$') | list -%}"
           "[{%- for s in L[:32] -%}{%- set d = device_attr(s.entity_id, 'name') or '' -%}"
           "[{{ s.entity_id | tojson }},{{ (s.name | replace(d ~ ' ', '', 1)) | truncate(46, true, '', 0) | tojson }},"
           "{{ s.state | truncate(22, true, '', 0) | tojson }},{{ (s.attributes.get('unit_of_measurement') or '') | tojson }}]"
           "{{ ',' if not loop.last }}{%- endfor -%}]");
}

static void on_irr_result(house_t *h, const cJSON *res)
{
    cJSON *parsed = NULL;
    if (cJSON_IsString(res)) res = parsed = cJSON_Parse(res->valuestring);
    if (!h->irr) h->irr = heap_caps_calloc(HA_MAX_IRR, sizeof(ha_irr_t), MALLOC_CAP_SPIRAM);
    if (cJSON_IsArray(res) && h->irr) {
        lock(h);
        h->n_irr = 0;
        const cJSON *it;
        cJSON_ArrayForEach(it, res)
        {
            if (h->n_irr >= HA_MAX_IRR || !cJSON_IsArray(it)) continue;
            const char *id = str_at(it, 0);
            if (!safe_id(id) || strlen(id) >= sizeof(h->irr[0].id)) continue;
            ha_irr_t *x = &h->irr[h->n_irr++];
            snprintf(x->id, sizeof(x->id), "%s", id);
            snprintf(x->name, sizeof(x->name), "%s", str_at(it, 1));
            snprintf(x->state, sizeof(x->state), "%s", str_at(it, 2));
            snprintf(x->unit, sizeof(x->unit), "%s", str_at(it, 3));
        }
        h->gen++;
        unlock(h);
    }
    cJSON_Delete(parsed);
}

static void on_th_result(house_t *h, const cJSON *res)
{
    cJSON *parsed = NULL;
    if (cJSON_IsString(res)) res = parsed = cJSON_Parse(res->valuestring);
    if (cJSON_IsArray(res)) {
        lock(h);
        h->n_th = 0;
        const cJSON *it;
        cJSON_ArrayForEach(it, res)
        {
            if (h->n_th >= HA_MAX_TH || !cJSON_IsArray(it)) continue;
            const char *a = str_at(it, 0);
            if (!a[0] || strlen(a) >= sizeof(h->th[0].area)) continue;
            const cJSON *t = cJSON_GetArrayItem(it, 1), *u = cJSON_GetArrayItem(it, 2);
            snprintf(h->th[h->n_th].area, sizeof(h->th[0].area), "%s", a);
            h->th[h->n_th].t10 = cJSON_IsNumber(t) && fabs(t->valuedouble) < 1000 ? (int16_t)t->valueint : INT16_MIN;
            h->th[h->n_th].hum = cJSON_IsNumber(u) && u->valueint >= 0 && u->valueint <= 100 ? (int8_t)u->valueint : -1;
            h->n_th++;
        }
        h->gen++;
        unlock(h);
    }
    cJSON_Delete(parsed);
}

static void on_rooms_result(house_t *h, const cJSON *res)
{
    cJSON *parsed = NULL;
    if (cJSON_IsString(res)) res = parsed = cJSON_Parse(res->valuestring);
    if (cJSON_IsArray(res)) {
        lock(h);
        h->n_rooms = 0;
        const cJSON *it;
        cJSON_ArrayForEach(it, res)
        {
            if (h->n_rooms >= HA_MAX_ROOMS || !cJSON_IsArray(it)) continue;
            const char *id = str_at(it, 0);
            if (!safe_id(id) || strlen(id) >= sizeof(h->rooms[0].area_id)) continue;
            ha_room_t *r = &h->rooms[h->n_rooms++];
            snprintf(r->area_id, sizeof(r->area_id), "%s", id);
            snprintf(r->name, sizeof(r->name), "%s", str_at(it, 1));
            snprintf(r->floor, sizeof(r->floor), "%s", str_at(it, 2));
            const cJSON *n = cJSON_GetArrayItem(it, 3), *on = cJSON_GetArrayItem(it, 4);
            r->n = cJSON_IsNumber(n) ? (uint8_t)n->valueint : 0;
            r->on = cJSON_IsNumber(on) ? (uint8_t)on->valueint : 0;
            const char *all = str_at(it, 5), *lit = str_at(it, 6);
            r->partial = strlen(all) >= sizeof(r->ids) || strlen(lit) >= sizeof(r->ids_on);
            snprintf(r->ids, sizeof(r->ids), "%s", r->partial ? "" : all);
            snprintf(r->ids_on, sizeof(r->ids_on), "%s", r->partial ? "" : lit);
        }
        h->ev_us = h->rx_us;
        h->gen++;
        unlock(h);
    }
    cJSON_Delete(parsed);
}

static void on_template_result(house_t *h, const cJSON *res)
{
    cJSON *parsed = NULL;
    if (cJSON_IsString(res)) res = parsed = cJSON_Parse(res->valuestring);
    if (!cJSON_IsArray(res)) {
        cJSON_Delete(parsed);
        return;
    }
    /* Stable order: sorted ids, so the screen does not reshuffle. */
    base_t *v = psram_malloc(sizeof(base_t) * HA_MAX_BASE);
    if (!v) {
        cJSON_Delete(parsed);
        return;
    }
    memset(v, 0, sizeof(base_t) * HA_MAX_BASE); /* compared with memcmp below */
    int k = 0;
    const cJSON *it;
    cJSON_ArrayForEach(it, res)
    {
        if (k >= HA_MAX_BASE) break;
        const char *id = cJSON_IsString(it) ? it->valuestring : str_at(it, 0);
        if (!safe_id(id) || strlen(id) >= sizeof(v[0].id)) continue;
        snprintf(v[k].id, sizeof(v[k].id), "%s", id);
        snprintf(v[k].area_id, sizeof(v[k].area_id), "%s", cJSON_IsArray(it) ? str_at(it, 1) : "");
        snprintf(v[k].area, sizeof(v[k].area), "%s", cJSON_IsArray(it) ? str_at(it, 2) : "");
        snprintf(v[k].floor, sizeof(v[k].floor), "%s", cJSON_IsArray(it) ? str_at(it, 3) : "");
        k++;
    }
    qsort(v, k, sizeof(v[0]), cmp_base);
    bool same = k == h->n_base;
    for (int i = 0; same && i < k; i++) same = !memcmp(&v[i], &h->base[i], sizeof(v[i]));
    if (!same || !h->sub_id) {
        memcpy(h->base, v, sizeof(v[0]) * k);
        h->n_base = k;
        h->have_base = true;
        resubscribe(h);
    }
    free(v);
    cJSON_Delete(parsed);
}

/* ------------------------------------------------------------ energy */

static void copy_id(char *dst, size_t n, const cJSON *v)
{
    dst[0] = 0;
    if (cJSON_IsString(v) && safe_id(v->valuestring) && strlen(v->valuestring) < n) strcpy(dst, v->valuestring);
}

/* A power source: "stat_rate", or "power_config" (newer HA): {"stat_rate"},
   {"stat_rate_inverted"} or {"stat_rate_from", "stat_rate_to"}. HA's sign:
   grid > 0 importing, battery > 0 discharging. */
static bool rate_of(const cJSON *src, struct en_rate *o)
{
    memset(o, 0, sizeof(*o));
    const cJSON *pc = cJSON_GetObjectItem(src, "power_config");
    copy_id(o->r, sizeof(o->r), cJSON_GetObjectItem(pc, "stat_rate"));
    if (!o->r[0]) {
        copy_id(o->r, sizeof(o->r), cJSON_GetObjectItem(pc, "stat_rate_inverted"));
        o->inv = o->r[0] != 0;
    }
    if (!o->r[0]) {
        copy_id(o->f, sizeof(o->f), cJSON_GetObjectItem(pc, "stat_rate_from"));
        copy_id(o->t, sizeof(o->t), cJSON_GetObjectItem(pc, "stat_rate_to"));
        if (!o->f[0] || !o->t[0]) o->f[0] = o->t[0] = 0;
    }
    if (!o->r[0] && !o->f[0]) copy_id(o->r, sizeof(o->r), cJSON_GetObjectItem(src, "stat_rate"));
    return o->r[0] || o->f[0];
}

static int local_day(void)
{
    time_t t = time(NULL);
    struct tm tm;
    localtime_r(&t, &tm);
    return tm.tm_year > 120 ? tm.tm_yday + 1000 * tm.tm_year : -1; /* -1: no clock yet */
}

static void energy_stats(house_t *h)
{
    h->en_stat_us = esp_timer_get_time();
    int day = local_day();
    if (day != h->en_stat_day) { /* midnight: yesterday's numbers are not today's */
        h->en_stat_day = day;
        for (int i = 0; i < h->n_en_stat; i++) h->en_stat[i].kwh = NAN;
    }
    for (int i = 0; i < h->n_en_stat; i++) {
        char m[200];
        h->en_stat[i].req = h->next_id++;
        snprintf(m, sizeof(m),
                 "{\"id\":%d,\"type\":\"recorder/statistic_during_period\",\"statistic_id\":\"%s\","
                 "\"calendar\":{\"period\":\"day\"},\"types\":[\"change\"],\"units\":{\"energy\":\"kWh\"}}",
                 h->en_stat[i].req, h->en_stat[i].id);
        ws_send(h, m);
    }
}

static void energy_request(house_t *h)
{
    unsubscribe(h, &h->en_disc_id);
    unsubscribe(h, &h->en_tpl_id);
    h->en_prefs_id = h->next_id++;
    char m[64];
    snprintf(m, sizeof(m), "{\"id\":%d,\"type\":\"energy/get_prefs\"}", h->en_prefs_id);
    ws_send(h, m);
}

static cJSON *id_or_null(const char *id)
{
    return id[0] ? cJSON_CreateString(id) : cJSON_CreateNull();
}

static cJSON *rates_json(house_t *h, int k)
{
    cJSON *a = cJSON_CreateArray();
    for (int i = 0; i < h->n_en_src[k]; i++) {
        const struct en_rate *r = &h->en_src[k][i];
        cJSON *o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "r", r->r);
        cJSON_AddStringToObject(o, "f", r->f);
        cJSON_AddStringToObject(o, "t", r->t);
        cJSON_AddBoolToObject(o, "i", r->inv);
        cJSON_AddItemToArray(a, o);
    }
    return a;
}

/* The live template: only the ids it names, so HA re-renders it only when they
   change. Every value in W from its own unit; an unknown unit or state is null,
   never 0. One value per source, in order; phases keep their place. */
static void energy_subscribe(house_t *h, const char *soc, const cJSON *ph)
{
    unsubscribe(h, &h->en_tpl_id);
    cJSON *v = cJSON_CreateObject();
    cJSON_AddItemToObject(v, "pv", rates_json(h, EN_PV));
    cJSON_AddItemToObject(v, "grid", rates_json(h, EN_GRID));
    cJSON_AddItemToObject(v, "bat", rates_json(h, EN_BAT));
    cJSON_AddItemToObject(v, "soc", id_or_null(soc));
    cJSON *a = cJSON_AddArrayToObject(v, "ph");
    const cJSON *it;
    int n = 0;
    cJSON_ArrayForEach(it, ph)
    {
        if (n < 3 && cJSON_IsString(it) && safe_id(it->valuestring)) {
            cJSON_AddItemToArray(a, cJSON_CreateString(it->valuestring));
            n++;
        }
    }
    a = cJSON_AddArrayToObject(v, "loads");
    for (int i = 0; i < h->n_en_loads; i++) cJSON_AddItemToArray(a, cJSON_CreateString(h->en_loads[i]));
    h->en_tpl_id = send_template_vars(
        h,
        "{%- macro p(e) -%}{%- set k = {'W': 1, 'kW': 1000, 'MW': 1000000}.get(state_attr(e, 'unit_of_measurement'))"
        " if e else none -%}{%- if k is not none and states(e) | is_number -%}"
        "{{ (states(e) | float * k) | round(0) | int }}{%- else -%}null{%- endif -%}{%- endmacro -%}"
        "{%- macro r(s) -%}{%- if s.r -%}{%- set x = p(s.r) | string -%}"
        "{{ ((x | int) * (-1 if s.i else 1)) if x != 'null' else 'null' }}"
        "{%- elif s.f and s.t -%}{%- set a = p(s.f) | string -%}{%- set b = p(s.t) | string -%}"
        "{{ (a | int - b | int) if a != 'null' and b != 'null' else 'null' }}"
        "{%- else -%}null{%- endif -%}{%- endmacro -%}"
        "{%- macro l(x) -%}[{%- for s in x -%}{{ r(s) }}{{ ',' if not loop.last }}{%- endfor -%}]{%- endmacro -%}"
        "{\"pv\":{{ l(pv) }},\"grid\":{{ l(grid) }},\"bat\":{{ l(bat) }},"
        "\"soc\":{{ (states(soc) | float | round(0) | int) if soc and states(soc) | is_number else 'null' }},"
        "\"ph\":[{%- for e in ph -%}{{ p(e) }}{{ ',' if not loop.last }}{%- endfor -%}],"
        /* the meter's voltage and frequency next to each phase's power (Shelly Pro 3EM, GoodWe...) */
        /* the one sensor of that class on the phase's own device (a Shelly Pro 3EM
           has a device per phase), else the same name with _voltage / _frequency */
        "{%- macro q(e, c, u, m) -%}{%- set d = device_id(e) -%}"
        "{%- set l = (device_entities(d) | select('match', 'sensor[.]') | select('is_state_attr', 'device_class', c)"
        " | list) if d else [] -%}"
        "{%- set x = l[0] if l | count == 1 else e | regex_replace('_(active_)?power$', u) -%}"
        "{{ ((states(x) | float) * m) | round(0) | int if x != e and states(x) | is_number else 'null' }}{%- endmacro -%}"
        "\"phv\":[{%- for e in ph -%}{{ q(e, 'voltage', '_voltage', 1) }}{{ ',' if not loop.last }}{%- endfor -%}],"
        "\"phf\":[{%- for e in ph -%}{{ q(e, 'frequency', '_frequency', 10) }}{{ ',' if not loop.last }}{%- endfor -%}],"
        "\"loads\":[{%- for e in loads -%}[{{ (state_attr(e, 'friendly_name') or e)"
        " | regex_replace('^\\\\[[^\\\\]]*\\\\] *', '') | truncate(24, true, '', 0) | tojson }},{{ p(e) }}]"
        "{{ ',' if not loop.last }}{%- endfor -%}]}",
        v);
}

static void add_stat(house_t *h, const cJSON *v, int kind)
{
    if (h->n_en_stat >= EN_STATS) return;
    struct en_stat *st = &h->en_stat[h->n_en_stat];
    copy_id(st->id, sizeof(st->id), v);
    if (!st->id[0]) return;
    st->kind = (uint8_t)kind;
    st->req = 0;
    st->kwh = NAN;
    h->n_en_stat++;
}

static void on_energy_prefs(house_t *h, const cJSON *r)
{
    /* HA sends {"energy_sources": [{"type": "solar" | "grid" | "battery", ...}]};
       the per-kind lists ("solar_sources", ...) are read too, in case */
    static const char *const keys[EN_KINDS] = {"solar_sources", "grid_sources", "battery_sources"};
    static const char *const types[EN_KINDS] = {"solar", "grid", "battery"};
    const cJSON *all = cJSON_GetObjectItem(r, "energy_sources");
    if (!cJSON_IsArray(all)) all = NULL;
    h->en_prefs_id = 0;
    h->n_en_stat = 0;
    h->n_en_loads = 0;
    bool any = false;
    for (int k = 0; k < EN_KINDS; k++) {
        h->n_en_src[k] = 0;
        const cJSON *src;
        const cJSON *list = all ? all : cJSON_GetObjectItem(r, keys[k]);
        cJSON_ArrayForEach(src, list)
        {
            const cJSON *ty = cJSON_GetObjectItem(src, "type");
            if (all && (!cJSON_IsString(ty) || strcmp(ty->valuestring, types[k]))) continue;
            if (h->n_en_src[k] < EN_SRC && rate_of(src, &h->en_src[k][h->n_en_src[k]])) h->n_en_src[k]++;
            any = true; /* configured, even without a power sensor: its total still counts */
            if (k == EN_PV) {
                add_stat(h, cJSON_GetObjectItem(src, "stat_energy_from"), EN_T_PV);
            } else if (k == EN_BAT) {
                add_stat(h, cJSON_GetObjectItem(src, "stat_energy_from"), EN_T_BD);
                add_stat(h, cJSON_GetObjectItem(src, "stat_energy_to"), EN_T_BC);
            } else { /* grid: flat (newer HA) or the old flow_from / flow_to lists */
                const cJSON *f = cJSON_GetObjectItem(src, "stat_energy_from"), *it;
                if (f) add_stat(h, f, EN_T_IMP);
                else cJSON_ArrayForEach(it, cJSON_GetObjectItem(src, "flow_from")) add_stat(h, cJSON_GetObjectItem(it, "stat_energy_from"), EN_T_IMP);
                const cJSON *t = cJSON_GetObjectItem(src, "stat_energy_to");
                if (t) add_stat(h, t, EN_T_EXP);
                else cJSON_ArrayForEach(it, cJSON_GetObjectItem(src, "flow_to")) add_stat(h, cJSON_GetObjectItem(it, "stat_energy_to"), EN_T_EXP);
            }
        }
    }
    const cJSON *d;
    cJSON_ArrayForEach(d, cJSON_GetObjectItem(r, "device_consumption"))
    {
        if (h->n_en_loads >= HA_MAX_LOADS) break;
        struct en_rate lr;
        if (rate_of(d, &lr) && lr.r[0] && !lr.inv) {
            strcpy(h->en_loads[h->n_en_loads], lr.r);
            h->n_en_loads++;
        }
    }
    h->en_stat_day = local_day();
    lock(h);
    memset(&h->en, 0, sizeof(h->en));
    h->en.t_pv = h->en.t_imp = h->en.t_exp = h->en.t_bd = h->en.t_bc = h->en.t_home = NAN;
    h->en.n_src[0] = (uint8_t)h->n_en_src[EN_PV];
    h->en.n_src[1] = (uint8_t)h->n_en_src[EN_GRID];
    h->en.n_src[2] = (uint8_t)h->n_en_src[EN_BAT];
    h->gen++;
    unlock(h);
    if (!any) return;
    /* battery % (on the first battery's device) and the phases of the first grid meter (same id prefix) */
    const char *grid = h->n_en_src[EN_GRID] ? h->en_src[EN_GRID][0].r : "";
    const char *bat = h->n_en_src[EN_BAT] ? h->en_src[EN_BAT][0].r : "";
    cJSON *v = cJSON_CreateObject();
    cJSON_AddItemToObject(v, "grid", id_or_null(h->n_en_src[EN_GRID] == 1 ? grid : ""));
    cJSON_AddItemToObject(v, "bat", id_or_null(bat));
    h->en_disc_id = send_template_vars(
        h,
        "{%- set soc = ((device_entities(device_id(bat)) | select('is_state_attr', 'device_class', 'battery')"
        " | list) + [''])[0] if bat and device_id(bat) else '' -%}"
        "{%- set pre = (grid or '') | regex_replace('_power$', '') -%}"
        "{%- set ph = (states.sensor | selectattr('entity_id', 'search', '^' ~ pre ~ '_')"
        " | selectattr('attributes.device_class', 'eq', 'power') | map(attribute='entity_id')"
        " | reject('eq', grid) | sort | list)[:3] if grid else [] -%}"
        "{{ {'soc': soc, 'ph': ph} | tojson }}",
        v);
    energy_stats(h);
}

static void on_energy_disc(house_t *h, const cJSON *res)
{
    unsubscribe(h, &h->en_disc_id); /* one shot */
    cJSON *parsed = NULL;
    if (cJSON_IsString(res)) res = parsed = cJSON_Parse(res->valuestring);
    char soc[64];
    copy_id(soc, sizeof(soc), cJSON_GetObjectItem(res, "soc"));
    energy_subscribe(h, soc, cJSON_GetObjectItem(res, "ph"));
    cJSON_Delete(parsed);
}

static bool get_w(const cJSON *o, const char *k, int32_t *out)
{
    const cJSON *v = k ? cJSON_GetObjectItem(o, k) : o;
    if (!cJSON_IsNumber(v) || !isfinite(v->valuedouble) || fabs(v->valuedouble) > 1e9) return false;
    *out = (int32_t)v->valuedouble;
    return true;
}

/* sum of a kind's sources: every one known, or not known */
static bool sum_w(const cJSON *arr, int n_src, int32_t *out, bool *partial)
{
    if (!n_src) return false;
    int32_t sum = 0;
    int known = 0;
    const cJSON *it;
    cJSON_ArrayForEach(it, arr)
    {
        int32_t w;
        if (get_w(it, NULL, &w)) sum += w, known++;
    }
    if (known != n_src) {
        if (known) *partial = true;
        return false;
    }
    *out = sum;
    return true;
}

static void on_energy_result(house_t *h, const cJSON *res)
{
    cJSON *parsed = NULL;
    if (cJSON_IsString(res)) res = parsed = cJSON_Parse(res->valuestring);
    if (cJSON_IsObject(res)) {
        lock(h);
        ha_energy_t *e = &h->en;
        bool part = false;
        e->has_pv = sum_w(cJSON_GetObjectItem(res, "pv"), h->n_en_src[EN_PV], &e->pv, &part);
        e->has_grid = sum_w(cJSON_GetObjectItem(res, "grid"), h->n_en_src[EN_GRID], &e->grid, &part);
        e->has_bat = sum_w(cJSON_GetObjectItem(res, "bat"), h->n_en_src[EN_BAT], &e->bat, &part);
        int32_t soc = 0;
        e->has_soc = get_w(res, "soc", &soc) && soc >= 0 && soc <= 100;
        e->soc = (int8_t)(e->has_soc ? soc : 0);
        /* the house = what comes in minus what goes out: only with every source known */
        bool all = (!h->n_en_src[EN_PV] || e->has_pv) && (!h->n_en_src[EN_GRID] || e->has_grid) &&
                   (!h->n_en_src[EN_BAT] || e->has_bat);
        bool some = e->has_pv || e->has_grid || e->has_bat;
        int32_t home = (e->has_pv ? e->pv : 0) + (e->has_grid ? e->grid : 0) + (e->has_bat ? e->bat : 0);
        if (all && some && home < 0 && home > -50) home = 0; /* sensors a moment apart */
        e->home_ok = all && some && home >= 0;
        e->home = e->home_ok ? home : 0;
        e->partial = part || (some && !all) || (all && some && home < 0);
        e->n_ph = 0;
        const cJSON *it;
        cJSON_ArrayForEach(it, cJSON_GetObjectItem(res, "ph"))
        {
            if (e->n_ph >= 3) break;
            if (!get_w(it, NULL, &e->ph[e->n_ph])) e->ph[e->n_ph] = INT32_MIN; /* keeps its letter */
            e->n_ph++;
        }
        for (int k = 0; k < 3; k++) {
            int32_t x;
            e->ph_v[k] = get_w(cJSON_GetArrayItem(cJSON_GetObjectItem(res, "phv"), k), NULL, &x) && x > 0 && x < 1000 ? (int16_t)x : 0;
            e->ph_hz10[k] = get_w(cJSON_GetArrayItem(cJSON_GetObjectItem(res, "phf"), k), NULL, &x) && x > 0 && x < 1000 ? (int16_t)x : 0;
        }
        e->n_loads = 0;
        cJSON_ArrayForEach(it, cJSON_GetObjectItem(res, "loads"))
        {
            if (e->n_loads >= HA_MAX_LOADS) break;
            snprintf(e->loads[e->n_loads].name, sizeof(e->loads[0].name), "%s", str_at(it, 0));
            if (!get_w(cJSON_GetArrayItem(it, 1), NULL, &e->loads[e->n_loads].w)) e->loads[e->n_loads].w = INT32_MIN;
            e->n_loads++;
        }
        e->ok = h->n_en_src[EN_PV] || h->n_en_src[EN_GRID] || h->n_en_src[EN_BAT];
        e->at_us = esp_timer_get_time();
        h->gen++;
        unlock(h);
    }
    cJSON_Delete(parsed);
}

/* today's totals: each kind is the sum of its statistics, all of them known */
static void energy_today(house_t *h)
{
    ha_energy_t *e = &h->en;
    float *t[EN_T_N] = {&e->t_pv, &e->t_imp, &e->t_exp, &e->t_bd, &e->t_bc};
    bool cfg[EN_T_N] = {false}, part = false, all = true, any = false;
    for (int k = 0; k < EN_T_N; k++) {
        float sum = 0;
        int n = 0, known = 0;
        for (int i = 0; i < h->n_en_stat; i++) {
            if (h->en_stat[i].kind != k) continue;
            n++;
            if (!isnan(h->en_stat[i].kwh)) sum += h->en_stat[i].kwh, known++;
        }
        cfg[k] = n > 0;
        *t[k] = n && known == n ? sum : NAN;
        if (n && known && known != n) part = true;
        if (n && known != n) all = false;
        any |= !isnan(*t[k]);
    }
    e->has_today = any;
    e->today_partial = part || (any && !all);
    /* the house today: solar + import + discharge - export - charge, only with all of them */
    float home = 0;
    for (int k = 0; k < EN_T_N; k++)
        if (cfg[k]) home += (k == EN_T_EXP || k == EN_T_BC) ? -*t[k] : *t[k];
    e->t_home = any && all ? (home < 0 ? 0 : home) : NAN;
}

static void on_energy_stat(house_t *h, int i, const cJSON *r, bool ok)
{
    h->en_stat[i].req = 0;
    const cJSON *c = cJSON_GetObjectItem(r, "change");
    lock(h);
    /* a failed answer makes it unknown, not the old number */
    h->en_stat[i].kwh = ok && cJSON_IsNumber(c) && isfinite(c->valuedouble) ? (float)c->valuedouble : NAN;
    energy_today(h);
    h->gen++;
    unlock(h);
}

static int energy_stat_index(house_t *h, int id)
{
    for (int i = 0; id && i < h->n_en_stat; i++) {
        if (h->en_stat[i].req == id) return i;
    }
    return -1;
}

static void on_message(house_t *h, const char *data, size_t len)
{
    h->st_msgs++;
    cJSON *m = cJSON_ParseWithLength(data, len);
    if (!m) return;
    const cJSON *type = cJSON_GetObjectItem(m, "type");
    const char *t = cJSON_IsString(type) ? type->valuestring : "";
    int id = cJSON_GetObjectItem(m, "id") ? cJSON_GetObjectItem(m, "id")->valueint : 0;

    if (!strcmp(t, "auth_required")) {
        char *a = psram_malloc(HA_TOK_LEN + 48);
        if (a) {
            snprintf(a, HA_TOK_LEN + 48, "{\"type\":\"auth\",\"access_token\":\"%s\"}", h->token);
            ws_send(h, a);
            memset(a, 0, HA_TOK_LEN + 48);
            free(a);
        }
    } else if (!strcmp(t, "auth_ok")) {
        const cJSON *v = cJSON_GetObjectItem(m, "ha_version");
        char msg[48];
        snprintf(msg, sizeof(msg), "conectado%s%s", cJSON_IsString(v) ? " · HA " : "",
                 cJSON_IsString(v) ? v->valuestring : "");
        h->epoch++;
        h->st_connects++;
        h->st_online_us = esp_timer_get_time();
        set_conn(h, HA_ONLINE, msg);
        ESP_LOGI(TAG, "%s: %s", s_names[h->house], msg);
        h->meta_failed = false;
        request_meta(h);
        request_rooms(h);
        request_th(h);
        request_irr(h);
        request_cams(h);
        if (h->watch_on) watch_request(h);
        energy_request(h);
    } else if (!strcmp(t, "auth_invalid")) {
        set_conn(h, HA_AUTH_FAILED, "token recusado: troque em dialos.local");
        ESP_LOGW(TAG, "%s: token refused", s_names[h->house]);
    } else if (!strcmp(t, "event")) {
        const cJSON *ev = cJSON_GetObjectItem(m, "event");
        if (id && (id == h->sub_id || id == h->watch_sub_id)) on_entities_event(h, ev, id == h->sub_id);
        else if (id && id == h->tpl_id) on_template_result(h, cJSON_GetObjectItem(ev, "result"));
        else if (id && id == h->rooms_id) on_rooms_result(h, cJSON_GetObjectItem(ev, "result"));
        else if (id && id == h->th_id) on_th_result(h, cJSON_GetObjectItem(ev, "result"));
        else if (id && id == h->irr_id) on_irr_result(h, cJSON_GetObjectItem(ev, "result"));
        else if (id && id == h->cams_id) on_cams_result(h, cJSON_GetObjectItem(ev, "result"));
        else if (id && id == h->watch_tpl_id) on_watch_result(h, cJSON_GetObjectItem(ev, "result"));
        else if (id && id == h->en_disc_id) on_energy_disc(h, cJSON_GetObjectItem(ev, "result"));
        else if (id && id == h->en_tpl_id) on_energy_result(h, cJSON_GetObjectItem(ev, "result"));
    } else if (!strcmp(t, "result")) {
        bool ok = cJSON_IsTrue(cJSON_GetObjectItem(m, "success"));
        for (int i = 0; id && i < HA_INFLIGHT; i++) {
            if (h->inflight[i].id != id) continue;
            h->inflight[i].id = 0; /* answered (an error is reported below) */
            uint32_t ms = (uint32_t)((esp_timer_get_time() - h->inflight[i].t) / 1000);
            h->st_rsum += ms;
            h->st_rn++;
            if (ms > h->st_rmax) h->st_rmax = ms;
            if (!ok) h->st_err++;
        }
        int si = energy_stat_index(h, id);
        if (ok && id && id == h->en_prefs_id) on_energy_prefs(h, cJSON_GetObjectItem(m, "result"));
        else if (si >= 0) on_energy_stat(h, si, cJSON_GetObjectItem(m, "result"), ok);
        if (!ok) {
            const cJSON *err = cJSON_GetObjectItem(cJSON_GetObjectItem(m, "error"), "message");
            const char *em = cJSON_IsString(err) ? err->valuestring : "erro";
            ESP_LOGW(TAG, "%s: request %d failed: %s", s_names[h->house], id, em);
            if (id == h->tpl_id) {
                h->tpl_id = 0;
                h->meta_failed = true;
                if (h->ents_cfg[0]) subscribe_cfg(h); /* no areas, but the list still works */
                else set_conn(h, HA_ONLINE, "rótulos exigem HA 2024.4+: liste as entidades em dialos.local");
            } else if (id == h->en_prefs_id || si >= 0) {
                if (id == h->en_prefs_id) h->en_prefs_id = 0; /* no energy dashboard (or no rights): no Energia */
            } else if (id == h->cams_id) {
                h->cams_id = 0; /* no cameras */
            } else if (id == h->en_disc_id) {
                h->en_disc_id = 0;
                energy_subscribe(h, "", NULL); /* without the battery % and phases */
            } else if (id == h->en_tpl_id) {
                h->en_tpl_id = 0;
            } else if (id == h->irr_id) {
                h->irr_id = 0; /* no irrigation board */
            } else if (id == h->th_id) {
                h->th_id = 0; /* no room thermometers: the air conditioners alone */
            } else if (id == h->rooms_id || id == h->watch_tpl_id) {
                if (id == h->rooms_id) h->rooms_id = 0; /* no rooms: the lights come from the panel only */
                else h->watch_tpl_id = 0, h->watch_ready = true;
            } else {
                lock(h);
                snprintf(h->err, sizeof(h->err), "%s", em);
                h->has_err = true;
                h->gen++;
                unlock(h);
            }
        }
    }
    cJSON_Delete(m);
}

static void ws_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    house_t *h = arg;
    esp_websocket_event_data_t *d = data;
    switch (id) {
    case WEBSOCKET_EVENT_CONNECTED:
        xSemaphoreTakeRecursive(h->proto, portMAX_DELAY);
        h->next_id = 1;
        h->sub_id = h->tpl_id = h->rooms_id = h->watch_tpl_id = h->watch_sub_id = h->th_id = h->irr_id = 0;
        h->en_prefs_id = h->en_disc_id = h->en_tpl_id = 0;
        h->cams_id = 0;
        for (int i = 0; i < EN_STATS; i++) h->en_stat[i].req = 0;
        h->have_base = false;
        h->watch_ready = false;
        h->synced = false;
        xSemaphoreGiveRecursive(h->proto);
        set_conn(h, HA_CONNECTING, "autenticando…");
        break;
    case WEBSOCKET_EVENT_DISCONNECTED:
    case WEBSOCKET_EVENT_CLOSED:
    case WEBSOCKET_EVENT_ERROR: {
        xSemaphoreTakeRecursive(h->proto, portMAX_DELAY);
        h->synced = false;
        bool lost = false;
        for (int i = 0; i < HA_INFLIGHT; i++) {
            lost |= h->inflight[i].id != 0;
            h->st_lost += h->inflight[i].id != 0;
            h->inflight[i].id = 0;
        }
        if (h->st_online_us) h->st_drops++;
        h->st_online_us = 0;
        xSemaphoreGiveRecursive(h->proto);
        if (lost) report(h, "a conexão caiu: confira se o comando foi feito");
        if (h->conn != HA_AUTH_FAILED) {
            char msg[64];
            if (d && d->error_handle.esp_ws_handshake_status_code) {
                snprintf(msg, sizeof(msg), "HTTP %d: confira o endereço", d->error_handle.esp_ws_handshake_status_code);
            } else if (d && d->error_handle.esp_tls_last_esp_err) {
                snprintf(msg, sizeof(msg), "sem conexão (TLS 0x%x)", (unsigned)d->error_handle.esp_tls_last_esp_err);
            } else {
                snprintf(msg, sizeof(msg), "sem conexão · tentando de novo");
            }
            set_conn(h, HA_OFFLINE, msg);
        }
        break;
    }
    case WEBSOCKET_EVENT_DATA:
        if (d->op_code != 0x1 && d->op_code != 0x0) break; /* text and continuation only */
        if (d->payload_len <= 0 || d->payload_len > HA_RX_MAX) break;
        if ((size_t)d->payload_len + 1 > h->rx_cap) {
            char *n = heap_caps_realloc(h->rx, d->payload_len + 1, MALLOC_CAP_SPIRAM);
            if (!n) break;
            h->rx = n;
            h->rx_cap = d->payload_len + 1;
        }
        if (d->payload_offset + d->data_len > d->payload_len) break;
        memcpy(h->rx + d->payload_offset, d->data_ptr, d->data_len);
        if (d->payload_offset + d->data_len == d->payload_len) {
            xSemaphoreTakeRecursive(h->proto, portMAX_DELAY);
            h->rx_us = esp_timer_get_time();
            on_message(h, h->rx, d->payload_len);
            xSemaphoreGiveRecursive(h->proto);
        }
        break;
    default:
        break;
    }
}

/* ------------------------------------------------------------ engine task */

static void ws_uri(const char *url, char *out, size_t n)
{
    const char *rest = url;
    const char *scheme = "ws://";
    if (!strncmp(url, "https://", 8)) scheme = "wss://", rest = url + 8;
    else if (!strncmp(url, "http://", 7)) rest = url + 7;
    else if (!strncmp(url, "wss://", 6)) scheme = "wss://", rest = url + 6;
    else if (!strncmp(url, "ws://", 5)) rest = url + 5;
    char host[HA_URL_LEN];
    snprintf(host, sizeof(host), "%s", rest);
    size_t l = strlen(host);
    while (l && host[l - 1] == '/') host[--l] = 0;
    if (l > 14 && !strcmp(host + l - 14, "/api/websocket")) host[l - 14] = 0;
    snprintf(out, n, "%s%s/api/websocket", scheme, host);
}

static void ws_stop(house_t *h)
{
    if (!h->ws) return;
    esp_websocket_client_stop(h->ws);
    esp_websocket_client_destroy(h->ws);
    h->ws = NULL;
}

static bool in_use(house_t *h)
{
    if (net_radio_off()) return false; /* screen dark on battery: no Wi-Fi at all */
    return h->users > 0 || esp_timer_get_time() - h->unused_us < HA_LINGER_US;
}

static void cmd_free(cmd_t *c)
{
    free(c->tgt);
    c->tgt = NULL;
}

/* Sends now (connected and synced). Takes c->tgt. */
static void send_call(house_t *h, cmd_t *c)
{
    char *m = c->tgt ? psram_malloc(strlen(c->tgt) + 256) : NULL;
    if (!m) {
        report(h, "sem memória para o comando");
        cmd_free(c);
        return;
    }
    int id = h->next_id++;
    sprintf(m,
            "{\"id\":%d,\"type\":\"call_service\",\"domain\":\"%s\",\"service\":\"%s\","
            "\"target\":%s%s%s}",
            id, c->domain, c->service, c->tgt, c->data[0] ? ",\"service_data\":" : "", c->data);
    cmd_free(c);
    if (ws_send(h, m) < 0) {
        free(m);
        h->st_lost++;
        report(h, "falha ao enviar: não foi feito");
        return;
    }
    free(m);
    h->st_calls++;
    /* followed until HA answers: its error is shown, no answer is reported */
    int slot = 0;
    for (int i = 0; i < HA_INFLIGHT; i++) {
        if (!h->inflight[i].id) {
            slot = i;
            break;
        }
        if (h->inflight[i].t < h->inflight[slot].t) slot = i;
    }
    h->inflight[slot].id = id;
    h->inflight[slot].t = esp_timer_get_time();
}

/* A call while not connected or not synced: a critical one is refused, a
 * light waits up to HA_HOLD_US (the newest value per target only). Takes c->tgt. */
static void hold_call(house_t *h, cmd_t *c)
{
    if (c->critical) {
        report(h, "sem conexão com o HA: não enviado");
        cmd_free(c);
        return;
    }
    for (int i = 0; i < h->n_held; i++) {
        cmd_t *o = &h->held[i];
        if (!strcmp(o->domain, c->domain) && !strcmp(o->service, c->service) && o->tgt && c->tgt &&
            !strcmp(o->tgt, c->tgt)) {
            cmd_free(o);
            *o = *c; /* a slider: only its last value */
            return;
        }
    }
    if (h->n_held == HA_HELD) {
        cmd_free(&h->held[0]);
        memmove(&h->held[0], &h->held[1], (HA_HELD - 1) * sizeof(cmd_t));
        h->n_held--;
        report(h, "muitos comandos sem conexão: o mais antigo foi descartado");
    }
    h->held[h->n_held++] = *c;
}

static void call_cmd(house_t *h, cmd_t *c)
{
    if (h->conn == HA_ONLINE && h->synced && h->ws) send_call(h, c);
    else hold_call(h, c);
}

/* Synced (ws task, proto held): what waited goes out, unless too old. */
static void flush_held(house_t *h)
{
    int64_t now = esp_timer_get_time();
    for (int i = 0; i < h->n_held; i++) {
        if (now - h->held[i].t_us <= HA_HOLD_US) send_call(h, &h->held[i]);
        else cmd_free(&h->held[i]);
    }
    h->n_held = 0;
}

/* Engine, each second (proto held): held calls past their time and calls HA never answered. */
static void expire(house_t *h)
{
    int64_t now = esp_timer_get_time();
    int k = 0, dropped = 0;
    for (int i = 0; i < h->n_held; i++) {
        if (now - h->held[i].t_us > HA_HOLD_US) {
            cmd_free(&h->held[i]);
            dropped++;
            h->st_lost++;
        } else {
            h->held[k++] = h->held[i];
        }
    }
    h->n_held = k;
    if (dropped) report(h, "o HA não conectou: comando não enviado");
    bool late = false;
    for (int i = 0; i < HA_INFLIGHT; i++) {
        if (h->inflight[i].id && now - h->inflight[i].t > HA_REPLY_US) {
            h->inflight[i].id = 0;
            late = true;
            h->st_lost++;
        }
    }
    if (late) report(h, "o HA não respondeu: confira se foi feito");
}

/* A command that arrived while not connected: keep what it changes. */
static bool offline_cmd(house_t *h, const cmd_t *c)
{
    if (c->kind == CMD_RECONFIG) return true;
    if (c->kind == CMD_WATCH) {
        snprintf(h->watch_areas, sizeof(h->watch_areas), "%s", c->target);
        h->watch_on = true;
    } else if (c->kind == CMD_UNWATCH) {
        h->watch_on = false;
        h->watch_ready = false;
        h->n_watch = 0;
    } else if (c->kind == CMD_CALL) {
        cmd_t x = *c;
        xSemaphoreTakeRecursive(h->proto, portMAX_DELAY);
        if (in_use(h)) hold_call(h, &x); /* connecting: lights wait a little */
        else {
            report(h, "sem conexão com o HA: não enviado");
            cmd_free(&x);
        }
        xSemaphoreGiveRecursive(h->proto);
    }
    return false;
}


static void engine_task(void *arg)
{
    house_t *h = arg;
    cmd_t c;
    bool clear = true;
    for (;;) {
        load_config(h);
        if (clear) {
            lock(h);
            h->n_ent = 0;
            unlock(h);
            clear = false;
        }
        if (!h->url[0] || !h->token[0]) {
            set_conn(h, HA_UNCONFIGURED, "configure em dialos.local");
            while (xQueueReceive(h->q, &c, portMAX_DELAY) == pdTRUE && c.kind != CMD_RECONFIG) {
                if (c.kind == CMD_CALL) {
                    cmd_free(&c);
                    report(h, "HA não configurado: não enviado");
                }
            }
            clear = true;
            continue;
        }
        bool reconfig = false;
        /* Connected only while a screen uses this house (ha_use). The entities
         * stay cached in between, so the app opens on the last known state. */
        while (!in_use(h)) {
            if (h->conn != HA_IDLE) set_conn(h, HA_IDLE, "desconectado: conecta ao abrir o app");
            if (xQueueReceive(h->q, &c, pdMS_TO_TICKS(5000)) == pdTRUE && offline_cmd(h, &c)) {
                reconfig = true;
                break;
            }
        }
        if (reconfig) {
            clear = true;
            continue;
        }
        for (;;) {
            net_state_t n;
            net_get_state(&n);
            if (n.connected || !in_use(h)) break;
            if (h->conn != HA_WAIT_WIFI) set_conn(h, HA_WAIT_WIFI, "aguardando Wi-Fi");
            xSemaphoreTakeRecursive(h->proto, portMAX_DELAY);
            expire(h);
            xSemaphoreGiveRecursive(h->proto);
            if (xQueueReceive(h->q, &c, pdMS_TO_TICKS(1000)) == pdTRUE && offline_cmd(h, &c)) {
                reconfig = true;
                break;
            }
        }
        if (reconfig) {
            clear = true;
            continue;
        }
        if (!in_use(h)) continue;

        /* static: the engine's stack also carries TLS writes (requests from the UI) */
        static char s_uri[HA_HOUSES][HA_URL_LEN + 24];
        static esp_websocket_client_config_t s_wc[HA_HOUSES];
        char *uri = s_uri[h->house];
        ws_uri(h->url, uri, sizeof(s_uri[0]));
        esp_websocket_client_config_t *wcp = &s_wc[h->house];
        *wcp = (esp_websocket_client_config_t){
            .uri = uri,
            .crt_bundle_attach = esp_crt_bundle_attach,
            .buffer_size = 4096,
            .task_stack = 6144,
            .task_prio = 4,
            .task_core_id_set = true,
            .task_core_id = 0, /* with Wi-Fi; core 1 is the UI */
            .task_name = h->house ? "ha_sp" : "ha_ara",
            .reconnect_timeout_ms = 5000,
            .network_timeout_ms = 10000,
            .ping_interval_sec = 20,
            .pingpong_timeout_sec = 70,
        };
        h->ws = esp_websocket_client_init(wcp);
        if (!h->ws) {
            set_conn(h, HA_OFFLINE, "sem memória para a conexão");
            vTaskDelay(pdMS_TO_TICKS(10000));
            continue;
        }
        esp_websocket_register_events(h->ws, WEBSOCKET_EVENT_ANY, ws_event, h);
        set_conn(h, HA_CONNECTING, "conectando…");
        ESP_LOGI(TAG, "%s: %s", s_names[h->house], uri);
        esp_websocket_client_start(h->ws);

        for (;;) {
            if (xQueueReceive(h->q, &c, pdMS_TO_TICKS(1000)) != pdTRUE) {
                xSemaphoreTakeRecursive(h->proto, portMAX_DELAY);
                expire(h);
                xSemaphoreGiveRecursive(h->proto);
                if (!in_use(h)) break; /* nothing shows this house: hang up */
                /* A refused token will not get better by retrying. */
                if (h->conn == HA_AUTH_FAILED && esp_websocket_client_is_connected(h->ws)) {
                    esp_websocket_client_stop(h->ws);
                }
                /* today's energy: HA statistics move every 5 min */
                if (h->conn == HA_ONLINE && h->en.ok &&
                    (esp_timer_get_time() - h->en_stat_us > 300000000LL || local_day() != h->en_stat_day)) {
                    xSemaphoreTakeRecursive(h->proto, portMAX_DELAY);
                    energy_stats(h);
                    xSemaphoreGiveRecursive(h->proto);
                }
                continue;
            }
            if (c.kind == CMD_RECONFIG) {
                clear = true;
                break;
            }
            if (c.kind == CMD_USE) continue;
            xSemaphoreTakeRecursive(h->proto, portMAX_DELAY);
            if (c.kind == CMD_REFRESH) {
                if (h->conn == HA_ONLINE && !h->meta_failed) request_meta(h);
                if (h->conn == HA_ONLINE) request_cams(h);
            } else if (c.kind == CMD_WATCH) {
                snprintf(h->watch_areas, sizeof(h->watch_areas), "%s", c.target);
                h->watch_on = true;
                if (h->conn == HA_ONLINE) watch_request(h);
            } else if (c.kind == CMD_UNWATCH) {
                h->watch_on = false;
                h->watch_ready = false;
                unsubscribe(h, &h->watch_tpl_id);
                unsubscribe(h, &h->watch_sub_id);
                watch_drop(h);
                h->n_watch = 0;
            } else if (c.kind == CMD_RESUB) {
                if (h->conn == HA_ONLINE && h->have_base) resubscribe(h);
            } else {
                call_cmd(h, &c);
            }
            xSemaphoreGiveRecursive(h->proto);
        }
        ws_stop(h);
        xSemaphoreTakeRecursive(h->proto, portMAX_DELAY);
        h->synced = false;
        if (!in_use(h)) {
            for (int i = 0; i < h->n_held; i++) cmd_free(&h->held[i]);
            h->n_held = 0;
        }
        xSemaphoreGiveRecursive(h->proto);
        if (!clear) ESP_LOGI(TAG, "%s: idle, disconnected", s_names[h->house]);
    }
}

/* ------------------------------------------------------------ API */

void ha_start(void)
{
    /* cJSON trees of HA messages can be large: keep them out of internal RAM. */
    cJSON_Hooks hooks = {.malloc_fn = psram_malloc, .free_fn = free};
    cJSON_InitHooks(&hooks);
    for (int i = 0; i < HA_HOUSES; i++) {
        house_t *h = &s_h[i];
        h->house = i;
        h->mtx = xSemaphoreCreateMutex();
        h->proto = xSemaphoreCreateRecursiveMutex();
        h->q = xQueueCreate(8, sizeof(cmd_t));
        h->unused_us = -HA_LINGER_US; /* idle from boot until an app opens */
        /* 6 KB: refresh/watch/calls go out from here through TLS (opening Casa sends a refresh) */
        xTaskCreatePinnedToCore(engine_task, i ? "ha_sp_eng" : "ha_ara_eng", 6144, h, 3, &h->task, 0);
    }
}

void ha_use(int house, bool on)
{
    if (house < 0 || house >= HA_HOUSES || !s_h[house].q) return;
    house_t *h = &s_h[house];
    lock(h);
    if (on) h->users++;
    else if (h->users > 0 && --h->users == 0) h->unused_us = esp_timer_get_time();
    unlock(h);
    if (on) {
        cmd_t c = {.kind = CMD_USE}; /* wakes the engine out of its idle wait */
        xQueueSend(h->q, &c, 0);
    }
}

const char *ha_house_name(int house)
{
    return house >= 0 && house < HA_HOUSES ? s_names[house] : "?";
}

bool ha_configured(int house)
{
    return house >= 0 && house < HA_HOUSES && s_h[house].conn != HA_UNCONFIGURED;
}

ha_conn_t ha_status(int house, char *msg, size_t msg_len)
{
    house_t *h = &s_h[house];
    if (!h->mtx) {
        if (msg && msg_len) snprintf(msg, msg_len, "iniciando");
        return HA_UNCONFIGURED;
    }
    lock(h);
    ha_conn_t c = h->conn;
    if (msg && msg_len) snprintf(msg, msg_len, "%s", h->msg);
    unlock(h);
    return c;
}

int ha_entities(int house, ha_entity_t *out, int max)
{
    house_t *h = &s_h[house];
    if (!h->mtx) return 0;
    lock(h);
    int n = h->n_ent < max ? h->n_ent : max;
    memcpy(out, h->ent, n * sizeof(*out));
    unlock(h);
    return n;
}

int ha_stack_free(int house)
{
    if (house < 0 || house >= HA_HOUSES || !s_h[house].task) return -1;
    return (int)uxTaskGetStackHighWaterMark(s_h[house].task);
}

uint32_t ha_generation(int house)
{
    return s_h[house].gen;
}

esp_err_t ha_call(int house, const char *domain, const char *service, const char *entity_id,
                  const char *data_json)
{
    if (house < 0 || house >= HA_HOUSES || !s_h[house].q) return ESP_ERR_INVALID_STATE;
    if (!safe_id(domain) || !safe_id(service) || !safe_id(entity_id)) return ESP_ERR_INVALID_ARG;
    return ha_call_target(house, domain, service, "entity_id", &entity_id, 1, data_json);
}

static bool critical_domain(const char *d)
{
    static const char *const crit[] = {"alarm_control_panel", "lock", "cover", "siren", "valve"};
    for (size_t i = 0; i < sizeof(crit) / sizeof(crit[0]); i++) {
        if (!strcmp(d, crit[i])) return true;
    }
    return false;
}

#define HA_TGT_MAX 1024

esp_err_t ha_call_target(int house, const char *domain, const char *service, const char *key,
                         const char *const *ids, int n, const char *data_json)
{
    if (house < 0 || house >= HA_HOUSES || !s_h[house].q) return ESP_ERR_INVALID_STATE;
    if (!safe_id(domain) || !safe_id(service) || !safe_id(key) || n < 1) return ESP_ERR_INVALID_ARG;
    cmd_t c = {.kind = CMD_CALL, .critical = critical_domain(domain), .t_us = esp_timer_get_time()};
    snprintf(c.domain, sizeof(c.domain), "%s", domain);
    snprintf(c.service, sizeof(c.service), "%s", service);
    if (data_json && *data_json) {
        if (strlen(data_json) >= sizeof(c.data) || data_json[0] != '{') return ESP_ERR_INVALID_ARG;
        snprintf(c.data, sizeof(c.data), "%s", data_json);
    }
    char *t = psram_malloc(HA_TGT_MAX);
    if (!t) return ESP_ERR_NO_MEM;
    size_t l = (size_t)snprintf(t, HA_TGT_MAX, "{\"%s\":%s", key, n > 1 ? "[" : "");
    for (int i = 0; i < n; i++) {
        size_t need = strlen(ids[i]) + 6;
        if (!safe_id(ids[i]) || l + need >= HA_TGT_MAX) {
            free(t);
            return safe_id(ids[i]) ? ESP_ERR_INVALID_SIZE : ESP_ERR_INVALID_ARG;
        }
        l += (size_t)snprintf(t + l, HA_TGT_MAX - l, "%s\"%s\"", i ? "," : "", ids[i]);
    }
    snprintf(t + l, HA_TGT_MAX - l, "%s}", n > 1 ? "]" : "");
    c.tgt = t;
    if (xQueueSend(s_h[house].q, &c, 0) != pdTRUE) {
        free(t);
        return ESP_ERR_TIMEOUT;
    }
    return ESP_OK;
}

bool ha_synced(int house)
{
    return house >= 0 && house < HA_HOUSES && s_h[house].conn == HA_ONLINE && s_h[house].synced;
}

uint32_t ha_epoch(int house)
{
    return house >= 0 && house < HA_HOUSES ? s_h[house].epoch : 0;
}

void ha_refresh(int house)
{
    if (house < 0 || house >= HA_HOUSES || !s_h[house].q) return;
    cmd_t c = {.kind = CMD_REFRESH};
    xQueueSend(s_h[house].q, &c, 0);
}

bool ha_take_error(int house, char *msg, size_t len)
{
    house_t *h = &s_h[house];
    if (!h->mtx) return false;
    lock(h);
    bool r = h->has_err;
    if (r) snprintf(msg, len, "%s", h->err);
    h->has_err = false;
    unlock(h);
    return r;
}

void ha_set_extra(int house, const char *const *ids, int n)
{
    if (house < 0 || house >= HA_HOUSES || !s_h[house].mtx) return;
    house_t *h = &s_h[house];
    lock(h);
    bool same = n == h->n_extra;
    for (int i = 0; same && i < n; i++) same = !strcmp(ids[i], h->extra[i]);
    h->n_extra = 0;
    for (int i = 0; i < n && h->n_extra < HA_MAX_EXTRA; i++) {
        if (safe_id(ids[i]) && strlen(ids[i]) < sizeof(h->extra[0])) strcpy(h->extra[h->n_extra++], ids[i]);
    }
    unlock(h);
    if (!same) {
        cmd_t c = {.kind = CMD_RESUB};
        xQueueSend(h->q, &c, 0);
    }
}

int ha_entity_get(int house, const char *id, ha_entity_t *out)
{
    if (house < 0 || house >= HA_HOUSES || !s_h[house].mtx) return -1;
    house_t *h = &s_h[house];
    lock(h);
    int i = find_ent(h, id);
    if (i >= 0) *out = h->ent[i];
    unlock(h);
    return i;
}

int64_t ha_event_us(int house)
{
    return house >= 0 && house < HA_HOUSES ? s_h[house].ev_us : 0;
}

bool ha_area_th(int house, const char *area_id, int *t10, int *hum)
{
    if (house < 0 || house >= HA_HOUSES || !s_h[house].mtx || !area_id || !area_id[0]) return false;
    house_t *h = &s_h[house];
    bool found = false;
    lock(h);
    for (int i = 0; i < h->n_th; i++) {
        if (strcmp(h->th[i].area, area_id)) continue;
        *t10 = h->th[i].t10;
        *hum = h->th[i].hum;
        found = true;
        break;
    }
    unlock(h);
    return found;
}

int ha_irrigation(int house, ha_irr_t *out, int max)
{
    if (house < 0 || house >= HA_HOUSES || !s_h[house].mtx) return 0;
    house_t *h = &s_h[house];
    lock(h);
    int n = h->irr && h->n_irr < max ? h->n_irr : h->irr ? max : 0;
    if (n) memcpy(out, h->irr, n * sizeof(*out));
    unlock(h);
    return n;
}

int ha_rooms(int house, ha_room_t *out, int max)
{
    if (house < 0 || house >= HA_HOUSES || !s_h[house].mtx) return 0;
    house_t *h = &s_h[house];
    lock(h);
    int n = h->n_rooms < max ? h->n_rooms : max;
    memcpy(out, h->rooms, n * sizeof(*out));
    unlock(h);
    return n;
}

void ha_watch_lights(int house, const char *const *area_ids, int n)
{
    if (house < 0 || house >= HA_HOUSES || !s_h[house].q) return;
    cmd_t c = {.kind = CMD_WATCH};
    size_t l = 0;
    for (int i = 0; i < n; i++) {
        if (!safe_id(area_ids[i]) || l + strlen(area_ids[i]) + 2 >= sizeof(c.target)) continue;
        l += (size_t)snprintf(c.target + l, sizeof(c.target) - l, "%s%s", l ? "," : "", area_ids[i]);
    }
    if (n > 0 && !l) return; /* no usable area: do not fall back to "every light that is on" */
    s_h[house].watch_ready = false;
    xQueueSend(s_h[house].q, &c, pdMS_TO_TICKS(50));
}

void ha_unwatch(int house)
{
    if (house < 0 || house >= HA_HOUSES || !s_h[house].q) return;
    cmd_t c = {.kind = CMD_UNWATCH};
    xQueueSend(s_h[house].q, &c, pdMS_TO_TICKS(50));
}

bool ha_watch_ready(int house)
{
    return house >= 0 && house < HA_HOUSES && s_h[house].watch_ready;
}

bool ha_energy(int house, ha_energy_t *out)
{
    if (house < 0 || house >= HA_HOUSES || !s_h[house].mtx) return false;
    house_t *h = &s_h[house];
    lock(h);
    *out = h->en;
    unlock(h);
    return out->ok;
}

int ha_cameras(int house, ha_camera_t *out, int max)
{
    if (house < 0 || house >= HA_HOUSES || !s_h[house].mtx) return 0;
    house_t *h = &s_h[house];
    lock(h);
    int n = h->n_cams < max ? h->n_cams : max;
    memcpy(out, h->cams, n * sizeof(*out));
    unlock(h);
    return n;
}

#define HA_JPEG_MAX (768 * 1024)

/* One kept-alive connection to HA for the camera (cam task only): the frames
 * follow each other on the same socket, without a new TCP/TLS handshake. */
static esp_http_client_handle_t s_cam_cl;
static int s_cam_house = -1;

void ha_camera_close(void)
{
    if (s_cam_cl) {
        esp_http_client_close(s_cam_cl);
        esp_http_client_cleanup(s_cam_cl);
        s_cam_cl = NULL;
    }
    s_cam_house = -1;
}

/* One request on the kept connection. ESP_ERR_INVALID_RESPONSE: the socket was
 * gone before anything came back, worth one retry on a new connection. */
static esp_err_t cam_get(const char *url, const char *auth, uint8_t **jpeg, size_t *len)
{
    esp_http_client_handle_t cl = s_cam_cl;
    if (esp_http_client_set_url(cl, url) != ESP_OK) return ESP_FAIL;
    esp_http_client_set_header(cl, "Authorization", auth);
    if (esp_http_client_open(cl, 0) != ESP_OK) return ESP_ERR_INVALID_RESPONSE;
    int64_t total = esp_http_client_fetch_headers(cl);
    int st = esp_http_client_get_status_code(cl);
    if (total < 0 || st <= 0) return ESP_ERR_INVALID_RESPONSE;
    if (st != 200) return st == 401 || st == 403 ? ESP_ERR_INVALID_STATE : ESP_ERR_NOT_FOUND;
    if (total > HA_JPEG_MAX) return ESP_ERR_INVALID_SIZE;
    size_t got = 0, cap = total > 0 ? (size_t)total : 128 * 1024;
    uint8_t *buf = heap_caps_malloc(cap, MALLOC_CAP_SPIRAM);
    int64_t until = esp_timer_get_time() + 10000000; /* the whole image, not each read */
    while (buf && esp_timer_get_time() < until) {
        if (got == cap) { /* chunked: grow */
            if (cap >= HA_JPEG_MAX) break;
            size_t nc = cap * 2 > HA_JPEG_MAX ? HA_JPEG_MAX : cap * 2;
            uint8_t *n = heap_caps_realloc(buf, nc, MALLOC_CAP_SPIRAM);
            if (!n) break;
            buf = n;
            cap = nc;
        }
        int n = esp_http_client_read(cl, (char *)buf + got, cap - got);
        if (n <= 0) break;
        got += n;
        if (total > 0 && got == (size_t)total) break;
    }
    if (!buf || !got || (total > 0 && got != (size_t)total) || !esp_http_client_is_complete_data_received(cl)) {
        free(buf);
        return ESP_FAIL;
    }
    /* a JPEG starts with SOI (a cut image is caught by the length checks above;
       some cameras pad after EOI, so the end is not checked) */
    if (got < 4 || buf[0] != 0xFF || buf[1] != 0xD8) {
        free(buf);
        return ESP_ERR_INVALID_SIZE;
    }
    *jpeg = buf;
    *len = got;
    return ESP_OK;
}

/* plain HTTP with the token: the WebSocket session need not be up (it may
   still be reconnecting after the screen woke). *url = "http(s)://host[:port]"
   with room for a path; *auth = "Bearer ..."; both freed by the caller. */
static esp_err_t cam_prepare(house_t *h, char **url_out, char **auth_out)
{
    ha_conn_t cs = h->conn;
    if (cs == HA_AUTH_FAILED) return ESP_ERR_INVALID_STATE;
    if (cs == HA_UNCONFIGURED || cs == HA_WAIT_WIFI || !in_use(h)) return ESP_ERR_NOT_FINISHED;
    /* http(s)://host[:port] from the configured address (ws:// works too) */
    const char *rest = h->url, *scheme = "http://";
    if (!strncmp(rest, "https://", 8)) scheme = "https://", rest += 8;
    else if (!strncmp(rest, "http://", 7)) rest += 7;
    else if (!strncmp(rest, "wss://", 6)) scheme = "https://", rest += 6;
    else if (!strncmp(rest, "ws://", 5)) rest += 5;
    char host[HA_URL_LEN];
    snprintf(host, sizeof(host), "%s", rest);
    char *slash = strchr(host, '/');
    if (slash) *slash = 0;
    char *url = psram_malloc(HA_URL_LEN + 160);
    char *auth = psram_malloc(HA_TOK_LEN + 16);
    if (!url || !auth) {
        free(url);
        free(auth);
        return ESP_ERR_NO_MEM;
    }
    snprintf(url, HA_URL_LEN + 160, "%s%s", scheme, host);
    snprintf(auth, HA_TOK_LEN + 16, "Bearer %s", h->token);
    *url_out = url;
    *auth_out = auth;
    return ESP_OK;
}

esp_err_t ha_camera_jpeg(int house, const char *id, int width, uint8_t **jpeg, size_t *len)
{
    *jpeg = NULL;
    *len = 0;
    if (house < 0 || house >= HA_HOUSES || !s_h[house].mtx || !safe_id(id)) return ESP_ERR_INVALID_ARG;
    house_t *h = &s_h[house];
    char *url, *auth;
    esp_err_t pr = cam_prepare(h, &url, &auth);
    if (pr != ESP_OK) return pr;
    size_t ul = strlen(url);
    snprintf(url + ul, HA_URL_LEN + 160 - ul, "/api/camera_proxy/%s?width=%d", id, width);
    esp_err_t r = ESP_FAIL;
    for (int attempt = 0; attempt < 2; attempt++) {
        if (s_cam_cl && s_cam_house != house) ha_camera_close();
        bool fresh = !s_cam_cl;
        if (fresh) {
            esp_http_client_config_t c = {.url = url, .crt_bundle_attach = esp_crt_bundle_attach,
                                          .timeout_ms = 8000, .buffer_size = 4096, .buffer_size_tx = 1024,
                                          .keep_alive_enable = true};
            s_cam_cl = esp_http_client_init(&c);
            if (!s_cam_cl) break;
            s_cam_house = house;
        }
        r = cam_get(url, auth, jpeg, len);
        if (r == ESP_OK) break;
        ha_camera_close(); /* anything left on the socket is unusable */
        /* a kept socket the server had closed: once more on a new one */
        if (fresh || r != ESP_ERR_INVALID_RESPONSE) break;
    }
    if (r == ESP_ERR_INVALID_RESPONSE) r = ESP_FAIL;
    memset(auth, 0, HA_TOK_LEN + 16);
    free(auth);
    free(url);
    return r;
}

/* Live: HA's MJPEG (/api/camera_proxy_stream, one still every 0.5 s at most,
   sent only when it changed): multipart, each part with a Content-Length.
   Not resized by HA: only for the light streams (UniFi low, Reolink fluent). */
#define MJ_HDR 512
#define MJ_IDLE_US (20LL * 1000000) /* no byte for this long: dead */

esp_err_t ha_camera_stream(int house, const char *id, bool (*on_jpeg)(uint8_t *jpg, size_t len, void *ctx),
                           void *ctx)
{
    if (house < 0 || house >= HA_HOUSES || !s_h[house].mtx || !safe_id(id) || !on_jpeg) return ESP_ERR_INVALID_ARG;
    house_t *h = &s_h[house];
    char *url, *auth;
    esp_err_t r = cam_prepare(h, &url, &auth);
    if (r != ESP_OK) return r;
    size_t ul = strlen(url);
    snprintf(url + ul, HA_URL_LEN + 160 - ul, "/api/camera_proxy_stream/%s?interval=0.5", id);
    esp_http_client_config_t c = {.url = url, .crt_bundle_attach = esp_crt_bundle_attach, .timeout_ms = 8000,
                                  .buffer_size = 4096, .buffer_size_tx = 1024};
    esp_http_client_handle_t cl = esp_http_client_init(&c);
    char *hdr = psram_malloc(MJ_HDR);
    uint8_t *buf = NULL;
    size_t cap = 0;
    r = ESP_FAIL;
    if (!cl || !hdr) {
        r = ESP_ERR_NO_MEM;
        goto out;
    }
    esp_http_client_set_header(cl, "Authorization", auth);
    if (esp_http_client_open(cl, 0) != ESP_OK) goto out;
    memset(auth, 0, HA_TOK_LEN + 16);
    if (esp_http_client_fetch_headers(cl) < 0) goto out;
    int st = esp_http_client_get_status_code(cl);
    if (st != 200) {
        r = st == 401 || st == 403 ? ESP_ERR_INVALID_STATE : ESP_ERR_NOT_SUPPORTED;
        goto out;
    }
    esp_http_client_set_timeout_ms(cl, 500); /* short reads: the caller is asked often */
    int64_t last = esp_timer_get_time();
    size_t hn = 0, want = 0, got = 0;
    bool body = false;
    for (;;) {
        int n;
        if (!body) {
            n = esp_http_client_read(cl, hdr + hn, 1);
        } else {
            n = esp_http_client_read(cl, (char *)buf + got, want - got);
        }
        int64_t now = esp_timer_get_time();
        if (n == -ESP_ERR_HTTP_EAGAIN || n == 0) {
            if (n == 0 && esp_http_client_is_complete_data_received(cl)) break; /* HA ended it */
            if (!on_jpeg(NULL, 0, ctx)) {
                r = ESP_OK;
                break;
            }
            if (now - last > MJ_IDLE_US) {
                r = ESP_ERR_TIMEOUT;
                break;
            }
            continue;
        }
        if (n < 0) break;
        last = now;
        if (!body) {
            hn++;
            if (hn >= MJ_HDR - 1) break; /* not a part header */
            if (hn < 4 || memcmp(hdr + hn - 4, "\r\n\r\n", 4)) continue;
            hdr[hn] = 0;
            const char *cls = strcasestr(hdr, "content-length:");
            long L = cls ? strtol(cls + 15, NULL, 10) : -1;
            if (L <= 0 || L > HA_JPEG_MAX) break;
            want = (size_t)L;
            if (want > cap) {
                uint8_t *nb = heap_caps_realloc(buf, want, MALLOC_CAP_SPIRAM);
                if (!nb) {
                    r = ESP_ERR_NO_MEM;
                    break;
                }
                buf = nb;
                cap = want;
            }
            got = 0;
            body = true;
            continue;
        }
        got += n;
        if (got < want) continue;
        body = false;
        hn = 0;
        if (want < 4 || buf[0] != 0xFF || buf[1] != 0xD8) continue; /* not a JPEG: skip the part */
        if (!on_jpeg(buf, want, ctx)) {
            r = ESP_OK;
            break;
        }
    }
out:
    if (cl) {
        esp_http_client_close(cl);
        esp_http_client_cleanup(cl);
    }
    memset(auth, 0, HA_TOK_LEN + 16);
    free(auth);
    free(url);
    free(hdr);
    free(buf);
    return r;
}

void ha_stats(int house, ha_stats_t *o)
{
    memset(o, 0, sizeof(*o));
    if (house < 0 || house >= HA_HOUSES) return;
    house_t *h = &s_h[house];
    o->conn = h->conn;
    o->synced = h->synced;
    o->connects = h->st_connects;
    o->drops = h->st_drops;
    o->msgs = h->st_msgs;
    o->calls = h->st_calls;
    o->call_err = h->st_err;
    o->call_lost = h->st_lost;
    o->reply_ms_avg = h->st_rn ? (uint32_t)(h->st_rsum / h->st_rn) : 0;
    o->reply_ms_max = h->st_rmax;
    int64_t on = h->st_online_us;
    o->online_s = on ? (uint32_t)((esp_timer_get_time() - on) / 1000000) : 0;
    o->stack_free = h->task ? (uint32_t)uxTaskGetStackHighWaterMark(h->task) : 0;
}
