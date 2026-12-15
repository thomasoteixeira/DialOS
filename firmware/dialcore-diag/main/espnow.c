/*
 * ESP-NOW relay + Wi-Fi channel monitor (DialLink service ESPNOW).
 *
 * The S3 stays on the home Wi-Fi, so its channel is the AP's. DialCore has a
 * whole radio free: it can sit on the ZProbe meeting channel (1) or on the
 * channel that overlaps the Zigbee one (13 for Zigbee 25), like the
 * Cardputer does. It joins no AP and runs no protocol of its own: packets
 * that start with the magic go to the S3 as DL_ESPNOW_RX, and DL_ESPNOW_TX
 * goes out as a broadcast (or to the MAC given).
 *
 * The monitor is promiscuous mode on the same channel: packets per second,
 * bytes and the strongest signal, i.e. the Wi-Fi the Zigbee radio is
 * fighting with. Packets from the probe itself (its ESP-NOW) are counted
 * apart. One DL_WIFI_MON_SUMMARY per second while ESP-NOW is on.
 *
 * The radio is off until the S3 sends START (the ZProbe app is open) and
 * goes off again on STOP: Wi-Fi RX costs ~100 mA.
 */
#include "espnow.h"

#include <string.h>

#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_now.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs_flash.h"

static const char *TAG = "espnow";

#define PKT_MAX 250

typedef struct {
    dl_espnow_rx_t h;
    uint8_t len;
    uint8_t data[PKT_MAX];
} rx_item_t;

static dl_node_t *s_node;
static QueueHandle_t s_q;
static SemaphoreHandle_t s_mx;
static bool s_wifi_init, s_on, s_mon;
static uint8_t s_ch = 1;
static uint8_t s_magic[4], s_magic_len;
static uint8_t s_ignore[6];
static bool s_ignore_set;
static volatile uint32_t s_pk, s_by, s_own, s_rx, s_drop;
static volatile int8_t s_max = -127;

static const uint8_t BCAST[6] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff};

static void recv_cb(const esp_now_recv_info_t *info, const uint8_t *data, int len)
{
    if (len <= 0 || len > PKT_MAX) return;
    if (s_magic_len && (len < s_magic_len || memcmp(data, s_magic, s_magic_len) != 0)) return;
    rx_item_t it;
    memcpy(it.h.mac, info->src_addr, 6);
    it.h.rssi = info->rx_ctrl ? info->rx_ctrl->rssi : 0;
    it.h.channel = s_ch;
    it.len = (uint8_t)len;
    memcpy(it.data, data, len);
    if (xQueueSend(s_q, &it, 0) == pdTRUE) s_rx++;
    else s_drop++;
}

static void sniff_cb(void *buf, wifi_promiscuous_pkt_type_t type)
{
    const wifi_promiscuous_pkt_t *p = buf;
    unsigned n = p->rx_ctrl.sig_len;
    if (s_ignore_set && n >= 16 && memcmp(p->payload + 10, s_ignore, 6) == 0) {
        s_own++;
        return;
    }
    s_pk++;
    s_by += n;
    if (p->rx_ctrl.rssi > s_max) s_max = p->rx_ctrl.rssi;
}

static void fwd_task(void *arg)
{
    static uint8_t out[sizeof(dl_espnow_rx_t) + PKT_MAX];
    rx_item_t it;
    int64_t last = esp_timer_get_time();
    for (;;) {
        if (xQueueReceive(s_q, &it, pdMS_TO_TICKS(100)) == pdTRUE) {
            memcpy(out, &it.h, sizeof(it.h));
            memcpy(out + sizeof(it.h), it.data, it.len);
            dl_node_send(s_node, DL_ESPNOW_RX, DL_F_EVENT, DL_PRIO_NORMAL, out, sizeof(it.h) + it.len,
                         false, NULL);
        }
        int64_t now = esp_timer_get_time();
        if (now - last < 1000000) continue;
        last = now;
        if (!s_on) continue;
        dl_wifi_mon_t m = {.channel = s_ch, .mon = s_mon};
        m.pps = s_pk > 0xFFFF ? 0xFFFF : (uint16_t)s_pk;
        m.bps = s_by;
        m.rssi_max = s_max;
        m.own = s_own > 0xFFFF ? 0xFFFF : (uint16_t)s_own;
        m.enow_rx = s_rx;
        m.enow_drop = s_drop;
        s_pk = s_by = s_own = 0;
        s_max = -127;
        dl_node_send(s_node, DL_WIFI_MON_SUMMARY, DL_F_EVENT, DL_PRIO_NORMAL, &m, sizeof(m), false, NULL);
    }
}

