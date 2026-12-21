#include "webauth.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "dial_ui.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "idle.h"
#include "lwip/sockets.h"
#include "net.h"
#include "ui.h"

static const char *TAG = "webauth";

#define TOKEN_IDLE_US (30LL * 60 * 1000000) /* a session lasts this long after its last use */
#define ASK_US (60LL * 1000000)             /* the question on the Dial waits this long */

typedef enum { A_NONE, A_PENDING, A_ALLOWED, A_DENIED } ask_t;

static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static struct {
    ask_t state;
    uint32_t id;
    int64_t since;
    char ip[16];
    bool fetched; /* the token went to the browser that asked */
} s_ask;
static char s_token[33];
static int64_t s_token_used;

static lv_obj_t *s_box;
static lv_timer_t *s_box_timer;

/* ------------------------------------------------------------ the question on the Dial (UI task) */

static void box_close(void)
{
    if (s_box_timer) lv_timer_delete(s_box_timer);
    s_box_timer = NULL;
    if (s_box) lv_obj_delete(s_box);
    s_box = NULL;
}

static void answer(bool yes)
{
    portENTER_CRITICAL(&s_mux);
    bool pending = s_ask.state == A_PENDING;
    if (pending) {
        s_ask.state = yes ? A_ALLOWED : A_DENIED;
        if (yes) {
            uint8_t r[16];
            esp_fill_random(r, sizeof(r));
            for (int i = 0; i < 16; i++) sprintf(&s_token[i * 2], "%02x", r[i]);
            s_token_used = esp_timer_get_time();
            s_ask.fetched = false;
        }
    }
    portEXIT_CRITICAL(&s_mux);
    if (pending) ESP_LOGI(TAG, "%s %s", yes ? "allowed" : "denied", s_ask.ip);
    dial_haptic_play(yes ? DIAL_HAPTIC_SOFT : DIAL_HAPTIC_CLICK);
    box_close();
}

static void yes_cb(lv_event_t *e)
{
    answer(true);
}

static void no_cb(lv_event_t *e)
{
    answer(false);
}

static void box_tick(lv_timer_t *t)
{
    if (esp_timer_get_time() - s_ask.since > ASK_US) answer(false);
}

static lv_obj_t *round_btn(lv_obj_t *p, const char *icon, uint32_t color, lv_event_cb_t cb)
{
    lv_obj_t *b = ui_round_button(p, 84, &dial_font_28, icon);
    lv_obj_set_style_bg_color(b, lv_color_hex(color), 0);
    lv_obj_set_style_text_color(lv_obj_get_child(b, 0), lv_color_white(), 0);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, NULL);
    return b;
}

