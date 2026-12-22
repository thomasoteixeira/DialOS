/*
 * Apple services on the paired iPad/iPhone, read over the HID link (the Dial
 * is the GATT client, no app on the Apple side):
 *   AMS  (Apple Media Service): what is playing, player state and volume;
 *   ANCS (Apple Notification Center Service): notifications, with accept /
 *        decline or clear.
 * Both need the link encrypted (bonded), which the HID pairing already gives.
 * Once encrypted, the services are discovered one step at a time (NimBLE runs
 * a few GATT procedures at once, a chain keeps it simple) and subscribed.
 * iOS asks "allow Dial to show notifications?" the first time.
 *
 * Everything runs in the NimBLE host task (GAP/GATT callbacks).
 */
#include "apple.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "dialink_msgs.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "host/ble_hs.h"
#include "nimble/nimble_port.h"

static const char *TAG = "apple";

static const ble_uuid128_t U_ANCS = BLE_UUID128_INIT(0xD0, 0x00, 0x2D, 0x12, 0x1E, 0x4B, 0x0F, 0xA4, 0x99, 0x4E, 0xCE,
                                                     0xB5, 0x31, 0xF4, 0x05, 0x79);
static const ble_uuid128_t U_ANCS_NS = BLE_UUID128_INIT(0xBD, 0x1D, 0xA2, 0x99, 0xE6, 0x25, 0x58, 0x8C, 0xD9, 0x42,
                                                        0x01, 0x63, 0x0D, 0x12, 0xBF, 0x9F);
static const ble_uuid128_t U_ANCS_CP = BLE_UUID128_INIT(0xD9, 0xD9, 0xAA, 0xFD, 0xBD, 0x9B, 0x21, 0x98, 0xA8, 0x49,
                                                        0xE1, 0x45, 0xF3, 0xD8, 0xD1, 0x69);
static const ble_uuid128_t U_ANCS_DS = BLE_UUID128_INIT(0xFB, 0x7B, 0x7C, 0xCE, 0x6A, 0xB3, 0x44, 0xBE, 0xB5, 0x4B,
                                                        0xD6, 0x24, 0xE9, 0xC6, 0xEA, 0x22);
static const ble_uuid128_t U_AMS = BLE_UUID128_INIT(0xDC, 0xF8, 0x55, 0xAD, 0x02, 0xC5, 0xF4, 0x8E, 0x3A, 0x43, 0x36,
                                                    0x0F, 0x2B, 0x50, 0xD3, 0x89);
static const ble_uuid128_t U_AMS_EU = BLE_UUID128_INIT(0x02, 0xC1, 0x96, 0xBA, 0x92, 0xBB, 0x0C, 0x9A, 0x1F, 0x41,
                                                       0x8D, 0x80, 0xCE, 0xAB, 0x7C, 0x2F);

/* ------------------------------------------------------------ state */

typedef enum {
    S_IDLE,
    S_AMS_SVC, S_AMS_CHR, S_AMS_SUB, S_AMS_REG_TRACK, S_AMS_REG_PLAYER,
    S_ANCS_SVC, S_ANCS_CHR, S_ANCS_SUB_DS, S_ANCS_SUB_NS,
    S_DONE,
} step_t;

#define MAX_CHR 8
typedef struct {
    uint16_t def, val, end;
    ble_uuid_any_t uuid;
} chr_t;

static dl_node_t *s_node;
static uint16_t s_conn = BLE_HS_CONN_HANDLE_NONE;
static step_t s_step;
static uint16_t s_svc_start, s_svc_end;
static chr_t s_chr[MAX_CHR];
static int s_nchr;
static uint16_t h_eu, h_ns, h_cp, h_ds;    /* value handles, 0 = absent */
static uint16_t e_eu, e_ns, e_ds;          /* last handle of each characteristic */

static dl_media_t s_media;

static bool s_ams_err; /* a step of the AMS chain failed: no "ok" */

/* ANCS: notifications whose attributes are still to fetch. One question at a
   time (s_q[0]); the answer must carry its UID; a timer (NimBLE host task,
   like everything here) gives up on lost answers and retries a few times. */
#define QMAX 16
#define ASK_MS 3000
#define TRIES 2
typedef struct {
    uint32_t uid;
    uint8_t event, category, flags, tries;
} pend_t;
static pend_t s_q[QMAX];
static int s_qn;
static bool s_asking, s_gone; /* s_gone: removed while we asked: drop the answer */
static uint32_t s_ask_uid, s_gen;
static uint8_t s_ds[640]; /* Data Source answer, it may come in pieces */
static size_t s_dsn;
/* the timeout runs in the host task: an esp_timer posts a static event to its queue
 * (a NimBLE callout would take a slot from the stack's fixed pool) */
