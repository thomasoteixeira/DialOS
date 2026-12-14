/*
 * Home Assistant engine (see ha.h).
 *
 * Per house: one engine task (config, Wi-Fi wait, outgoing calls) and the
 * esp_websocket_client task, whose event handler parses what HA sends and
 * updates the entity cache. The UI only copies the cache.
 *
 *   -> auth_required          <- auth {access_token}
 *   -> auth_ok                <- subscribe_entities {entity_ids}   (list saved in the web UI)
 *                             <- render_template label_entities('dial')  (no list saved)
 *   -> event (template)       <- subscribe_entities with that list
 *   -> event {a, c, r}        cache: add / change (diff) / remove
 */
#include "ha.h"

#include "esp_attr.h" /* EXT_RAM_BSS_ATTR: big tables in PSRAM, internal RAM is for TLS */
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "esp_crt_bundle.h"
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

enum { CMD_CALL, CMD_RECONFIG, CMD_REFRESH, CMD_RESUB };

typedef struct {
    uint8_t kind;
    char domain[24];
    char service[32];
    char entity[64];
    char data[96];
} cmd_t;

typedef struct {
    int house;
    SemaphoreHandle_t mtx;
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
    char base[HA_MAX_ENT][64];
    int n_base;
    bool have_base;
    /* entities the installed app packages use (mtx) */
    char extra[HA_MAX_EXTRA][64];
    int n_extra;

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
    e->has_n1 = e->has_n2 = e->needs_code = false;
    e->features = 0;
    e->unit[0] = e->dclass[0] = 0;
    apply_attrs(e, cJSON_GetObjectItem(o, "a"));
}

static void on_entities_event(house_t *h, const cJSON *ev)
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
    unlock(h);
}

/* ------------------------------------------------------------ protocol */

static void add_ent(house_t *h, const char *id, bool panel)
{
    if (h->n_ent >= HA_MAX_ENT) return;
    int i = find_ent(h, id);
    if (i >= 0) {
        h->ent[i].in_panel |= panel;
        return;
    }
    ha_entity_t *e = &h->ent[h->n_ent++];
    memset(e, 0, sizeof(*e));
    snprintf(e->id, sizeof(e->id), "%s", id);
    snprintf(e->name, sizeof(e->name), "%s", id);
    e->in_panel = panel;
}

