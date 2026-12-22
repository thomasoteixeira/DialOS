/*
 * Desk companion: the Dial as a Bluetooth LE HID device (HID over GATT) for
 * the iPad / iPhone. One report map with three reports:
 *   1 mouse    (buttons, x, y, wheel, horizontal pan): the knob as a scroll wheel;
 *   2 keyboard (modifiers + 6 keys): shortcuts (⌘Tab, ⌘Z, arrows);
 *   3 consumer (one 16-bit usage): volume, play/pause, tracks.
 * iPadOS takes BLE mice and keyboards as they are (no app). Pairing is "just
 * works" with bonding; bonds stay in NVS so the iPad reconnects by itself.
 *
 * Runs on NimBLE next to the passive scan (ble.c owns the host).
 */
#include "hid.h"
#include "apple.h"

#include <string.h>

#include "dialink_msgs.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "host/ble_hs.h"
#include "host/ble_store.h"
#include "host/util/util.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"

void ble_store_config_init(void);

static const char *TAG = "hid";

enum { RID_MOUSE = 1, RID_KBD = 2, RID_CONS = 3 };

static const uint8_t s_report_map[] = {
    /* mouse, report 1 */
    0x05, 0x01, 0x09, 0x02, 0xA1, 0x01, 0x85, RID_MOUSE, 0x09, 0x01, 0xA1, 0x00,
    0x05, 0x09, 0x19, 0x01, 0x29, 0x03, 0x15, 0x00, 0x25, 0x01, 0x95, 0x03, 0x75, 0x01, 0x81, 0x02,
    0x95, 0x01, 0x75, 0x05, 0x81, 0x03,
    0x05, 0x01, 0x09, 0x30, 0x09, 0x31, 0x09, 0x38, 0x15, 0x81, 0x25, 0x7F, 0x75, 0x08, 0x95, 0x03, 0x81, 0x06,
    0x05, 0x0C, 0x0A, 0x38, 0x02, 0x15, 0x81, 0x25, 0x7F, 0x75, 0x08, 0x95, 0x01, 0x81, 0x06,
    0xC0, 0xC0,
    /* keyboard, report 2 */
    0x05, 0x01, 0x09, 0x06, 0xA1, 0x01, 0x85, RID_KBD,
    0x05, 0x07, 0x19, 0xE0, 0x29, 0xE7, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x08, 0x81, 0x02,
    0x95, 0x01, 0x75, 0x08, 0x81, 0x01,
    0x95, 0x06, 0x75, 0x08, 0x15, 0x00, 0x25, 0x65, 0x05, 0x07, 0x19, 0x00, 0x29, 0x65, 0x81, 0x00,
    0xC0,
    /* consumer control, report 3 */
    0x05, 0x0C, 0x09, 0x01, 0xA1, 0x01, 0x85, RID_CONS,
    0x15, 0x00, 0x26, 0xFF, 0x03, 0x19, 0x00, 0x2A, 0xFF, 0x03, 0x75, 0x10, 0x95, 0x01, 0x81, 0x00,
    0xC0,
};

static dl_node_t *s_node;
static volatile bool s_enabled;
static uint16_t s_conn = BLE_HS_CONN_HANDLE_NONE;
static bool s_encrypted;
static uint8_t s_state = DL_HID_OFF;
static uint16_t h_mouse, h_kbd, h_cons, h_batt;
static uint8_t s_mouse[5], s_kbd[8], s_cons[2];
static uint8_t s_held_mods; /* ⌘ kept down across ⌘Tab */

static int bonds(void)
{
    int n = 0;
    ble_store_util_count(BLE_STORE_OBJ_TYPE_PEER_SEC, &n);
    return n;
}