static esp_err_t wifi_once(void)
{
    if (s_wifi_init) return ESP_OK;
    esp_err_t e = nvs_flash_init();
    if (e == ESP_ERR_NVS_NO_FREE_PAGES || e == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        e = nvs_flash_init();
    }
    if (e != ESP_OK) return e;
    esp_netif_init();
    esp_event_loop_create_default();
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    e = esp_wifi_init(&cfg);
    if (e != ESP_OK) return e;
    esp_wifi_set_storage(WIFI_STORAGE_RAM);
    e = esp_wifi_set_mode(WIFI_MODE_STA);
    if (e != ESP_OK) return e;
    s_wifi_init = true;
    return ESP_OK;
}

static void mon_off(void)
{
    if (!s_mon) return;
    esp_wifi_set_promiscuous(false);
    s_mon = false;
}

static esp_err_t start(const dl_espnow_start_t *c)
{
    esp_err_t e = wifi_once();
    if (e != ESP_OK) return e;
    s_magic_len = c->magic_len > 4 ? 4 : c->magic_len;
    memcpy(s_magic, c->magic, s_magic_len);
    if (c->channel >= 1 && c->channel <= 13) s_ch = c->channel;
    if (!s_on) {
        e = esp_wifi_start();
        if (e != ESP_OK) return e;
        esp_wifi_set_ps(WIFI_PS_NONE);
        e = esp_now_init();
        if (e != ESP_OK) {
            esp_wifi_stop();
            return e;
        }
        esp_now_register_recv_cb(recv_cb);
        esp_now_peer_info_t peer = {.channel = 0, .ifidx = WIFI_IF_STA, .encrypt = false};
        memcpy(peer.peer_addr, BCAST, 6);
        esp_now_add_peer(&peer);
        s_rx = s_drop = 0;
        s_on = true;
    }
    e = esp_wifi_set_channel(s_ch, WIFI_SECOND_CHAN_NONE);
    ESP_LOGI(TAG, "on, channel %u (%s)", s_ch, esp_err_to_name(e));
    return e;
}

bool espnow_active(void)
{
    return s_on;
}

static void stop(void)
{
    if (!s_on) return;
    mon_off();
    esp_now_unregister_recv_cb();
    esp_now_deinit();
    esp_wifi_stop();
    s_on = false;
    xQueueReset(s_q);
    ESP_LOGI(TAG, "off");
}

static esp_err_t tx(const uint8_t *p, size_t n)
{
    if (!s_on || n < 7 || n > 6 + PKT_MAX) return ESP_ERR_INVALID_STATE;
    const uint8_t *mac = p;
    bool bcast = memcmp(mac, BCAST, 6) == 0;
    if (!bcast && !esp_now_is_peer_exist(mac)) {
        esp_now_peer_info_t peer = {.channel = 0, .ifidx = WIFI_IF_STA, .encrypt = false};
        memcpy(peer.peer_addr, mac, 6);
        esp_now_add_peer(&peer);
    }
    return esp_now_send(mac, p + 6, n - 6);
}

/* Control requests are queued to their own task: starting Wi-Fi takes a
 * while and a lot of stack, and must not stall the DialLink task. */
typedef struct {
    dl_frame_t f; /* hdr is what the answer needs; payload points into data */
    uint8_t data[6 + PKT_MAX];
} ctl_item_t;

static QueueHandle_t s_ctl;