static struct ble_npl_event s_tev;
static esp_timer_handle_t s_tmr;

static void run(void);
static bool s_ancs_on = true; /* DialOS turns notifications off (setting): no ANCS */
static uint16_t s_cc_ds, s_cc_ns; /* the ANCS CCCDs we wrote, to unsubscribe */

static bool uuid_is(const ble_uuid_any_t *u, const ble_uuid128_t *ref)
{
    return ble_uuid_cmp(&u->u, &ref->u) == 0;
}

/* ------------------------------------------------------------ discovery chain */

static int svc_cb(uint16_t conn, const struct ble_gatt_error *err, const struct ble_gatt_svc *svc, void *arg)
{
    if (conn != s_conn) return 0;
    if (!err->status && svc) {
        s_svc_start = svc->start_handle;
        s_svc_end = svc->end_handle;
        return 0;
    }
    /* done (or not found): AMS missing -> ANCS; ANCS missing -> finished */
    if (s_step == S_AMS_SVC) s_step = s_svc_start ? S_AMS_CHR : S_ANCS_SVC;
    else s_step = s_svc_start ? S_ANCS_CHR : S_DONE;
    run();
    return 0;
}

static void chr_ends(void)
{
    for (int i = 0; i < s_nchr; i++) s_chr[i].end = i + 1 < s_nchr ? s_chr[i + 1].def - 1 : s_svc_end;
}

static int chr_cb(uint16_t conn, const struct ble_gatt_error *err, const struct ble_gatt_chr *c, void *arg)
{
    if (conn != s_conn) return 0;
    if (!err->status && c) {
        if (s_nchr < MAX_CHR) {
            s_chr[s_nchr].def = c->def_handle;
            s_chr[s_nchr].val = c->val_handle;
            s_chr[s_nchr].uuid = c->uuid;
            s_nchr++;
        }
        return 0;
    }
    chr_ends();
    for (int i = 0; i < s_nchr; i++) {
        const chr_t *k = &s_chr[i];
        if (s_step == S_AMS_CHR && uuid_is(&k->uuid, &U_AMS_EU)) h_eu = k->val, e_eu = k->end;
        if (s_step == S_ANCS_CHR) {
            if (uuid_is(&k->uuid, &U_ANCS_NS)) h_ns = k->val, e_ns = k->end;
            if (uuid_is(&k->uuid, &U_ANCS_CP)) h_cp = k->val;
            if (uuid_is(&k->uuid, &U_ANCS_DS)) h_ds = k->val, e_ds = k->end;
        }
    }
    if (s_step == S_AMS_CHR) s_step = h_eu ? S_AMS_SUB : S_ANCS_SVC;
    else s_step = h_ns && h_cp && h_ds ? S_ANCS_SUB_DS : S_DONE;
    run();
    return 0;
}

static int write_cb(uint16_t conn, const struct ble_gatt_error *err, struct ble_gatt_attr *attr, void *arg)
{
    if (conn != s_conn) return 0;
    if (err->status) ESP_LOGW(TAG, "step %d: write %d", s_step, err->status);
    switch (s_step) {
    case S_AMS_SUB: s_ams_err |= err->status != 0; s_step = S_AMS_REG_TRACK; break;
    case S_AMS_REG_TRACK: s_ams_err |= err->status != 0; s_step = S_AMS_REG_PLAYER; break;
    case S_AMS_REG_PLAYER:
        s_ams_err |= err->status != 0;
        s_media.ok = !s_ams_err; /* every step, not only the last one */
        if (s_ams_err) ESP_LOGW(TAG, "AMS partial: media off");
        if (s_node) dl_node_send(s_node, DL_BLE_MEDIA, DL_F_EVENT, DL_PRIO_NORMAL, &s_media, sizeof(s_media), true, NULL);
        s_step = S_ANCS_SVC;
        break;
    case S_ANCS_SUB_DS: s_step = S_ANCS_SUB_NS; break;
    case S_ANCS_SUB_NS:
        ESP_LOGI(TAG, "ANCS %s", err->status ? "refused" : "on");
        s_step = S_DONE;
        break;
    default: return 0;
    }
    run();
    return 0;
}