static void report_state(void)
{
    uint8_t st = !s_enabled                          ? DL_HID_OFF
               : s_conn == BLE_HS_CONN_HANDLE_NONE   ? DL_HID_WAITING
               : s_encrypted                         ? DL_HID_READY
                                                     : DL_HID_CONNECTED;
    s_state = st;
    dl_hid_state_t m = {.state = st, .bonds = (uint8_t)bonds()};
    if (s_node) dl_node_send(s_node, DL_BLE_HID_STATE, DL_F_EVENT, DL_PRIO_NORMAL, &m, sizeof(m), true, NULL);
    ESP_LOGI(TAG, "state %u, %u paired", st, m.bonds);
}

/* ------------------------------------------------------------ GATT */

static int chr_read(uint16_t conn, uint16_t attr, struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    const void *p = NULL;
    size_t n = 0;
    static const uint8_t info[4] = {0x11, 0x01, 0x00, 0x02}; /* HID 1.11, no country, normally connectable */
    static const uint8_t pnp[7] = {0x02, 0x3A, 0x30, 0x01, 0xD1, 0x00, 0x01}; /* USB VID 0x303A */
    static uint8_t proto = 1;                                                /* report protocol */
    static const uint8_t batt = 100;
    static const char mfr[] = "DialOS";
    switch ((uintptr_t)arg) {
    case 1: p = s_report_map, n = sizeof(s_report_map); break;
    case 2: p = info, n = sizeof(info); break;
    case 3:
        if (ctxt->op == BLE_GATT_ACCESS_OP_WRITE_CHR) return 0; /* protocol mode: report only */
        p = &proto, n = 1;
        break;
    case 4: return 0; /* control point (suspend / exit suspend): nothing to do */
    case 5: p = s_mouse, n = sizeof(s_mouse); break;
    case 6: p = s_kbd, n = sizeof(s_kbd); break;
    case 7: p = s_cons, n = sizeof(s_cons); break;
    case 8: p = &batt, n = 1; break;
    case 9: p = pnp, n = sizeof(pnp); break;
    case 10: p = mfr, n = sizeof(mfr) - 1; break;
    default: return BLE_ATT_ERR_UNLIKELY;
    }
    return os_mbuf_append(ctxt->om, p, n) ? BLE_ATT_ERR_INSUFFICIENT_RES : 0;
}

static int ref_read(uint16_t conn, uint16_t attr, struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    uint8_t ref[2] = {(uint8_t)(uintptr_t)arg, 0x01}; /* report id, input */
    return os_mbuf_append(ctxt->om, ref, 2) ? BLE_ATT_ERR_INSUFFICIENT_RES : 0;
}

#define RREF(id) \
    (struct ble_gatt_dsc_def[]) { {.uuid = BLE_UUID16_DECLARE(0x2908), .att_flags = BLE_ATT_F_READ | BLE_ATT_F_READ_ENC, \
                                   .access_cb = ref_read, .arg = (void *)(id)}, {0} }

