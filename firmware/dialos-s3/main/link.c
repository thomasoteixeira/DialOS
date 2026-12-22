/*
 * DialLink to DialCore (classic ESP32) over the internal UART.
 * Pins confirmed on the bench: S3 TX = GPIO38, RX = GPIO48, 921600 8N1.
 */
#include <stdio.h>
#include <string.h>

#include "dial_bsp.h"
#include "bus.h"
#include "dialink_node.h"
#include "driver/uart.h"
#include "esp_app_desc.h"
#include "esp_log.h"
#include "esp_pm.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "driver/gpio.h"
#include "freertos/semphr.h"
#include "link.h"
#include "notif.h"

static const char *TAG = "link";
#define LINK_UART UART_NUM_1

static dl_node_t *s_node;
static volatile uint32_t s_knob2;
static volatile int32_t s_knob2_pos;
static char s_peer[40];
static char s_peer_ver[16];
static dl_hid_state_t s_hid; /* desk companion, last state DialCore reported */
static const link_espnow_cb_t *volatile s_enow_cb;
static volatile uint32_t s_peer_gen;

/* One outstanding request at a time (used by the DialCore OTA). */
static SemaphoreHandle_t s_req_mutex, s_req_done;
static volatile uint16_t s_res_ref = 0xFFFF; /* ref of the last RESULT received */
static dl_result_t s_res;

/* Light sleep (S3 screen off): DialCore's frames start with wake bursts on
 * the RX line (a GPIO wake source then); once bytes come, stay awake 100 ms
 * for the rest of the frame and the answer. */
static esp_pm_lock_handle_t s_rx_lock;
static bool s_rx_held;
static int64_t s_rx_until;

static int rd(uint8_t *buf, size_t cap, uint32_t timeout_ms, void *ctx)
{
    int n = uart_read_bytes(LINK_UART, buf, cap, pdMS_TO_TICKS(timeout_ms));
    if (s_rx_lock) {
        int64_t now = esp_timer_get_time();
        if (n > 0) {
            s_rx_until = now + 100000;
            if (!s_rx_held) {
                s_rx_held = true;
                esp_pm_lock_acquire(s_rx_lock);
            }
        } else if (s_rx_held && now > s_rx_until) {
            s_rx_held = false;
            esp_pm_lock_release(s_rx_lock);
        }
    }
    return n;
}

/* DialCore in low power sleeps between its heartbeats and wakes on the RX
   line, losing what woke it: two bursts of delimiters (harmless to the
   decoder) first, the second one landing while it is awake, so it stays up
   for the frame. */
static volatile bool s_core_low = true; /* bursts until told otherwise: DialCore may be asleep from before a reboot */
static volatile bool s_s3_sleeps;
static volatile bool s_power_known;
static volatile bool s_pw2; /* DialCore answers DL_SYS_POWER with what it applied */
static SemaphoreHandle_t s_wr_mx;

static bool wr(const uint8_t *d, size_t n, void *ctx)
{
    static const uint8_t wake[8] = {0};
    if (s_wr_mx) xSemaphoreTake(s_wr_mx, portMAX_DELAY);
    /* no light sleep from the first burst until the bytes are out of the FIFO:
       sleeping between the bursts and the frame would let DialCore doze off again */
    if (s_rx_lock) esp_pm_lock_acquire(s_rx_lock);
    if (s_core_low) {
        uart_write_bytes(LINK_UART, wake, sizeof(wake));
        uart_wait_tx_done(LINK_UART, pdMS_TO_TICKS(5));
        esp_rom_delay_us(1500);
        uart_write_bytes(LINK_UART, wake, sizeof(wake));
        uart_wait_tx_done(LINK_UART, pdMS_TO_TICKS(5));
        esp_rom_delay_us(500);
    }
    bool ok = uart_write_bytes(LINK_UART, d, n) == (int)n;
    if (s_rx_lock) {
        uart_wait_tx_done(LINK_UART, pdMS_TO_TICKS(20));
        esp_pm_lock_release(s_rx_lock);
    }
    if (s_wr_mx) xSemaphoreGive(s_wr_mx);
    return ok;
}