static void handle(dl_node_t *node, const dl_frame_t *f)
{
    esp_err_t e = ESP_OK;
    bool answer = true;
    xSemaphoreTake(s_mx, portMAX_DELAY);
    switch (f->hdr.type) {
    case DL_ESPNOW_START: {
        dl_espnow_start_t c = {.channel = 1};
        memcpy(&c, f->payload, f->len < sizeof(c) ? f->len : sizeof(c));
        e = start(&c);
        break;
    }
    case DL_ESPNOW_STOP:
        stop();
        break;
    case DL_ESPNOW_SET_CHANNEL:
        if (f->len < 1 || f->payload[0] < 1 || f->payload[0] > 13) {
            e = ESP_ERR_INVALID_ARG;
            break;
        }
        s_ch = f->payload[0];
        if (s_on) e = esp_wifi_set_channel(s_ch, WIFI_SECOND_CHAN_NONE);
        break;
    case DL_ESPNOW_TX:
        tx(f->payload, f->len);
        answer = false; /* fire and forget: the protocol on top resends */
        break;
    case DL_WIFI_MON_START:
        if (!s_on) {
            e = ESP_ERR_INVALID_STATE;
            break;
        }
        s_ignore_set = false;
        if (f->len >= 6) {
            static const uint8_t zero[6];
            memcpy(s_ignore, f->payload, 6);
            s_ignore_set = memcmp(s_ignore, zero, 6) != 0;
        }
        if (!s_mon) {
            wifi_promiscuous_filter_t flt = {.filter_mask = WIFI_PROMIS_FILTER_MASK_ALL};
            esp_wifi_set_promiscuous_filter(&flt);
            esp_wifi_set_promiscuous_rx_cb(sniff_cb);
            e = esp_wifi_set_promiscuous(true);
            s_mon = e == ESP_OK;
            s_pk = s_by = s_own = 0;
            s_max = -127;
        }
        break;
    case DL_WIFI_MON_STOP:
        mon_off();
        break;
    default:
        e = ESP_ERR_NOT_SUPPORTED;
        break;
    }
    xSemaphoreGive(s_mx);
    if (e != ESP_OK) ESP_LOGW(TAG, "type %04x: %s", f->hdr.type, esp_err_to_name(e));
    if (answer && !(f->hdr.flags & DL_F_EVENT))
        dl_node_result(node, f, e == ESP_OK ? 0 : -5, e == ESP_OK ? NULL : esp_err_to_name(e));
}

static void ctl_task(void *arg)
{
    static ctl_item_t it;
    for (;;) {
        if (xQueueReceive(s_ctl, &it, portMAX_DELAY) != pdTRUE) continue;
        it.f.payload = it.data;
        handle(s_node, &it.f);
    }
}

bool espnow_on_frame(dl_node_t *node, const dl_frame_t *f)
{
    if (DL_SVC(f->hdr.type) != DL_SVC_ESPNOW) return false;
    static ctl_item_t it; /* the DialLink task is the only caller */
    it.f.hdr = f->hdr;
    it.f.len = f->len > sizeof(it.data) ? sizeof(it.data) : f->len;
    memcpy(it.data, f->payload, it.f.len);
    if (xQueueSend(s_ctl, &it, 0) != pdTRUE && f->hdr.type != DL_ESPNOW_TX && !(f->hdr.flags & DL_F_EVENT))
        dl_node_result(node, f, -16, "busy");
    return true;
}

void espnow_peer_lost(void)
{
    /* DialOS went away (reboot, OTA): do not leave the radio on. Queued, so
       it runs after anything already asked and never blocks the link task. */
    static ctl_item_t it;
    memset(&it, 0, sizeof(it));
    it.f.hdr.type = DL_ESPNOW_STOP;
    it.f.hdr.flags = DL_F_EVENT; /* no answer */
    xQueueSend(s_ctl, &it, 0);
}

void espnow_init(dl_node_t *node)
{
    s_node = node;
    s_q = xQueueCreate(24, sizeof(rx_item_t));
    s_mx = xSemaphoreCreateMutex();
    s_ctl = xQueueCreate(8, sizeof(ctl_item_t));
    xTaskCreate(fwd_task, "enow_fwd", 3072, NULL, 8, NULL);
    xTaskCreate(ctl_task, "enow_ctl", 8192, NULL, 7, NULL);
}
