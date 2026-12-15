/*
 * Passive BLE scan (DialLink service BLE) for the ZProbe survey.
 *
 * DL_BLE_SCAN {ms} answers at once and, when the scan ends, sends one
 * DL_BLE_SUMMARY: distinct devices, how many are near (>= -70 dBm), the
 * strongest, the median and the packet count. Passive: no scan requests,
 * the Dial transmits nothing, so it cannot disturb what the C6 measures.
 *
 * NimBLE (observer only) starts on the first scan and stays up; the radio
 * only listens while a scan runs. It shares the radio with ESP-NOW (coex),
 * so the S3 asks for it in short bursts, outside the 30 s measurement.
 */
#include "ble.h"
#include "hid.h"

#include <stdlib.h>
#include <string.h>

#include "dialink_msgs.h"
#include "esp_bt.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "host/ble_hs.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "nvs_flash.h"

static const char *TAG = "ble";

#define MAX_DEV 160

typedef struct {
    uint8_t addr[6];
    int8_t rssi;
} dev_t;

static dl_node_t *s_node;
static QueueHandle_t s_q;
static volatile bool s_synced, s_busy;
static bool s_up;

bool ble_busy(void)
{
    return s_busy;
}
static dev_t s_dev[MAX_DEV];
static int s_ndev;
static uint32_t s_adv;
static uint16_t s_ms;

static void on_sync(void)
{
    s_synced = true;
    hid_on_sync();
}

static void on_reset(int reason)
{
    s_synced = false;
    ESP_LOGW(TAG, "host reset %d", reason);
}

static void host_task(void *arg)
{
    nimble_port_run(); /* returns on nimble_port_stop() */
    nimble_port_freertos_deinit();
}

static int cmp_i8(const void *a, const void *b)
{
    return *(const int8_t *)a - *(const int8_t *)b;
}

static void send_sum(int16_t err)
{
    dl_ble_sum_t m = {.ms = s_ms, .err = err, .best = -127, .median = -127, .adv = (uint16_t)s_adv};
    int8_t v[MAX_DEV];
    for (int i = 0; i < s_ndev; i++) {
        v[i] = s_dev[i].rssi;
        if (v[i] > m.best) m.best = v[i];
        if (v[i] >= -70) m.near++;
    }
    m.devices = (uint16_t)s_ndev;
    if (s_ndev) {
        qsort(v, s_ndev, 1, cmp_i8);
        m.median = v[s_ndev / 2];
    }
    dl_node_send(s_node, DL_BLE_SUMMARY, DL_F_EVENT, DL_PRIO_NORMAL, &m, sizeof(m), true, NULL);
    ESP_LOGI(TAG, "%u ms: %u devices, %u near, best %d", s_ms, m.devices, m.near, m.best);
}

static int gap_cb(struct ble_gap_event *e, void *arg)
{
    switch (e->type) {
    case BLE_GAP_EVENT_DISC: {
        s_adv++;
        const uint8_t *a = e->disc.addr.val;
        for (int i = 0; i < s_ndev; i++) {
            if (!memcmp(s_dev[i].addr, a, 6)) {
                if (e->disc.rssi > s_dev[i].rssi) s_dev[i].rssi = e->disc.rssi;
                return 0;
            }
        }
        if (s_ndev < MAX_DEV) {
            memcpy(s_dev[s_ndev].addr, a, 6);
            s_dev[s_ndev++].rssi = e->disc.rssi;
        }
        return 0;
    }
    case BLE_GAP_EVENT_DISC_COMPLETE:
        send_sum(0);
        s_busy = false;
        return 0;
    default:
        return 0;
    }
}

static int up(void)
{
    if (s_up) return 0;
    esp_err_t e = nvs_flash_init();
    if (e == ESP_ERR_NVS_NO_FREE_PAGES || e == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        nvs_flash_init();
    }
    esp_bt_controller_mem_release(ESP_BT_MODE_CLASSIC_BT); /* BLE only: give classic's RAM back */
    if (nimble_port_init() != ESP_OK) return -5;
    ble_hs_cfg.sync_cb = on_sync;
    ble_hs_cfg.reset_cb = on_reset;
    hid_gatt_register(); /* GATT table before the host starts */
    nimble_port_freertos_init(host_task);
    s_up = true;
    return 0;
}

/* Low power: the BLE controller would keep the chip out of light sleep.
   The next scan starts it again (up()). */
void ble_down(void)
{
    if (!s_up || s_busy || hid_enabled()) return;
    nimble_port_stop();
    nimble_port_deinit();
    s_up = false;
    s_synced = false;
    ESP_LOGI(TAG, "off (low power)");
}

static void scan(uint16_t ms)
{
    if (ms < 500) ms = 500;
    if (ms > 10000) ms = 10000;
    s_ms = ms;
    s_ndev = 0;
    s_adv = 0;
    if (up() != 0) {
        send_sum(-5);
        return;
    }
    for (int i = 0; i < 60 && !s_synced; i++) vTaskDelay(pdMS_TO_TICKS(50)); /* host sync, first time */
    uint8_t own;
    if (!s_synced || ble_hs_id_infer_auto(0, &own) != 0) {
        send_sum(-110);
        return;
    }
    struct ble_gap_disc_params p = {
        .passive = 1,           /* listen only */
        .filter_duplicates = 0, /* every packet counts (adv) */
        .itvl = 0x50,           /* 50 ms */
        .window = 0x40,         /* 40 ms: ~80 % of the time, ESP-NOW keeps the rest */
    };
    s_busy = true;
    int rc = ble_gap_disc(own, ms, &p, gap_cb, NULL);
    if (rc) {
        s_busy = false;
        ESP_LOGW(TAG, "disc %d", rc);
        send_sum(-16);
    }
}

static void ctl_task(void *arg)
{
    uint16_t ms;
    for (;;) {
        if (xQueueReceive(s_q, &ms, portMAX_DELAY) == pdTRUE) {
            if (s_busy) continue; /* one at a time: the running one answers */
            scan(ms);
        }
    }
}

bool ble_on_frame(dl_node_t *node, const dl_frame_t *f)
{
    if (DL_SVC(f->hdr.type) != DL_SVC_BLE) return false;
    if (hid_on_frame(node, f, up)) return true;
    if (f->hdr.type != DL_BLE_SCAN) {
        dl_node_result(node, f, -38, "unsupported");
        return true;
    }
    dl_ble_scan_t c = {.ms = 3000};
    memcpy(&c, f->payload, f->len < sizeof(c) ? f->len : sizeof(c));
    bool ok = xQueueSend(s_q, &c.ms, 0) == pdTRUE;
    dl_node_result(node, f, ok ? 0 : -16, ok ? NULL : "busy");
    return true;
}

void ble_init(dl_node_t *node)
{
    s_node = node;
    hid_init(node);
    s_q = xQueueCreate(2, sizeof(uint16_t));
    xTaskCreate(ctl_task, "ble_ctl", 4096, NULL, 6, NULL);
}
