/*
 * ZProbe-C6-USB-Test — link test firmware for the XIAO ESP32-C6 dongle.
 *
 * Speaks DialLink over the C6's native USB-Serial-JTAG (CDC-ACM to the host),
 * so the Dial (USB host) or a computer (tools/dialink_cli.py) can validate:
 *   - identification (HELLO / GET_INFO / GET_CAPS)
 *   - PING round trip, ECHO integrity, deterministic STREAM at a chosen rate
 *   - CRC / COBS error counters, retransmissions, recovery after unplug
 *   - a first real radio feature: IEEE 802.15.4 energy-detect scan (ZB_ED_SCAN)
 *
 * Test plan: docs/06-usb-c6-zprobe.md (T3..T7).
 */
#include <stdlib.h>
#include <string.h>

#include "dialink_node.h"
#include "driver/usb_serial_jtag.h"
#include "esp_ieee802154.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static const char *TAG = "zpt";
#define FW_VERSION "0.1.0"

/* ------------------------------------------------------------ transport: USB-Serial-JTAG */

static int usj_read(uint8_t *buf, size_t cap, uint32_t timeout_ms, void *ctx)
{
    (void)ctx;
    return usb_serial_jtag_read_bytes(buf, cap, pdMS_TO_TICKS(timeout_ms));
}

static bool usj_write(const uint8_t *data, size_t len, void *ctx)
{
    (void)ctx;
    /* When no host is reading, the TX FIFO fills; never block the link for long. */
    if (!usb_serial_jtag_is_connected()) {
        return false;
    }
    int w = usb_serial_jtag_write_bytes(data, len, pdMS_TO_TICKS(20));
    return w == (int)len;
}

/* ------------------------------------------------------------ 802.15.4 energy detect */

static SemaphoreHandle_t s_ed_done;
static volatile int8_t s_ed_power;

/* Weak hook from the ieee802154 driver, called from ISR context. */
void esp_ieee802154_energy_detect_done(int8_t power)
{
    s_ed_power = power;
    BaseType_t woken = pdFALSE;
    xSemaphoreGiveFromISR(s_ed_done, &woken);
    portYIELD_FROM_ISR(woken);
}

typedef struct {
    dl_node_t *node;
    dl_frame_t req; /* header only: payload is copied into `cfg` */
    dl_zb_ed_req_t cfg;
} ed_job_t;

static void ed_scan_task(void *arg)
{
    ed_job_t *job = arg;
    dl_zb_ed_result_t res[16];
    size_t k = 0;
    uint16_t dwell = job->cfg.dwell_ms ? job->cfg.dwell_ms : 20;
    uint8_t passes = job->cfg.passes ? job->cfg.passes : 1;
    /* The driver expresses ED duration in symbol periods (16 us each). */
    uint32_t symbols = (uint32_t)dwell * 1000u / 16u;

    for (uint8_t ch = 11; ch <= 26; ch++) {
        if (!(job->cfg.channel_mask & (1u << ch))) {
            continue;
        }
        int sum = 0;
        int8_t max = -128;
        uint8_t n = 0;
        esp_ieee802154_set_channel(ch);
        for (uint8_t p = 0; p < passes; p++) {
            if (esp_ieee802154_energy_detect(symbols) != ESP_OK) {
                continue;
            }
            if (xSemaphoreTake(s_ed_done, pdMS_TO_TICKS(dwell + 50)) == pdTRUE) {
                int8_t v = s_ed_power;
                sum += v;
                max = v > max ? v : max;
                n++;
            }
        }
        res[k++] = (dl_zb_ed_result_t){
            .channel = ch, .ed_dbm_max = max, .ed_dbm_avg = n ? (int8_t)(sum / n) : -128,
            .samples = n};
    }
    dl_node_respond(job->node, &job->req, DL_ZB_ED_SCAN, false, res, k * sizeof(res[0]));
    free(job);
    vTaskDelete(NULL);
}

/* ------------------------------------------------------------ application messages */

static void on_frame(dl_node_t *node, const dl_frame_t *f, void *ctx)
{
    (void)ctx;
    if (f->hdr.flags & DL_F_RESPONSE) {
        return;
    }
    switch (f->hdr.type) {
    case DL_ZB_ED_SCAN: {
        ed_job_t *job = calloc(1, sizeof(*job));
        if (!job) {
            dl_node_result(node, f, -12, "no mem");
            return;
        }
        job->node = node;
        job->req.hdr = f->hdr;
        job->cfg.channel_mask = 0x07FFF800u; /* 11..26 */
        memcpy(&job->cfg, f->payload, f->len < sizeof(job->cfg) ? f->len : sizeof(job->cfg));
        if (xTaskCreate(ed_scan_task, "ed_scan", 4096, job, 5, NULL) != pdPASS) {
            free(job);
            dl_node_result(node, f, -12, "no task");
        }
        return;
    }
    case DL_ZB_SET_CHANNEL:
        if (f->len >= 1 && f->payload[0] >= 11 && f->payload[0] <= 26) {
            esp_ieee802154_set_channel(f->payload[0]);
            dl_node_result(node, f, 0, NULL);
        } else {
            dl_node_result(node, f, -22, "channel 11..26");
        }
        return;
    default:
        dl_node_result(node, f, -38, "unsupported");
        return;
    }
}

static void on_peer(dl_node_t *node, const dl_hello_t *peer, bool rebooted, void *ctx)
{
    (void)node;
    (void)ctx;
    ESP_LOGI(TAG, "host %.*s %.*s %s", (int)sizeof(peer->fw_name), peer->fw_name,
             (int)sizeof(peer->fw_version), peer->fw_version, rebooted ? "(rebooted)" : "");
}

void app_main(void)
{
    usb_serial_jtag_driver_config_t usj = {
        .rx_buffer_size = 4096,
        .tx_buffer_size = 8192,
    };
    ESP_ERROR_CHECK(usb_serial_jtag_driver_install(&usj));

    s_ed_done = xSemaphoreCreateBinary();
    ESP_ERROR_CHECK(esp_ieee802154_enable());
    esp_ieee802154_set_channel(11);

    static const dl_cap_t caps[] = {
        {.service = DL_SVC_ZB, .version = 1, .state = 1, .flags = 0x01 /* ED scan only */},
    };
    dl_node_cfg_t cfg = {
        .fw_name = "zprobe-c6-test",
        .fw_version = FW_VERSION,
        .role = DL_ROLE_ZPROBE_RADIO,
        .read = usj_read,
        .write = usj_write,
        .on_frame = on_frame,
        .on_peer = on_peer,
        .caps = caps,
        .n_caps = sizeof(caps) / sizeof(caps[0]),
        .heartbeat_ms = 500,
        .core = -1,
    };
    dl_node_t *node = dl_node_start(&cfg);
    ESP_LOGI(TAG, "ZProbe-C6-USB-Test %s ready", FW_VERSION);

    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(5000));
        dl_node_stats_t st;
        dl_node_get_stats(node, &st);
        ESP_LOGI(TAG, "usb=%d peer=%d rx=%" PRIu32 " crc=%" PRIu32 " cobs=%" PRIu32
                      " tx=%" PRIu32 " retx=%" PRIu32 " stream=%" PRIu32,
                 usb_serial_jtag_is_connected(), dl_node_peer_alive(node), st.link.rx_frames,
                 st.rx.err_crc, st.rx.err_cobs, st.link.tx_frames, st.link.tx_retransmits,
                 st.test.stream_sent);
    }
}