/* find the CCCD (0x2902) of the characteristic and write "notify" */
static int dsc_cb(uint16_t conn, const struct ble_gatt_error *err, uint16_t chr_val, const struct ble_gatt_dsc *d,
                  void *arg)
{
    uint16_t *found = arg;
    if (conn != s_conn) return 0;
    if (!err->status && d) {
        if (ble_uuid_u16(&d->uuid.u) == BLE_GATT_DSC_CLT_CFG_UUID16 && !*found) *found = d->handle;
        return 0;
    }
    static const uint8_t on[2] = {1, 0};
    if (s_step == S_ANCS_SUB_DS) s_cc_ds = *found;
    if (s_step == S_ANCS_SUB_NS) s_cc_ns = *found;
    if (*found && !ble_gattc_write_flat(s_conn, *found, on, 2, write_cb, NULL)) return 0;
    ESP_LOGW(TAG, "step %d: no CCCD", s_step);
    s_step = s_step == S_AMS_SUB ? S_ANCS_SVC : S_DONE;
    run();
    return 0;
}

static void subscribe(uint16_t val, uint16_t end)
{
    static uint16_t cccd;
    cccd = 0;
    if (end <= val || ble_gattc_disc_all_dscs(s_conn, val, end, dsc_cb, &cccd)) {
        s_step = s_step == S_AMS_SUB ? S_ANCS_SVC : S_DONE;
        run();
    }
}

static void run(void)
{
    if (s_conn == BLE_HS_CONN_HANDLE_NONE) return;
    int rc = 0;
    if (s_step >= S_ANCS_SVC && s_step < S_DONE && !s_ancs_on) s_step = S_DONE; /* media only */
    switch (s_step) {
    case S_AMS_SVC:
    case S_ANCS_SVC:
        s_svc_start = s_svc_end = 0;
        rc = ble_gattc_disc_svc_by_uuid(s_conn, s_step == S_AMS_SVC ? &U_AMS.u : &U_ANCS.u, svc_cb, NULL);
        break;
    case S_AMS_CHR:
    case S_ANCS_CHR:
        s_nchr = 0;
        rc = ble_gattc_disc_all_chrs(s_conn, s_svc_start, s_svc_end, chr_cb, NULL);
        break;
    case S_AMS_SUB: subscribe(h_eu, e_eu); return;
    case S_AMS_REG_TRACK: { /* Track: artist, title, duration */
        static const uint8_t reg[] = {2, 0, 2, 3};
        rc = ble_gattc_write_flat(s_conn, h_eu, reg, sizeof(reg), write_cb, NULL);
        break;
    }
    case S_AMS_REG_PLAYER: { /* Player: name, playback info, volume */
        static const uint8_t reg[] = {0, 0, 1, 2};
        rc = ble_gattc_write_flat(s_conn, h_eu, reg, sizeof(reg), write_cb, NULL);
        break;
    }
    case S_ANCS_SUB_DS: subscribe(h_ds, e_ds); return; /* Data Source first (Apple's advice) */
    case S_ANCS_SUB_NS: subscribe(h_ns, e_ns); return;
    default: return;
    }
    if (rc) {
        ESP_LOGW(TAG, "step %d: %d", s_step, rc);
        s_step = s_step < S_ANCS_SVC ? S_ANCS_SVC : S_DONE;
        if (s_step != S_DONE) run();
    }
}

static void on_timeout(struct ble_npl_event *ev);

static void tmr_cb(void *arg)
{
    ble_npl_eventq_put(nimble_port_get_dflt_eventq(), &s_tev);
}

static void ask_reset(void)
{
    s_qn = 0;
    s_asking = s_gone = false;
    s_dsn = 0;
    s_gen++;
    if (s_tmr) esp_timer_stop(s_tmr);
}

void apple_start(uint16_t conn)
{
    if (!s_tmr) {
        ble_npl_event_init(&s_tev, on_timeout, NULL);
        const esp_timer_create_args_t a = {.callback = tmr_cb, .name = "ancs"};
        if (esp_timer_create(&a, &s_tmr) != ESP_OK) s_tmr = NULL;
    }
    s_conn = conn;
    h_eu = h_ns = h_cp = h_ds = 0;
    s_cc_ds = s_cc_ns = 0;
    ask_reset();
    s_ams_err = false;
    memset(&s_media, 0, sizeof(s_media));
    s_step = S_AMS_SVC;
    run();
}