static void box_open(void)
{
    box_close();
    s_box = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(s_box);
    lv_obj_set_size(s_box, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(s_box, DIAL_COLOR_BG, 0);
    lv_obj_set_style_bg_opa(s_box, LV_OPA_COVER, 0);
    lv_obj_set_clickable(s_box, true); /* nothing under it gets the taps */
    lv_obj_set_scrollable(s_box, false);
    lv_obj_t *h = ui_hero(s_box, 92, 0x3B82F6, &dial_icons_56, DIAL_I56_SHIELD);
    lv_obj_set_clickable(h, false);
    lv_obj_align(h, LV_ALIGN_CENTER, 0, -104);
    lv_obj_t *t = ui_label(s_box, &dial_font_28, DIAL_COLOR_TEXT, "Permitir acesso?");
    lv_obj_align(t, LV_ALIGN_CENTER, 0, -26);
    lv_obj_t *s = ui_label(s_box, &dial_font_16, DIAL_COLOR_MUTED, "");
    lv_label_set_text_fmt(s, "navegador em %s\nmudar ajustes e atualizar por 30 min", s_ask.ip);
    lv_obj_set_style_text_align(s, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(s, LV_ALIGN_CENTER, 0, 18);
    lv_obj_t *no = round_btn(s_box, LV_SYMBOL_CLOSE, 0x3A4150, no_cb);
    lv_obj_align(no, LV_ALIGN_CENTER, -56, 96);
    lv_obj_t *yes = round_btn(s_box, LV_SYMBOL_OK, 0x22A06B, yes_cb);
    lv_obj_align(yes, LV_ALIGN_CENTER, 56, 96);
    s_box_timer = lv_timer_create(box_tick, 1000, NULL);
}

static void ask_async(void *arg)
{
    idle_wake();
    dial_haptic_play(DIAL_HAPTIC_BUZZ);
    box_open();
}

/* ------------------------------------------------------------ HTTP side */

static void peer_ip(httpd_req_t *req, char *out, size_t n)
{
    struct sockaddr_in6 a;
    socklen_t l = sizeof(a);
    snprintf(out, n, "?");
    if (getpeername(httpd_req_to_sockfd(req), (struct sockaddr *)&a, &l) != 0) return;
    if (a.sin6_family == AF_INET6) {
        /* IPv4 mapped: the last 4 bytes */
        const uint8_t *b = (const uint8_t *)&a.sin6_addr + 12;
        snprintf(out, n, "%u.%u.%u.%u", b[0], b[1], b[2], b[3]);
    } else if (a.sin6_family == AF_INET) {
        const struct sockaddr_in *v4 = (const struct sockaddr_in *)&a;
        inet_ntoa_r(v4->sin_addr, out, n);
    }
}

static bool token_ok(httpd_req_t *req)
{
    char t[40];
    if (httpd_req_get_hdr_value_str(req, "X-Dial-Token", t, sizeof(t)) != ESP_OK) return false;
    int64_t now = esp_timer_get_time();
    portENTER_CRITICAL(&s_mux);
    bool ok = s_token[0] && strlen(t) == 32 && !memcmp(t, s_token, 32) && now - s_token_used < TOKEN_IDLE_US;
    if (ok) s_token_used = now; /* a session in use stays open */
    portEXIT_CRITICAL(&s_mux);
    return ok;
}

bool webauth_allowed(httpd_req_t *req)
{
    if (!strcmp(req->uri, "/api/auth/request")) return true;
    net_state_t n;
    net_get_state(&n);
    if (n.ap_mode && !strncmp(req->uri, "/api/wifi", 9)) return true; /* setup network: in front of the Dial */
    return token_ok(req);
}

esp_err_t webauth_h_request(httpd_req_t *req)
{
    char ip[16];
    peer_ip(req, ip, sizeof(ip));
    int64_t now = esp_timer_get_time();
    portENTER_CRITICAL(&s_mux);
    bool busy = s_ask.state == A_PENDING && now - s_ask.since < ASK_US;
    if (!busy) {
        s_ask.state = A_PENDING;
        s_ask.id = esp_random() | 1;
        s_ask.since = now;
        snprintf(s_ask.ip, sizeof(s_ask.ip), "%s", ip);
    }
    uint32_t id = s_ask.id;
    portEXIT_CRITICAL(&s_mux);
    if (!busy) { /* to the UI task */
        dial_ui_lock();
        lv_async_call(ask_async, NULL);
        dial_ui_unlock();
    }
    char b[48];
    snprintf(b, sizeof(b), "{\"ok\":true,\"id\":%lu}", (unsigned long)id);
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, b);
}

esp_err_t webauth_h_status(httpd_req_t *req)
{
    char q[48] = "", v[16] = "";
    httpd_req_get_url_query_str(req, q, sizeof(q));
    httpd_resp_set_type(req, "application/json");
    if (httpd_query_key_value(q, "check", v, sizeof(v)) == ESP_OK) {
        return httpd_resp_sendstr(req, token_ok(req) ? "{\"valid\":true}" : "{\"valid\":false}");
    }
    uint32_t id = 0;
    if (httpd_query_key_value(q, "id", v, sizeof(v)) == ESP_OK) id = (uint32_t)strtoul(v, NULL, 10);
    char b[96];
    portENTER_CRITICAL(&s_mux);
    const char *st = "expired";
    bool give = false;
    if (id && id == s_ask.id) {
        if (s_ask.state == A_PENDING) st = "pending";
        else if (s_ask.state == A_DENIED) st = "denied";
        else if (s_ask.state == A_ALLOWED && !s_ask.fetched) st = "allowed", give = true, s_ask.fetched = true;
    }
    if (give) snprintf(b, sizeof(b), "{\"state\":\"allowed\",\"token\":\"%s\"}", s_token);
    else snprintf(b, sizeof(b), "{\"state\":\"%s\"}", st);
    portEXIT_CRITICAL(&s_mux);
    return httpd_resp_sendstr(req, b);
}