static const struct ble_gatt_svc_def s_svcs[] = {
    {
        .type = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid = BLE_UUID16_DECLARE(0x1812), /* HID */
        .characteristics = (struct ble_gatt_chr_def[]){
            {.uuid = BLE_UUID16_DECLARE(0x2A4B), .access_cb = chr_read, .arg = (void *)1,
             .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_READ_ENC},
            {.uuid = BLE_UUID16_DECLARE(0x2A4A), .access_cb = chr_read, .arg = (void *)2,
             .flags = BLE_GATT_CHR_F_READ},
            {.uuid = BLE_UUID16_DECLARE(0x2A4E), .access_cb = chr_read, .arg = (void *)3,
             .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_WRITE_NO_RSP},
            {.uuid = BLE_UUID16_DECLARE(0x2A4C), .access_cb = chr_read, .arg = (void *)4,
             .flags = BLE_GATT_CHR_F_WRITE_NO_RSP},
            {.uuid = BLE_UUID16_DECLARE(0x2A4D), .access_cb = chr_read, .arg = (void *)5, .val_handle = &h_mouse,
             .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_READ_ENC | BLE_GATT_CHR_F_NOTIFY,
             .descriptors = RREF(RID_MOUSE)},
            {.uuid = BLE_UUID16_DECLARE(0x2A4D), .access_cb = chr_read, .arg = (void *)6, .val_handle = &h_kbd,
             .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_READ_ENC | BLE_GATT_CHR_F_NOTIFY,
             .descriptors = RREF(RID_KBD)},
            {.uuid = BLE_UUID16_DECLARE(0x2A4D), .access_cb = chr_read, .arg = (void *)7, .val_handle = &h_cons,
             .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_READ_ENC | BLE_GATT_CHR_F_NOTIFY,
             .descriptors = RREF(RID_CONS)},
            {0},
        },
    },
    {
        .type = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid = BLE_UUID16_DECLARE(0x180F), /* battery: iPadOS lists it next to the device */
        .characteristics = (struct ble_gatt_chr_def[]){
            {.uuid = BLE_UUID16_DECLARE(0x2A19), .access_cb = chr_read, .arg = (void *)8, .val_handle = &h_batt,
             .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_NOTIFY},
            {0},
        },
    },
    {
        .type = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid = BLE_UUID16_DECLARE(0x180A), /* device information */
        .characteristics = (struct ble_gatt_chr_def[]){
            {.uuid = BLE_UUID16_DECLARE(0x2A50), .access_cb = chr_read, .arg = (void *)9, .flags = BLE_GATT_CHR_F_READ},
            {.uuid = BLE_UUID16_DECLARE(0x2A29), .access_cb = chr_read, .arg = (void *)10, .flags = BLE_GATT_CHR_F_READ},
            {0},
        },
    },
    {0},
};

void hid_gatt_register(void)
{
    ble_hs_cfg.sm_io_cap = BLE_HS_IO_NO_INPUT_OUTPUT; /* "just works" */
    ble_hs_cfg.sm_bonding = 1;
    ble_hs_cfg.sm_mitm = 0;
    ble_hs_cfg.sm_sc = 1;
    ble_hs_cfg.sm_our_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_hs_cfg.sm_their_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_hs_cfg.store_status_cb = ble_store_util_status_rr;
    ble_svc_gap_init();
    ble_svc_gatt_init();
    ble_svc_gap_device_name_set("Dial");
    ble_svc_gap_device_appearance_set(0x03C0); /* generic HID */
    int rc = ble_gatts_count_cfg(s_svcs);
    if (!rc) rc = ble_gatts_add_svcs(s_svcs);
    if (rc) ESP_LOGE(TAG, "GATT services: %d", rc);
    ble_store_config_init();
}

/* ------------------------------------------------------------ GAP */

static int gap_cb(struct ble_gap_event *e, void *arg);

static void advertise(void)
{
    if (!s_enabled || s_conn != BLE_HS_CONN_HANDLE_NONE || ble_gap_adv_active()) return;
    struct ble_hs_adv_fields f = {0};
    f.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
    f.appearance = 0x03C0;
    f.appearance_is_present = 1;
    f.uuids16 = (ble_uuid16_t[]){BLE_UUID16_INIT(0x1812)};
    f.num_uuids16 = 1;
    f.uuids16_is_complete = 1;
    f.name = (uint8_t *)"Dial";
    f.name_len = 4;
    f.name_is_complete = 1;
    int rc = ble_gap_adv_set_fields(&f);
    if (rc) {
        ESP_LOGE(TAG, "adv fields %d", rc);
        return;
    }
    uint8_t own;
    if (ble_hs_id_infer_auto(0, &own)) return;
    struct ble_gap_adv_params p = {.conn_mode = BLE_GAP_CONN_MODE_UND, .disc_mode = BLE_GAP_DISC_MODE_GEN,
                                   .itvl_min = 0x30, .itvl_max = 0x60}; /* 30-60 ms: quick reconnect */
    rc = ble_gap_adv_start(own, NULL, BLE_HS_FOREVER, &p, gap_cb, NULL);
    if (rc) ESP_LOGE(TAG, "adv start %d", rc);
}