void apple_set_notifications(bool on)
{
    if (on == s_ancs_on) return;
    s_ancs_on = on;
    if (s_conn == BLE_HS_CONN_HANDLE_NONE) return;
    if (!on) {
        /* stop iOS sending them on this link too (a reconnection skips ANCS) */
        static const uint8_t off[2] = {0, 0};
        if (s_cc_ns) ble_gattc_write_flat(s_conn, s_cc_ns, off, 2, NULL, NULL);
        if (s_cc_ds) ble_gattc_write_flat(s_conn, s_cc_ds, off, 2, NULL, NULL);
        s_cc_ns = s_cc_ds = 0;
        h_ns = h_cp = h_ds = 0; /* their notifications are ignored from now on */
        ask_reset();
    } else if (s_step == S_DONE) {
        s_step = S_ANCS_SVC; /* subscribe now */
        run();
    }
}

void apple_stop(void)
{
    s_conn = BLE_HS_CONN_HANDLE_NONE;
    s_step = S_IDLE;
    ask_reset();
    if (s_media.ok) {
        memset(&s_media, 0, sizeof(s_media));
        if (s_node) dl_node_send(s_node, DL_BLE_MEDIA, DL_F_EVENT, DL_PRIO_NORMAL, &s_media, sizeof(s_media), true, NULL);
    }
}

/* ------------------------------------------------------------ AMS */

static void copy_str(char *dst, size_t n, const uint8_t *src, size_t len)
{
    if (len >= n) len = n - 1;
    memcpy(dst, src, len);
    dst[len] = 0;
    /* a cut in the middle of a UTF-8 sequence: drop the partial character */
    size_t i = len;
    while (i > 0 && (dst[i - 1] & 0xC0) == 0x80) i--;
    if (i > 0 && (dst[i - 1] & 0x80)) {
        uint8_t lead = (uint8_t)dst[i - 1];
        size_t need = lead >= 0xF0 ? 4 : lead >= 0xE0 ? 3 : 2;
        if (len - (i - 1) < need) dst[i - 1] = 0;
    }
}

/* the value was cut by iOS (AMS "truncated" flag): mark it */
static void copy_val(char *dst, size_t n, const uint8_t *src, size_t len, bool cut)
{
    copy_str(dst, n, src, len);
    size_t l = strlen(dst);
    if (!cut) return;
    if (l + 4 > n) { /* room for "…" (3 bytes) */
        l = n - 4;
        while (l > 0 && ((uint8_t)dst[l] & 0xC0) == 0x80) l--; /* not inside a character */
    }
    memcpy(dst + l, "\xE2\x80\xA6", 4);
}

/* a number from AMS text, NAN when it is not one */
static float num(const char *t)
{
    char *e;
    float v = strtof(t, &e);
    return e == t || !isfinite(v) ? NAN : v;
}

static uint16_t secs(float v)
{
    return isnan(v) || v < 0 ? 0 : v > 65535 ? 65535 : (uint16_t)v;
}

static void on_ams(const uint8_t *d, size_t n)
{
    if (n < 3 || s_ams_err) return;
    uint8_t ent = d[0], attr = d[1];
    bool cut = d[2] & 0x01;
    const uint8_t *v = d + 3;
    size_t vl = n - 3;
    char tmp[48];
    if (ent == 0) { /* player */
        if (attr == 0) copy_val(s_media.player, sizeof(s_media.player), v, vl, cut);
        if (attr == 1) { /* "state,rate,elapsed" */
            copy_str(tmp, sizeof(tmp), v, vl);
            float st = num(tmp);
            s_media.state = isnan(st) || st < 0 || st > DL_MEDIA_FORWARDING ? DL_MEDIA_PAUSED : (uint8_t)st;
            char *c = strchr(tmp, ',');
            c = c ? strchr(c + 1, ',') : NULL;
            s_media.elapsed = c ? secs(num(c + 1)) : 0;
        }
        if (attr == 2) {
            copy_str(tmp, sizeof(tmp), v, vl);
            float vol = num(tmp);
            s_media.volume = isnan(vol) || vol < 0 ? 0 : vol > 1 ? 100 : (uint8_t)(vol * 100.0f + 0.5f);
        }
    } else if (ent == 2) { /* track */
        if (attr == 0) copy_val(s_media.artist, sizeof(s_media.artist), v, vl, cut);
        if (attr == 2) copy_val(s_media.title, sizeof(s_media.title), v, vl, cut);
        if (attr == 3) {
            copy_str(tmp, sizeof(tmp), v, vl);
            s_media.duration = secs(num(tmp));
        }
    } else {
        return;
    }
    s_media.ok = 1;
    if (s_node) dl_node_send(s_node, DL_BLE_MEDIA, DL_F_EVENT, DL_PRIO_NORMAL, &s_media, sizeof(s_media), true, NULL);
}