/* Subscribe to the stored base list plus the packages' extras. */
static void resubscribe(house_t *h)
{
    lock(h);
    h->n_ent = 0;
    for (int i = 0; i < h->n_base; i++) add_ent(h, h->base[i], true);
    for (int i = 0; i < h->n_extra; i++) add_ent(h, h->extra[i], false);
    int n = h->n_ent;
    h->gen++;
    unlock(h);

    if (h->sub_id) {
        cJSON *u = cJSON_CreateObject();
        cJSON_AddNumberToObject(u, "id", h->next_id++);
        cJSON_AddStringToObject(u, "type", "unsubscribe_events");
        cJSON_AddNumberToObject(u, "subscription", h->sub_id);
        ws_send_json(h, u);
        h->sub_id = 0;
    }
    if (!h->n_base) set_conn(h, HA_ONLINE, "nenhuma entidade: marque com o rótulo \"dial\" no HA");
    if (!n) return;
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

static void subscribe(house_t *h, cJSON *ids)
{
    h->n_base = 0;
    h->have_base = true;
    const cJSON *it;
    cJSON_ArrayForEach(it, ids)
    {
        if (!cJSON_IsString(it) || h->n_base >= HA_MAX_ENT) continue;
        snprintf(h->base[h->n_base++], sizeof(h->base[0]), "%s", it->valuestring);
    }
    resubscribe(h);
}

static int cmp_str(const void *a, const void *b)
{
    return strcmp(*(const char *const *)a, *(const char *const *)b);
}

/* Entity list from the web UI: "light.sala, switch.bomba\nsensor.x" */
static void subscribe_cfg(house_t *h)
{
    cJSON *ids = cJSON_CreateArray();
    char buf[HA_ENT_LEN];
    snprintf(buf, sizeof(buf), "%s", h->ents_cfg);
    for (char *t = strtok(buf, ", \n\r\t;"); t; t = strtok(NULL, ", \n\r\t;")) {
        for (char *p = t; *p; p++) *p = (char)tolower((unsigned char)*p);
        if (safe_id(t) && strchr(t, '.')) cJSON_AddItemToArray(ids, cJSON_CreateString(t));
    }
    subscribe(h, ids);
    cJSON_Delete(ids);
}

static void request_label_list(house_t *h)
{
    if (h->tpl_id) {
        char u[96];
        snprintf(u, sizeof(u), "{\"id\":%d,\"type\":\"unsubscribe_events\",\"subscription\":%d}", h->next_id++,
                 h->tpl_id);
        ws_send(h, u);
    }
    h->tpl_id = h->next_id++;
    char m[160];
    snprintf(m, sizeof(m),
             "{\"id\":%d,\"type\":\"render_template\",\"template\":\"{{ label_entities('dial') | tojson }}\"}",
             h->tpl_id);
    ws_send(h, m);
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
    int n = cJSON_GetArraySize(res);
    if (n > HA_MAX_ENT) n = HA_MAX_ENT;
    const char *v[HA_MAX_ENT];
    int k = 0;
    for (int i = 0; i < n; i++) {
        const cJSON *it = cJSON_GetArrayItem(res, i);
        if (cJSON_IsString(it) && safe_id(it->valuestring)) v[k++] = it->valuestring;
    }
    qsort(v, k, sizeof(v[0]), cmp_str);
    bool same = k == h->n_base;
    for (int i = 0; same && i < k; i++) same = !strcmp(v[i], h->base[i]);
    if (!same || !h->sub_id) {
        cJSON *ids = cJSON_CreateArray();
        for (int i = 0; i < k; i++) cJSON_AddItemToArray(ids, cJSON_CreateString(v[i]));
        subscribe(h, ids);
        cJSON_Delete(ids);
    }
    cJSON_Delete(parsed);
}

static void on_message(house_t *h, const char *data, size_t len)
{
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
        set_conn(h, HA_ONLINE, msg);
        ESP_LOGI(TAG, "%s: %s", s_names[h->house], msg);
        if (h->ents_cfg[0]) subscribe_cfg(h);
        else request_label_list(h);
    } else if (!strcmp(t, "auth_invalid")) {
        set_conn(h, HA_AUTH_FAILED, "token recusado: troque em dialos.local");
        ESP_LOGW(TAG, "%s: token refused", s_names[h->house]);
    } else if (!strcmp(t, "event")) {
        const cJSON *ev = cJSON_GetObjectItem(m, "event");
        if (id && id == h->sub_id) on_entities_event(h, ev);
        else if (id && id == h->tpl_id) on_template_result(h, cJSON_GetObjectItem(ev, "result"));
    } else if (!strcmp(t, "result")) {
        if (!cJSON_IsTrue(cJSON_GetObjectItem(m, "success"))) {
            const cJSON *err = cJSON_GetObjectItem(cJSON_GetObjectItem(m, "error"), "message");
            const char *em = cJSON_IsString(err) ? err->valuestring : "erro";
            ESP_LOGW(TAG, "%s: request %d failed: %s", s_names[h->house], id, em);
            if (id == h->tpl_id) {
                set_conn(h, HA_ONLINE, "rótulos exigem HA 2024.4+: liste as entidades em dialos.local");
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
        h->sub_id = h->tpl_id = 0;
        h->have_base = false;
        xSemaphoreGiveRecursive(h->proto);
        set_conn(h, HA_CONNECTING, "autenticando…");
        break;
    case WEBSOCKET_EVENT_DISCONNECTED:
    case WEBSOCKET_EVENT_CLOSED:
    case WEBSOCKET_EVENT_ERROR:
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

static void send_call(house_t *h, const cmd_t *c)
{
    if (h->conn != HA_ONLINE || !h->ws) {
        lock(h);
        snprintf(h->err, sizeof(h->err), "sem conexão com o HA");
        h->has_err = true;
        h->gen++;
        unlock(h);
        return;
    }
    char m[320];
    snprintf(m, sizeof(m),
             "{\"id\":%d,\"type\":\"call_service\",\"domain\":\"%s\",\"service\":\"%s\","
             "\"target\":{\"entity_id\":\"%s\"}%s%s}",
             h->next_id++, c->domain, c->service, c->entity, c->data[0] ? ",\"service_data\":" : "", c->data);
    if (ws_send(h, m) < 0) {
        lock(h);
        snprintf(h->err, sizeof(h->err), "falha ao enviar");
        h->has_err = true;
        h->gen++;
        unlock(h);
    }
}

static void engine_task(void *arg)
{
    house_t *h = arg;
    cmd_t c;
    for (;;) {
        load_config(h);
        lock(h);
        h->n_ent = 0;
        unlock(h);
        if (!h->url[0] || !h->token[0]) {
            set_conn(h, HA_UNCONFIGURED, "configure em dialos.local");
            while (xQueueReceive(h->q, &c, portMAX_DELAY) == pdTRUE && c.kind != CMD_RECONFIG) {
            }
            continue;
        }
        bool reconfig = false;
        for (;;) {
            net_state_t n;
            net_get_state(&n);
            if (n.connected) break;
            if (h->conn != HA_WAIT_WIFI) set_conn(h, HA_WAIT_WIFI, "aguardando Wi-Fi");
            if (xQueueReceive(h->q, &c, pdMS_TO_TICKS(1000)) == pdTRUE && c.kind == CMD_RECONFIG) {
                reconfig = true;
                break;
            }
        }
        if (reconfig) continue;

        char uri[HA_URL_LEN + 24];
        ws_uri(h->url, uri, sizeof(uri));
        esp_websocket_client_config_t wc = {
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
        h->ws = esp_websocket_client_init(&wc);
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
                /* A refused token will not get better by retrying. */
                if (h->conn == HA_AUTH_FAILED && esp_websocket_client_is_connected(h->ws)) {
                    esp_websocket_client_stop(h->ws);
                }
                continue;
            }
            if (c.kind == CMD_RECONFIG) break;
            xSemaphoreTakeRecursive(h->proto, portMAX_DELAY);
            if (c.kind == CMD_REFRESH) {
                if (h->conn == HA_ONLINE && !h->ents_cfg[0]) request_label_list(h);
            } else if (c.kind == CMD_RESUB) {
                if (h->conn == HA_ONLINE && h->have_base) resubscribe(h);
            } else {
                send_call(h, &c);
            }
            xSemaphoreGiveRecursive(h->proto);
        }
        ws_stop(h);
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
        xTaskCreatePinnedToCore(engine_task, i ? "ha_sp_eng" : "ha_ara_eng", 4096, h, 3, NULL, 0);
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

uint32_t ha_generation(int house)
{
    return s_h[house].gen;
}

esp_err_t ha_call(int house, const char *domain, const char *service, const char *entity_id,
                  const char *data_json)
{
    if (house < 0 || house >= HA_HOUSES || !s_h[house].q) return ESP_ERR_INVALID_STATE;
    if (!safe_id(domain) || !safe_id(service) || !safe_id(entity_id)) return ESP_ERR_INVALID_ARG;
    cmd_t c = {.kind = CMD_CALL};
    snprintf(c.domain, sizeof(c.domain), "%s", domain);
    snprintf(c.service, sizeof(c.service), "%s", service);
    snprintf(c.entity, sizeof(c.entity), "%s", entity_id);
    if (data_json && *data_json) {
        if (strlen(data_json) >= sizeof(c.data) || data_json[0] != '{') return ESP_ERR_INVALID_ARG;
        snprintf(c.data, sizeof(c.data), "%s", data_json);
    }
    return xQueueSend(s_h[house].q, &c, 0) == pdTRUE ? ESP_OK : ESP_ERR_TIMEOUT;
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