static int gap_cb(struct ble_gap_event *e, void *arg)
{
    switch (e->type) {
    case BLE_GAP_EVENT_CONNECT:
        if (e->connect.status == 0) {
            s_conn = e->connect.conn_handle;
            s_encrypted = false;
            ble_gap_security_initiate(s_conn); /* bonded peers encrypt at once */
        } else {
            s_conn = BLE_HS_CONN_HANDLE_NONE;
            advertise();
        }
        report_state();
        return 0;
    case BLE_GAP_EVENT_DISCONNECT:
        apple_stop();
        s_conn = BLE_HS_CONN_HANDLE_NONE;
        s_encrypted = false;
        s_held_mods = 0;
        report_state();
        advertise();
        return 0;
    case BLE_GAP_EVENT_ENC_CHANGE:
        s_encrypted = e->enc_change.status == 0;
        report_state();
        if (s_encrypted) apple_start(s_conn); /* now playing and notifications */
        return 0;
    case BLE_GAP_EVENT_NOTIFY_RX:
        apple_on_notify(e->notify_rx.attr_handle, e->notify_rx.om);
        return 0;
    case BLE_GAP_EVENT_REPEAT_PAIRING: {
        /* The iPad forgot us and pairs again: drop the old bond, accept. */
        struct ble_gap_conn_desc d;
        if (!ble_gap_conn_find(e->repeat_pairing.conn_handle, &d)) ble_store_util_delete_peer(&d.peer_id_addr);
        return BLE_GAP_REPEAT_PAIRING_RETRY;
    }
    case BLE_GAP_EVENT_ADV_COMPLETE:
        advertise();
        return 0;
    default:
        return 0;
    }
}

void hid_on_sync(void)
{
    ble_hs_util_ensure_addr(0);
    advertise();
}

/* ------------------------------------------------------------ reports */

static int notify(uint16_t h, const uint8_t *v, size_t n)
{
    if (s_conn == BLE_HS_CONN_HANDLE_NONE || !s_encrypted) return BLE_HS_ENOTCONN;
    struct os_mbuf *om = ble_hs_mbuf_from_flat(v, n);
    if (!om) return BLE_HS_ENOMEM;
    return ble_gatts_notify_custom(s_conn, h, om); /* consumes om, also on error */
}

/* The keyboard report is a state (⌘ down, ⌘ up): when a notification cannot
 * go out (no mbuf while AMS/ANCS use the link), the latest state is sent
 * again every 20 ms for up to 1 s, so a ⌘ release (Mesa Apps: confirm the
 * app) is never lost and ⌘ never stays down on the Mac. */
static esp_timer_handle_t s_kbd_timer;
static int s_kbd_tries;
static portMUX_TYPE s_kbd_mux = portMUX_INITIALIZER_UNLOCKED;

static void kbd_flush(void)
{
    uint8_t r[sizeof(s_kbd)];
    portENTER_CRITICAL(&s_kbd_mux);
    memcpy(r, s_kbd, sizeof(r));
    portEXIT_CRITICAL(&s_kbd_mux);
    int rc = notify(h_kbd, r, sizeof(r));
    if (rc == 0 || rc == BLE_HS_ENOTCONN) {
        s_kbd_tries = 0;
        return;
    }
    if (++s_kbd_tries > 50) {
        ESP_LOGW(TAG, "teclado: relatorio perdido (rc %d)", rc);
        s_kbd_tries = 0;
        return;
    }
    if (s_kbd_timer) {
        esp_timer_stop(s_kbd_timer);
        esp_timer_start_once(s_kbd_timer, 20000);
    }
}

static void kbd_retry(void *arg)
{
    (void)arg;
    kbd_flush();
}

static void key_report(uint8_t mods, uint8_t key)
{
    if (!s_kbd_timer) {
        const esp_timer_create_args_t a = {.callback = kbd_retry, .name = "kbd"};
        esp_timer_create(&a, &s_kbd_timer);
    }
    portENTER_CRITICAL(&s_kbd_mux);
    memset(s_kbd, 0, sizeof(s_kbd));
    s_kbd[0] = mods;
    s_kbd[2] = key;
    portEXIT_CRITICAL(&s_kbd_mux);
    if (s_kbd_timer) esp_timer_stop(s_kbd_timer); /* the newest state replaces a pending one */
    s_kbd_tries = 0;
    kbd_flush();
}