static void on_peer(dl_node_t *n, const dl_hello_t *p, bool rebooted, void *ctx)
{
    s_peer_gen++;
    snprintf(s_peer, sizeof(s_peer), "%.16s %.12s", p->fw_name, p->fw_version);
    snprintf(s_peer_ver, sizeof(s_peer_ver), "%.15s", p->fw_version);
    if (rebooted) { /* it starts in normal mode, beating fast */
        s_core_low = false;
        s_s3_sleeps = false;
        s_power_known = false;
        s_pw2 = false;
        dl_node_set_heartbeat(n, 1000);
    }
    ESP_LOGI(TAG, "DialCore HELLO: %s%s", s_peer, rebooted ? " (rebooted)" : "");
    /* Tell DialCore its image works, so its bootloader keeps it (rollback guard). */
    dl_node_send(n, DL_OTA_CONFIRM, 0, DL_PRIO_CONTROL, NULL, 0, true, NULL);
    bus_post(BUS_LINK, BUS_LINK_UP, s_peer_ver, sizeof(s_peer_ver));
}

static void on_frame(dl_node_t *n, const dl_frame_t *f, void *ctx)
{
    if ((f->hdr.flags & DL_F_RESPONSE) && f->hdr.type == DL_SYS_RESULT) {
        memset(&s_res, 0, sizeof(s_res));
        memcpy(&s_res, f->payload, f->len < sizeof(s_res) ? f->len : sizeof(s_res));
        s_res.msg[sizeof(s_res.msg) - 1] = 0;
        s_res_ref = f->hdr.ref;
        xSemaphoreGive(s_req_done);
        return;
    }
    const link_espnow_cb_t *cb = s_enow_cb;
    if (cb && f->hdr.type == DL_ESPNOW_RX && f->len > sizeof(dl_espnow_rx_t)) {
        const dl_espnow_rx_t *h = (const dl_espnow_rx_t *)f->payload;
        if (cb->rx) cb->rx(h->mac, h->rssi, h->channel, f->payload + sizeof(*h), f->len - sizeof(*h));
        return;
    }
    if (cb && f->hdr.type == DL_WIFI_MON_SUMMARY && f->len >= sizeof(dl_wifi_mon_t)) {
        if (cb->mon) cb->mon(f->payload);
        return;
    }
    if (f->hdr.type == DL_BLE_HID_STATE && f->len >= sizeof(dl_hid_state_t)) {
        memcpy(&s_hid, f->payload, sizeof(s_hid));
        if (s_hid.state != DL_HID_READY) notif_clear_all(); /* the iPad went away */
        bus_post(BUS_LINK, BUS_LINK_HID, &s_hid, sizeof(s_hid));
        return;
    }
    if (f->hdr.type == DL_BLE_MEDIA && f->len >= sizeof(dl_media_t)) {
        dl_media_t m;
        memcpy(&m, f->payload, sizeof(m));
        m.player[sizeof(m.player) - 1] = m.artist[sizeof(m.artist) - 1] = m.title[sizeof(m.title) - 1] = 0;
        notif_media_in(&m);
        return;
    }
    if (f->hdr.type == DL_BLE_NOTIF && f->len >= 7) {
        dl_notif_t n = {0};
        memcpy(&n, f->payload, f->len < sizeof(n) ? f->len : sizeof(n));
        notif_in(&n);
        return;
    }
    if (f->hdr.type == DL_BLE_SUMMARY && f->len >= sizeof(dl_ble_sum_t)) {
        bus_post(BUS_LINK, BUS_LINK_BLE, f->payload, sizeof(dl_ble_sum_t));
        return;
    }
    if (f->hdr.type == DL_INPUT_KNOB2 && f->len >= 1) {
        s_knob2++;
        s_knob2_pos += (int8_t)f->payload[0];
    }
}