/* ------------------------------------------------------------ ANCS */

static void q_pop(void)
{
    if (!s_qn) return;
    memmove(&s_q[0], &s_q[1], (s_qn - 1) * sizeof(pend_t));
    s_qn--;
}

static void arm(uint32_t ms)
{
    if (!s_tmr) return;
    esp_timer_stop(s_tmr);
    esp_timer_start_once(s_tmr, (uint64_t)ms * 1000);
}

static void ask_next(void);

/* the question for s_q[0] is over (answered, refused or malformed) */
static void ask_finish(void)
{
    if (s_qn && s_q[0].uid == s_ask_uid) q_pop();
    s_asking = s_gone = false;
    s_dsn = 0;
    if (s_tmr) esp_timer_stop(s_tmr);
    ask_next();
}

static int cp_cb(uint16_t conn, const struct ble_gatt_error *err, struct ble_gatt_attr *attr, void *arg)
{
    if (conn != s_conn || (uint32_t)(uintptr_t)arg != s_gen || !s_asking) return 0;
    if (err->status) { /* e.g. 0x3A2 unknown UID: the notification is gone */
        ESP_LOGW(TAG, "attributes %u: %d", (unsigned)s_ask_uid, err->status);
        ask_finish();
    }
    return 0;
}

static void ask_next(void)
{
    if (s_asking || !s_qn || s_conn == BLE_HS_CONN_HANDLE_NONE || !h_cp) return;
    pend_t *q = &s_q[0];
    uint32_t uid = q->uid;
    uint8_t c[] = {0, (uint8_t)uid, (uint8_t)(uid >> 8), (uint8_t)(uid >> 16), (uint8_t)(uid >> 24),
                   0,                    /* app identifier */
                   1, 48, 0,             /* title, max 48 */
                   3, 120, 0};           /* message, max 120 */
    s_dsn = 0;
    s_gone = false;
    if (ble_gattc_write_flat(s_conn, h_cp, c, sizeof(c), cp_cb, (void *)(uintptr_t)s_gen)) {
        if (++q->tries > TRIES) q_pop(); /* the stack is busy: a little later */
        arm(500);
        return;
    }
    s_asking = true;
    s_ask_uid = uid;
    arm(ASK_MS);
}

/* lost answer (or a retry after a busy stack): never waits for the next event */
static void on_timeout(struct ble_npl_event *ev)
{
    if (s_conn == BLE_HS_CONN_HANDLE_NONE) return;
    if (s_asking) {
        ESP_LOGW(TAG, "attributes %u: no answer", (unsigned)s_ask_uid);
        s_asking = false;
        s_dsn = 0;
        if (s_qn && s_q[0].uid == s_ask_uid && (s_gone || ++s_q[0].tries > TRIES)) q_pop();
        s_gone = false;
    }
    ask_next();
}

static void on_ns(const uint8_t *d, size_t n)
{
    if (n < 8) return;
    uint8_t evt = d[0], flags = d[1], cat = d[2];
    uint32_t uid = d[4] | d[5] << 8 | d[6] << 16 | (uint32_t)d[7] << 24;
    if (evt > DL_NOTIF_REMOVED) return;
    if (cat > DL_NCAT_ENTERTAINMENT) cat = DL_NCAT_OTHER;
    int at = -1;
    for (int i = 0; i < s_qn; i++)
        if (s_q[i].uid == uid) at = i;
    if (evt == DL_NOTIF_REMOVED) {
        if (at == 0 && s_asking) s_gone = true; /* its answer may still come: drop it then */
        else if (at >= 0) {
            memmove(&s_q[at], &s_q[at + 1], (s_qn - at - 1) * sizeof(pend_t));
            s_qn--;
        }
        dl_notif_t m = {.uid = uid, .event = DL_NOTIF_REMOVED, .category = cat};
        if (s_node) dl_node_send(s_node, DL_BLE_NOTIF, DL_F_EVENT, DL_PRIO_NORMAL, &m, sizeof(m), true, NULL);
        return;
    }
    /* ANCS flags: 1 silent, 2 important, 4 pre-existing, 8 positive, 16 negative */
    if (at >= 0) { /* modified before we asked: ask once, with the latest flags */
        s_q[at].event = at == 0 && s_asking ? s_q[at].event : evt;
        s_q[at].flags = flags;
        s_q[at].category = cat;
    } else if (s_qn < QMAX) {
        s_q[s_qn++] = (pend_t){.uid = uid, .event = evt, .category = cat, .flags = flags};
    } else {
        ESP_LOGW(TAG, "queue full: %u skipped", (unsigned)uid);
    }
    ask_next();
}

