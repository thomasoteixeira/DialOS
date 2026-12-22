#include "notif.h"
#include "comp.h"

#include <string.h>

#include "bus.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "link.h"
#include "settings.h"

static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static dl_media_t s_media;
static dl_notif_t s_n[NOTIF_MAX]; /* [0] newest */
static int s_nn;
static int s_filter = -1;
/* actions sent, waiting for the iPhone to remove the notification */
#define PEND_MAX 4
#define PEND_US (6LL * 1000000)
static struct { uint32_t uid; int64_t t; } s_pend[PEND_MAX];
static int s_npend;
static volatile bool s_failed;
static esp_timer_handle_t s_tmr;

static int pend_find(uint32_t uid)
{
    for (int i = 0; i < s_npend; i++)
        if (s_pend[i].uid == uid) return i;
    return -1;
}

static void pend_drop(int i)
{
    s_pend[i] = s_pend[--s_npend];
}

void notif_media_in(const dl_media_t *m)
{
    taskENTER_CRITICAL(&s_mux);
    s_media = *m;
    taskEXIT_CRITICAL(&s_mux);
    bus_post(BUS_LINK, BUS_LINK_MEDIA, NULL, 0);
}

static int find(uint32_t uid)
{
    for (int i = 0; i < s_nn; i++)
        if (s_n[i].uid == uid) return i;
    return -1;
}

static void drop(int i)
{
    memmove(&s_n[i], &s_n[i + 1], (s_nn - i - 1) * sizeof(dl_notif_t));
    s_nn--;
}

void notif_in(const dl_notif_t *n)
{
    (void)notif_filter(); /* NVS outside the critical section */
    bus_notif_t ev = {.uid = n->uid, .event = n->event, .category = n->category, .flags = n->flags};
    taskENTER_CRITICAL(&s_mux);
    int i = find(n->uid);
    int k = pend_find(n->uid);
    if (n->event == DL_NOTIF_REMOVED) {
        if (i >= 0) drop(i);
        if (k >= 0) pend_drop(k); /* the action worked */
    } else if (s_filter == 2) {
        if (i >= 0) drop(i); /* notifications off: keep no text at all */
    } else {
        if (i >= 0) drop(i);
        if (s_nn == NOTIF_MAX) s_nn--; /* the oldest goes */
        memmove(&s_n[1], &s_n[0], s_nn * sizeof(dl_notif_t));
        s_n[0] = *n;
        s_n[0].app[sizeof(s_n[0].app) - 1] = s_n[0].title[sizeof(s_n[0].title) - 1] = 0;
        s_n[0].msg[sizeof(s_n[0].msg) - 1] = 0;
        s_nn++;
    }
    taskEXIT_CRITICAL(&s_mux);
    bus_post(BUS_LINK, BUS_LINK_NOTIF, &ev, sizeof(ev));
}

bool notif_media(dl_media_t *out)
{
    taskENTER_CRITICAL(&s_mux);
    *out = s_media;
    taskEXIT_CRITICAL(&s_mux);
    return out->ok;
}

int notif_list(dl_notif_t *out, int max)
{
    int k = 0;
    (void)notif_filter(); /* the first read goes to NVS: never inside the critical section */
    taskENTER_CRITICAL(&s_mux);
    for (int i = 0; i < s_nn && k < max; i++)
        if (pend_find(s_n[i].uid) < 0 && notif_passes(&s_n[i])) out[k++] = s_n[i];
    taskEXIT_CRITICAL(&s_mux);
    return k;
}

static void pend_check(void *arg)
{
    int64_t now = esp_timer_get_time();
    bool changed = false, more = false;
    taskENTER_CRITICAL(&s_mux);
    for (int i = s_npend - 1; i >= 0; i--) {
        if (now - s_pend[i].t >= PEND_US) {
            pend_drop(i);
            changed = true;
        } else {
            more = true;
        }
    }
    taskEXIT_CRITICAL(&s_mux);
    if (more) esp_timer_start_once(s_tmr, 1000000);
    if (changed) {
        s_failed = true;
        bus_notif_t ev = {.event = DL_NOTIF_MODIFIED};
        bus_post(BUS_LINK, BUS_LINK_NOTIF, &ev, sizeof(ev));
    }
}