static void on_lost(dl_node_t *n, void *ctx)
{
    ESP_LOGW(TAG, "DialCore lost");
    /* its power state is unknown now: wake bursts (harmless) until it answers again */
    s_core_low = true;
    s_power_known = false;
    notif_clear_all();
    bus_post(BUS_LINK, BUS_LINK_DOWN, NULL, 0);
}

void link_start(void)
{
    uart_config_t uc = {.baud_rate = DIAL_LINK_BAUD, .data_bits = UART_DATA_8_BITS,
                        .parity = UART_PARITY_DISABLE, .stop_bits = UART_STOP_BITS_1,
                        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE, .source_clk = UART_SCLK_DEFAULT};
    if (uart_driver_install(LINK_UART, 4096, 4096, 0, NULL, 0) != ESP_OK) return;
    uart_param_config(LINK_UART, &uc);
    uart_set_pin(LINK_UART, DIAL_PIN_LINK_TX, DIAL_PIN_LINK_RX, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
    static char ver[16];
    snprintf(ver, sizeof(ver), "%.15s", esp_app_get_description()->version);
    dl_node_cfg_t cfg = {.fw_name = "dialos", .fw_version = ver, .role = DL_ROLE_DIALOS,
                         .read = rd, .write = wr, .on_frame = on_frame, .on_peer = on_peer,
                         .on_peer_lost = on_lost, .heartbeat_ms = 1000, .task_stack = 4096,
                         .core = 0};
    s_req_mutex = xSemaphoreCreateMutex();
    s_wr_mx = xSemaphoreCreateMutex();
    s_req_done = xSemaphoreCreateBinary();
    esp_pm_lock_create(ESP_PM_NO_LIGHT_SLEEP, 0, "link_rx", &s_rx_lock);
    s_node = dl_node_start(&cfg);
}

int link_request(uint16_t type, const void *payload, size_t len, uint32_t timeout_ms, char *msg, size_t msg_len)
{
    if (msg && msg_len) msg[0] = 0;
    if (!s_node || !dl_node_peer_alive(s_node)) return -107; /* ENOTCONN */
    xSemaphoreTake(s_req_mutex, portMAX_DELAY);
    xSemaphoreTake(s_req_done, 0);
    uint16_t seq = 0;
    dl_err_t e = dl_node_send(s_node, type, 0, DL_PRIO_HIGH, payload, len, true, &seq);
    int code = -110; /* ETIMEDOUT */
    if (e != DL_OK) {
        code = -105; /* ENOBUFS */
    } else {
        /* The answer can arrive before dl_node_send returns: match on ref. */
        TickType_t end = xTaskGetTickCount() + pdMS_TO_TICKS(timeout_ms);
        for (;;) {
            if (s_res_ref == seq) {
                code = s_res.code;
                if (msg) snprintf(msg, msg_len, "%s", s_res.msg);
                s_res_ref = (uint16_t)(seq - 1);
                break;
            }
            TickType_t now = xTaskGetTickCount();
            if ((int32_t)(end - now) <= 0) break;
            xSemaphoreTake(s_req_done, end - now);
        }
    }
    xSemaphoreGive(s_req_mutex);
    return code;
}

const char *link_peer_version(void)
{
    return s_peer_ver;
}

void link_get_state(link_state_t *o)
{
    memset(o, 0, sizeof(*o));
    if (!s_node) return;
    o->alive = dl_node_peer_alive(s_node);
    snprintf(o->peer, sizeof(o->peer), "%s", s_peer);
    dl_node_stats_t st;
    dl_node_get_stats(s_node, &st);
    o->rtt_us = st.last_rtt_us;
    o->knob2 = s_knob2;
    o->knob2_pos = s_knob2_pos;
    o->rx_frames = st.rx.frames_ok;
    o->crc_errors = st.rx.err_crc;
    o->retries = st.link.tx_retransmits;
}

void link_ping(void)
{
    if (s_node) dl_node_ping(s_node);
}

void link_tone(uint16_t freq_hz, uint16_t ms)
{
    if (!s_node) return;
    dl_tone_t t = {.freq_hz = freq_hz, .duration_ms = ms, .volume_pct = 30};
    dl_node_send(s_node, DL_AUDIO_TONE, 0, DL_PRIO_HIGH, &t, sizeof(t), true, NULL);
}

/* ------------------------------------------------------------ ESP-NOW relay */

void link_espnow_set_cb(const link_espnow_cb_t *cb)
{
    s_enow_cb = cb;
}

uint32_t link_peer_gen(void)
{
    return s_peer_gen;
}

bool link_alive(void)
{
    return s_node && dl_node_peer_alive(s_node);
}

int link_espnow_start(uint8_t channel, const char *magic, char *msg, size_t msg_len)
{
    dl_espnow_start_t c = {.channel = channel};
    size_t n = magic ? strlen(magic) : 0;
    c.magic_len = n > 4 ? 4 : (uint8_t)n;
    memcpy(c.magic, magic, c.magic_len);
    /* the first start initializes Wi-Fi on DialCore (NVS, PHY calibration): slow */
    return link_request(DL_ESPNOW_START, &c, sizeof(c), 8000, msg, msg_len);
}

/* DialCore 0.24 or newer: slow heartbeats, wake bursts towards the S3. */
static bool peer_sleep_ok(void)
{
    int a = 0, b = 0;
    const char *v = s_peer_ver[0] == 'v' ? s_peer_ver + 1 : s_peer_ver;
    if (s_pw2) return true;
    if (sscanf(v, "%d.%d", &a, &b) != 2) return false;
    return a > 0 || b >= 24;
}

bool link_sleep_ok(void)
{
    return link_alive() && peer_sleep_ok();
}

int link_set_power(bool core_low, bool s3_sleeps)
{
    if (s_power_known && core_low == s_core_low && s3_sleeps == s_s3_sleeps) return 0;
    if (s3_sleeps && !peer_sleep_ok()) return -95; /* an old DialCore would not wake us */
    uint8_t m[2] = {core_low ? 1 : 0, s3_sleeps ? 1 : 0};
    char msg[24] = "";
    int r = link_request(DL_SYS_POWER, m, 2, 3000, msg, sizeof(msg));
    int L = -1, S = -1;
    bool v2 = sscanf(msg, "pw2 L%d S%d", &L, &S) == 2;
    if (v2) s_pw2 = true;
    if (r == 0 || r == -16) { /* -16: DialCore busy (radio, HID): it stays normal */
        s_power_known = true;
        /* only what DialCore says it applied (an older one: what it must have done) */
        s_core_low = v2 ? L == 1 : r == 0 && core_low;
        s_s3_sleeps = v2 ? S == 1 : s3_sleeps;
        if (s_s3_sleeps != s3_sleeps) r = -5;
        bool slow = (s_core_low || s_s3_sleeps) && peer_sleep_ok();
        dl_node_set_heartbeat(s_node, slow ? 5000 : 1000);
        gpio_wakeup_enable(DIAL_PIN_LINK_RX, GPIO_INTR_LOW_LEVEL);
        if (!s_s3_sleeps) gpio_wakeup_disable(DIAL_PIN_LINK_RX);
    } else {
        /* no answer: it may have gone low anyway. Bursts until it confirms. */
        s_power_known = false;
        s_core_low = true;
    }
    return r;
}

bool link_power_known(void)
{
    return s_power_known;
}

int link_set_low_power(bool low)
{
    return link_set_power(low, s_s3_sleeps);
}

bool link_s3_sleeps(void)
{
    return s_s3_sleeps;
}

bool link_low_power(void)
{
    return s_core_low;
}

/* ------------------------------------------------------------ desk companion (BLE HID) */

int link_hid_enable(bool on, bool notifications)
{
    uint8_t v[2] = {on, notifications ? 1 : 0}; /* [1] flags: bit 0 = iPhone notifications */
    return link_request(DL_BLE_HID_ENABLE, v, 2, 4000, NULL, 0);
}

int link_hid_forget(void)
{
    return link_request(DL_BLE_HID_FORGET, NULL, 0, 4000, NULL, 0);
}

dl_hid_state_t link_hid_state(void)
{
    return s_hid;
}

/* Input: queued, never waits (the UI task calls these). */
void link_hid_mouse(int8_t wheel, int8_t pan)
{
    dl_hid_mouse_t m = {.wheel = wheel, .pan = pan};
    if (s_node) dl_node_send(s_node, DL_BLE_HID_MOUSE, 0, DL_PRIO_HIGH, &m, sizeof(m), true, NULL);
}

void link_hid_key(uint8_t mods, uint8_t key, bool hold_mods)
{
    dl_hid_key_t k = {.mods = mods, .key = key, .flags = hold_mods ? DL_HID_KEY_HOLD_MODS : 0};
    if (s_node) dl_node_send(s_node, DL_BLE_HID_KEY, 0, DL_PRIO_HIGH, &k, sizeof(k), true, NULL);
}

bool link_notif_act(uint32_t uid, bool positive)
{
    dl_notif_act_t a = {.uid = uid, .positive = positive};
    if (!s_node || !link_alive() || s_hid.state != DL_HID_READY) return false;
    return dl_node_send(s_node, DL_BLE_NOTIF_ACT, 0, DL_PRIO_HIGH, &a, sizeof(a), true, NULL) == DL_OK;
}

void link_hid_consumer(uint16_t usage)
{
    if (s_node) dl_node_send(s_node, DL_BLE_HID_CONSUMER, 0, DL_PRIO_HIGH, &usage, 2, true, NULL);
}

int link_ble_scan(uint16_t ms)
{
    dl_ble_scan_t c = {.ms = ms};
    return link_request(DL_BLE_SCAN, &c, sizeof(c), 2000, NULL, 0);
}

int link_espnow_stop(void)
{
    return link_request(DL_ESPNOW_STOP, NULL, 0, 2000, NULL, 0);
}

/* Channel and monitor changes do not wait for the answer (reliable frames:
 * DialLink resends them), so the caller never blocks on the UART. */
int link_espnow_channel(uint8_t channel)
{
    if (!s_node) return -107;
    return dl_node_send(s_node, DL_ESPNOW_SET_CHANNEL, 0, DL_PRIO_HIGH, &channel, 1, true, NULL) == DL_OK ? 0 : -105;
}

bool link_espnow_tx(const uint8_t mac[6], const void *data, size_t len)
{
    if (!s_node || len > 250) return false;
    uint8_t b[6 + 250];
    if (mac) memcpy(b, mac, 6);
    else memset(b, 0xff, 6);
    memcpy(b + 6, data, len);
    return dl_node_send(s_node, DL_ESPNOW_TX, 0, DL_PRIO_HIGH, b, 6 + len, false, NULL) == DL_OK;
}

int link_wifi_mon(bool on, const uint8_t ignore_mac[6])
{
    if (!s_node) return -107;
    dl_err_t e;
    if (!on) {
        e = dl_node_send(s_node, DL_WIFI_MON_STOP, 0, DL_PRIO_HIGH, NULL, 0, true, NULL);
    } else {
        dl_wifi_mon_start_t m = {0};
        if (ignore_mac) memcpy(m.ignore_mac, ignore_mac, 6);
        e = dl_node_send(s_node, DL_WIFI_MON_START, 0, DL_PRIO_HIGH, &m, sizeof(m), true, NULL);
    }
    return e == DL_OK ? 0 : -105;
}