/* Get Notification Attributes answer: 0, UID (4), then app id (0), title (1),
   message (3) in any order, each once, as id + u16 length + bytes. */
static void on_ds(const uint8_t *d, size_t n)
{
    if (!s_asking || !s_qn) return; /* late or duplicate: nobody asked */
    if (s_dsn + n > sizeof(s_ds)) { /* far more than asked for: broken */
        ESP_LOGW(TAG, "attributes %u: too long", (unsigned)s_ask_uid);
        ask_finish();
        return;
    }
    memcpy(s_ds + s_dsn, d, n);
    s_dsn += n;
    if (s_dsn < 5) return;
    uint32_t uid = s_ds[1] | s_ds[2] << 8 | s_ds[3] << 16 | (uint32_t)s_ds[4] << 24;
    if (s_ds[0] != 0 || uid != s_ask_uid) { /* an answer to an older question: not ours */
        s_dsn = 0;
        return;
    }
    dl_notif_t m = {.uid = uid, .event = s_q[0].event, .category = s_q[0].category, .flags = s_q[0].flags};
    size_t p = 5;
    unsigned seen = 0;
    while (seen != (1u << 0 | 1u << 1 | 1u << 3)) {
        if (p + 3 > s_dsn) return; /* wait for the rest */
        uint8_t id = s_ds[p];
        size_t len = s_ds[p + 1] | s_ds[p + 2] << 8;
        if ((id != 0 && id != 1 && id != 3) || (seen & 1u << id) || len > 255) {
            ESP_LOGW(TAG, "attributes %u: malformed", (unsigned)uid);
            ask_finish();
            return;
        }
        if (p + 3 + len > s_dsn) return;
        const uint8_t *v = s_ds + p + 3;
        if (id == 0) copy_str(m.app, sizeof(m.app), v, len);
        else if (id == 1) copy_str(m.title, sizeof(m.title), v, len);
        else copy_str(m.msg, sizeof(m.msg), v, len);
        seen |= 1u << id;
        p += 3 + len;
    }
    if (!s_gone && s_node) dl_node_send(s_node, DL_BLE_NOTIF, DL_F_EVENT, DL_PRIO_NORMAL, &m, sizeof(m), true, NULL);
    ask_finish();
}

bool apple_on_notify(uint16_t attr, struct os_mbuf *om)
{
    if (s_conn == BLE_HS_CONN_HANDLE_NONE || !attr || (attr != h_eu && attr != h_ns && attr != h_ds)) return false;
    static uint8_t buf[512]; /* host task only; an MTU up to 515 */
    uint16_t n = OS_MBUF_PKTLEN(om);
    if (n > sizeof(buf)) n = sizeof(buf);
    if (ble_hs_mbuf_to_flat(om, buf, n, &n)) return true;
    if (attr == h_eu) on_ams(buf, n);
    else if (attr == h_ns) on_ns(buf, n);
    else on_ds(buf, n);
    return true;
}

static int act_cb(uint16_t conn, const struct ble_gatt_error *err, struct ble_gatt_attr *attr, void *arg)
{
    if (err->status) ESP_LOGW(TAG, "action refused: %d", err->status);
    return 0;
}

void apple_action(uint32_t uid, bool positive)
{
    if (s_conn == BLE_HS_CONN_HANDLE_NONE || !h_cp) return;
    uint8_t c[] = {2, (uint8_t)uid, (uint8_t)(uid >> 8), (uint8_t)(uid >> 16), (uint8_t)(uid >> 24),
                   positive ? 0 : 1};
    /* the result: iOS removes the notification (DialOS waits for that) */
    int rc = ble_gattc_write_flat(s_conn, h_cp, c, sizeof(c), act_cb, NULL);
    if (rc) ESP_LOGW(TAG, "action %u: %d", (unsigned)uid, rc);
}

void apple_init(dl_node_t *node)
{
    s_node = node;
}
