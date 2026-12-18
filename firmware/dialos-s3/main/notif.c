#include "notif.h"

#include <string.h>

#include "bus.h"
#include "freertos/FreeRTOS.h"
#include "link.h"
#include "settings.h"

static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static dl_media_t s_media;
static dl_notif_t s_n[NOTIF_MAX]; /* [0] newest */
static int s_nn;
static int s_filter = -1;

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
    bus_notif_t ev = {.uid = n->uid, .event = n->event, .category = n->category, .flags = n->flags};
    taskENTER_CRITICAL(&s_mux);
    int i = find(n->uid);
    if (n->event == DL_NOTIF_REMOVED) {
        if (i >= 0) drop(i);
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
        if (notif_passes(&s_n[i])) out[k++] = s_n[i];
    taskEXIT_CRITICAL(&s_mux);
    return k;
}

void notif_act(uint32_t uid, bool positive)
{
    link_notif_act(uid, positive);
    taskENTER_CRITICAL(&s_mux);
    int i = find(uid);
    if (i >= 0) drop(i);
    taskEXIT_CRITICAL(&s_mux);
}

void notif_clear_all(void)
{
    taskENTER_CRITICAL(&s_mux);
    s_nn = 0;
    memset(&s_media, 0, sizeof(s_media));
    taskEXIT_CRITICAL(&s_mux);
}

int notif_filter(void)
{
    if (s_filter < 0) {
        s_filter = settings_get_u8("avisos", 1);
        if (s_filter > 2) s_filter = 1;
    }
    return s_filter;
}

void notif_filter_next(void)
{
    s_filter = (notif_filter() + 1) % 3;
    settings_set_u8("avisos", (uint8_t)s_filter);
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