bool notif_act(uint32_t uid, bool positive)
{
    if (!s_tmr) {
        const esp_timer_create_args_t a = {.callback = pend_check, .name = "notif"};
        if (esp_timer_create(&a, &s_tmr) != ESP_OK) return false;
    }
    if (!link_notif_act(uid, positive)) return false;
    taskENTER_CRITICAL(&s_mux);
    int k = pend_find(uid);
    if (k < 0 && s_npend == PEND_MAX) pend_drop(0);
    if (k < 0) k = s_npend++;
    s_pend[k].uid = uid;
    s_pend[k].t = esp_timer_get_time();
    taskEXIT_CRITICAL(&s_mux);
    if (!esp_timer_is_active(s_tmr)) esp_timer_start_once(s_tmr, PEND_US);
    return true;
}

bool notif_take_failed(void)
{
    bool f = s_failed;
    s_failed = false;
    return f;
}

void notif_clear_all(void)
{
    taskENTER_CRITICAL(&s_mux);
    s_nn = 0;
    s_npend = 0;
    memset(&s_media, 0, sizeof(s_media));
    taskEXIT_CRITICAL(&s_mux);
}

int notif_filter(void)
{
    if (s_filter < 0) {
        /* off by default (0.32): a new key, so an older choice does not turn them on */
        s_filter = settings_get_u8("avisos2", 2);
        if (s_filter > 2) s_filter = 2;
    }
    return s_filter;
}

void notif_filter_next(void)
{
    s_filter = (notif_filter() + 1) % 3;
    settings_set_u8("avisos2", (uint8_t)s_filter);
    comp_refresh(); /* DialCore subscribes to the iPhone notifications, or stops */
    if (s_filter == 2) { /* off: forget the texts already here */
        taskENTER_CRITICAL(&s_mux);
        s_nn = 0;
        s_npend = 0;
        taskEXIT_CRITICAL(&s_mux);
    }
}

const char *notif_filter_text(void)
{
    static const char *const t[] = {"todos", "mensagens e ligações", "desligados"};
    return t[notif_filter()];
}

bool notif_passes(const dl_notif_t *n)
{
    switch (notif_filter()) {
    case 0: return true;
    case 1:
        return n->category == DL_NCAT_CALL || n->category == DL_NCAT_MISSED_CALL ||
               n->category == DL_NCAT_VOICEMAIL || n->category == DL_NCAT_SOCIAL;
    default: return false;
    }
}

const char *notif_app_name(const char *b)
{
    static const struct { const char *id, *name; } k[] = {
        {"com.apple.MobileSMS", "Mensagens"},   {"com.apple.mobilephone", "Telefone"},
        {"com.apple.mobilemail", "Mail"},       {"com.apple.mobilecal", "Calendário"},
        {"com.apple.reminders", "Lembretes"},   {"com.apple.facetime", "FaceTime"},
        {"net.whatsapp.WhatsApp", "WhatsApp"},  {"ph.telegra.Telegraph", "Telegram"},
        {"com.google.Gmail", "Gmail"},          {"com.tinyspeck.chatlyio", "Slack"},
        {"io.robbie.HomeAssistant", "Home Assistant"}, {"com.apple.Home", "Casa"},
    };
    for (size_t i = 0; i < sizeof(k) / sizeof(k[0]); i++)
        if (!strcmp(b, k[i].id)) return k[i].name;
    const char *dot = strrchr(b, '.');
    return dot && dot[1] ? dot + 1 : b;
}

uint32_t notif_color(uint8_t c)
{
    switch (c) {
    case DL_NCAT_CALL:
    case DL_NCAT_MISSED_CALL:
    case DL_NCAT_VOICEMAIL: return 0x3DDC97;
    case DL_NCAT_SOCIAL: return 0x38BDF8;
    case DL_NCAT_EMAIL: return 0xA78BFA;
    case DL_NCAT_SCHEDULE: return 0xFBBF24;
    case DL_NCAT_HEALTH: return 0xFF5D6C;
    default: return 0x8A94A6;
    }
}