bool hid_enabled(void)
{
    return s_enabled;
}

int hid_set(bool on, int (*host_up)(void))
{
    if (on == s_enabled) {
        report_state();
        return 0;
    }
    s_enabled = on;
    if (on) {
        int r = host_up(); /* advertising starts on sync (or now, if already synced) */
        if (r) {
            s_enabled = false;
            return r;
        }
        advertise();
    } else {
        if (ble_gap_adv_active()) ble_gap_adv_stop();
        if (s_conn != BLE_HS_CONN_HANDLE_NONE) ble_gap_terminate(s_conn, BLE_ERR_REM_USER_CONN_TERM);
    }
    report_state();
    return 0;
}

bool hid_on_frame(dl_node_t *node, const dl_frame_t *f, int (*host_up)(void))
{
    switch (f->hdr.type) {
    case DL_BLE_HID_ENABLE: {
        /* [1] flags (DialOS 0.32+): bit 0 = iPhone notifications (ANCS); older: on */
        apple_set_notifications(f->len < 2 || (f->payload[1] & 1));
        int r = hid_set(f->len && f->payload[0], host_up);
        dl_node_result(node, f, r, r ? "BLE did not start" : NULL);
        return true;
    }
    case DL_BLE_HID_MOUSE: {
        dl_hid_mouse_t m = {0};
        memcpy(&m, f->payload, f->len < sizeof(m) ? f->len : sizeof(m));
        s_mouse[0] = m.buttons;
        s_mouse[1] = (uint8_t)m.x;
        s_mouse[2] = (uint8_t)m.y;
        s_mouse[3] = (uint8_t)m.wheel;
        s_mouse[4] = (uint8_t)m.pan;
        notify(h_mouse, s_mouse, sizeof(s_mouse));
        if (m.wheel || m.pan || m.x || m.y) { /* relative values: back to rest */
            memset(&s_mouse[1], 0, 4);
            notify(h_mouse, s_mouse, sizeof(s_mouse));
        }
        return true;
    }
    case DL_BLE_HID_KEY: {
        dl_hid_key_t k = {0};
        memcpy(&k, f->payload, f->len < sizeof(k) ? f->len : sizeof(k));
        if (!k.mods && !k.key) {
            s_held_mods = 0;
            key_report(0, 0);
            return true;
        }
        key_report(k.mods, k.key);
        s_held_mods = (k.flags & DL_HID_KEY_HOLD_MODS) ? k.mods : 0;
        key_report(s_held_mods, 0);
        return true;
    }
    case DL_BLE_HID_CONSUMER: {
        uint16_t u = 0;
        memcpy(&u, f->payload, f->len < 2 ? f->len : 2);
        s_cons[0] = u & 0xFF;
        s_cons[1] = u >> 8;
        notify(h_cons, s_cons, 2);
        s_cons[0] = s_cons[1] = 0;
        notify(h_cons, s_cons, 2);
        return true;
    }
    case DL_BLE_NOTIF_ACT: {
        dl_notif_act_t a = {0};
        memcpy(&a, f->payload, f->len < sizeof(a) ? f->len : sizeof(a));
        apple_action(a.uid, a.positive);
        return true;
    }
    case DL_BLE_HID_FORGET: {
        if (s_conn != BLE_HS_CONN_HANDLE_NONE) ble_gap_terminate(s_conn, BLE_ERR_REM_USER_CONN_TERM);
        int rc = ble_store_clear();
        dl_node_result(node, f, rc ? -5 : 0, NULL);
        report_state();
        return true;
    }
    default:
        return false;
    }
}

void hid_init(dl_node_t *node)
{
    s_node = node;
    apple_init(node);
}
