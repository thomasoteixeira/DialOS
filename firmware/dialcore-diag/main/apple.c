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

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "dialink_msgs.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "host/ble_hs.h"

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

/* ANCS: notifications whose attributes are still to fetch */
#define QMAX 16
typedef struct {
    uint32_t uid;
    uint8_t event, category, flags;
} pend_t;
static pend_t s_q[QMAX];
static int s_qn;
static bool s_asking;
static TickType_t s_ask_t;
static uint8_t s_ds[600]; /* Data Source answer, it may come in pieces */
static size_t s_dsn;

static void run(void);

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
    case S_AMS_SUB: s_step = S_AMS_REG_TRACK; break;
    case S_AMS_REG_TRACK: s_step = S_AMS_REG_PLAYER; break;
    case S_AMS_REG_PLAYER:
        s_media.ok = err->status == 0;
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

void apple_start(uint16_t conn)
{
    s_conn = conn;
    h_eu = h_ns = h_cp = h_ds = 0;
    s_qn = 0;
    s_asking = false;
    memset(&s_media, 0, sizeof(s_media));
    s_step = S_AMS_SVC;
    run();
}

void apple_stop(void)
{
    s_conn = BLE_HS_CONN_HANDLE_NONE;
    s_step = S_IDLE;
    s_qn = 0;
    s_asking = false;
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

static void on_ams(const uint8_t *d, size_t n)
{
    if (n < 3) return;
    uint8_t ent = d[0], attr = d[1];
    const uint8_t *v = d + 3;
    size_t vl = n - 3;
    char tmp[48];
    if (ent == 0) { /* player */
        if (attr == 0) copy_str(s_media.player, sizeof(s_media.player), v, vl);
        if (attr == 1) { /* "state,rate,elapsed" */
            copy_str(tmp, sizeof(tmp), v, vl);
            s_media.state = (uint8_t)atoi(tmp);
            char *c = strchr(tmp, ',');
            c = c ? strchr(c + 1, ',') : NULL;
            s_media.elapsed = c ? (uint16_t)atof(c + 1) : 0;
        }
        if (attr == 2) {
            copy_str(tmp, sizeof(tmp), v, vl);
            s_media.volume = (uint8_t)(atof(tmp) * 100.0 + 0.5);
        }
    } else if (ent == 2) { /* track */
        if (attr == 0) copy_str(s_media.artist, sizeof(s_media.artist), v, vl);
        if (attr == 2) copy_str(s_media.title, sizeof(s_media.title), v, vl);
        if (attr == 3) {
            copy_str(tmp, sizeof(tmp), v, vl);
            s_media.duration = (uint16_t)atof(tmp);
        }
    } else {
        return;
    }
    s_media.ok = 1;
    if (s_node) dl_node_send(s_node, DL_BLE_MEDIA, DL_F_EVENT, DL_PRIO_NORMAL, &s_media, sizeof(s_media), true, NULL);
}

/* ------------------------------------------------------------ ANCS */

static int cp_cb(uint16_t conn, const struct ble_gatt_error *err, struct ble_gatt_attr *attr, void *arg)
{
    if (err->status && s_asking) { /* e.g. the notification is gone: next one */
        s_asking = false;
        ESP_LOGW(TAG, "attributes: %d", err->status);
    }
    return 0;
}

static void ask_next(void)
{
    if (s_asking && xTaskGetTickCount() - s_ask_t > pdMS_TO_TICKS(3000)) s_asking = false; /* lost answer */
    if (s_asking || !s_qn || s_conn == BLE_HS_CONN_HANDLE_NONE) return;
    uint32_t uid = s_q[0].uid;
    uint8_t c[] = {0, (uint8_t)uid, (uint8_t)(uid >> 8), (uint8_t)(uid >> 16), (uint8_t)(uid >> 24),
                   0,                    /* app identifier */
                   1, 48, 0,             /* title, max 48 */
                   3, 120, 0};           /* message, max 120 */
    s_dsn = 0;
    if (ble_gattc_write_flat(s_conn, h_cp, c, sizeof(c), cp_cb, NULL)) return;
    s_asking = true;
    s_ask_t = xTaskGetTickCount();
}

static void on_ns(const uint8_t *d, size_t n)
{
    if (n < 8) return;
    uint8_t evt = d[0], flags = d[1], cat = d[2];
    uint32_t uid = d[4] | d[5] << 8 | d[6] << 16 | (uint32_t)d[7] << 24;
    if (evt == DL_NOTIF_REMOVED) {
        dl_notif_t m = {.uid = uid, .event = DL_NOTIF_REMOVED, .category = cat};
        for (int i = 0; i < s_qn; i++)
            if (s_q[i].uid == uid && !(s_asking && i == 0)) {
                memmove(&s_q[i], &s_q[i + 1], (s_qn - i - 1) * sizeof(pend_t));
                s_qn--;
                break;
            }
        if (s_node) dl_node_send(s_node, DL_BLE_NOTIF, DL_F_EVENT, DL_PRIO_NORMAL, &m, sizeof(m), true, NULL);
        return;
    }
    if (s_qn < QMAX) {
        /* ANCS flags: 1 silent, 2 important, 4 pre-existing, 8 positive, 16 negative */
        s_q[s_qn++] = (pend_t){.uid = uid, .event = evt, .category = cat, .flags = flags};
    }
    ask_next();
}

static void on_ds(const uint8_t *d, size_t n)
{
    if (!s_asking || !s_qn) return;
    if (s_dsn + n > sizeof(s_ds)) n = sizeof(s_ds) - s_dsn;
    memcpy(s_ds + s_dsn, d, n);
    s_dsn += n;
    /* complete once the three attributes are all there */
    if (s_dsn < 5 || s_ds[0] != 0) return;
    dl_notif_t m = {.uid = s_q[0].uid, .event = s_q[0].event, .category = s_q[0].category, .flags = s_q[0].flags};
    size_t p = 5;
    int got = 0;
    while (got < 3) {
        if (p + 3 > s_dsn) return; /* wait for the rest */
        uint8_t id = s_ds[p];
        size_t len = s_ds[p + 1] | s_ds[p + 2] << 8;
        if (p + 3 + len > s_dsn) return;
        const uint8_t *v = s_ds + p + 3;
        if (id == 0) copy_str(m.app, sizeof(m.app), v, len);
        else if (id == 1) copy_str(m.title, sizeof(m.title), v, len);
        else if (id == 3) copy_str(m.msg, sizeof(m.msg), v, len);
        p += 3 + len;
        got++;
    }
    if (s_node) dl_node_send(s_node, DL_BLE_NOTIF, DL_F_EVENT, DL_PRIO_NORMAL, &m, sizeof(m), true, NULL);
    memmove(&s_q[0], &s_q[1], (s_qn - 1) * sizeof(pend_t));
    s_qn--;
    s_asking = false;
    ask_next();
}

bool apple_on_notify(uint16_t attr, struct os_mbuf *om)
{
    if (s_conn == BLE_HS_CONN_HANDLE_NONE || !attr || (attr != h_eu && attr != h_ns && attr != h_ds)) return false;
    uint8_t buf[256];
    uint16_t n = OS_MBUF_PKTLEN(om);
    if (n > sizeof(buf)) n = sizeof(buf);
    if (ble_hs_mbuf_to_flat(om, buf, n, &n)) return true;
    if (attr == h_eu) on_ams(buf, n);
    else if (attr == h_ns) on_ns(buf, n);
    else on_ds(buf, n);
    return true;
}

void apple_action(uint32_t uid, bool positive)
{
    if (s_conn == BLE_HS_CONN_HANDLE_NONE || !h_cp) return;
    uint8_t c[] = {2, (uint8_t)uid, (uint8_t)(uid >> 8), (uint8_t)(uid >> 16), (uint8_t)(uid >> 24),
                   positive ? 0 : 1};
    ble_gattc_write_flat(s_conn, h_cp, c, sizeof(c), NULL, NULL);
}

void apple_init(dl_node_t *node)
{
    s_node = node;
}
