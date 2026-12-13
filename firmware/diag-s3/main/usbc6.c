/*
 * USB host -> ESP32-C6 (USB-Serial-JTAG, CDC-ACM). Two firmwares are recognised:
 *  - zprobe-c6-usb-test: DialLink (HELLO, stream test with gap detection);
 *  - c6-probe from the zigbee-probe project (the Cardputer's ZigProbe): text
 *    lines ending in "*XX" (XOR checksum), mirrored on its USB-Serial-JTAG.
 *    The diag only listens: c6-probe takes commands on its UART/ESP-NOW only.
 * Covers T1 (host up), T3 (enumeration), T4 (CDC), T5 (stream) and reconnection. Opt-in: starting the host takes the S3's
 * USB PHY away from USB-Serial-JTAG, so the USB console disappears until reboot.
 */
#include <stdio.h>
#include <string.h>

#include "diag.h"
#include "dialink_node.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/stream_buffer.h"
#include "freertos/task.h"
#include "usb/cdc_acm_host.h"
#include "usb/usb_host.h"

static const char *TAG = "usbc6";

static volatile bool s_started, s_connected;
static cdc_acm_dev_hdl_t s_cdc;
static StreamBufferHandle_t s_rx;
static dl_node_t *s_node;
static uint16_t s_vid, s_pid;
static volatile uint32_t s_rx_bytes, s_tx_bytes, s_tx_err, s_connects, s_stream_rx,
    s_stream_gaps, s_stream_bad;
static uint32_t s_stream_next;
static int64_t s_stream_t0;
static char s_peer[40];

/* ---- ZigProbe (c6-probe) text lines: "H,ver,ch,frames,..."*XX\n */
static char s_zl[200];
static size_t s_zl_len;
static volatile uint32_t s_zp_lines, s_zp_bad, s_zp_frames;
static char s_zp_ver[12];
static int s_zp_ch;

static int hexval(char c)
{
    return c >= '0' && c <= '9' ? c - '0' : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

static void zp_line(const char *l, size_t n)
{
    /* Only lines shaped like "X,...*HH"; DialLink/COBS bytes are ignored. */
    if (n < 5 || l[0] < 'A' || l[0] > 'Z' || l[1] != ',' || l[n - 3] != '*') return;
    int hi = hexval(l[n - 2]), lo = hexval(l[n - 1]);
    uint8_t ck = 0;
    for (size_t i = 0; i < n - 3; i++) ck ^= (uint8_t)l[i];
    if (hi < 0 || lo < 0 || ck != (uint8_t)(hi << 4 | lo)) {
        s_zp_bad++;
        return;
    }
    s_zp_lines++;
    if (l[0] == 'D' || l[0] == 'C' || l[0] == 'B') s_zp_frames++;
    if (l[0] == 'H') {
        char ver[12] = {0};
        int ch = 0;
        if (sscanf(l, "H,%11[^,],%d", ver, &ch) == 2) {
            bool first = !s_zp_ver[0];
            memcpy(s_zp_ver, ver, sizeof(s_zp_ver));
            s_zp_ch = ch;
            if (first) report_line("usb: ZigProbe c6-probe %s on Zigbee channel %d", ver, ch);
            results_set(TEST_USB, T_PASS, "ZigProbe %s ch%d", s_zp_ver, s_zp_ch);
        }
    }
}

static void zp_feed(const uint8_t *d, size_t len)
{
    for (size_t i = 0; i < len; i++) {
        char c = (char)d[i];
        if (c == '\n' || c == '\r') {
            if (s_zl_len) zp_line(s_zl, s_zl_len);
            s_zl_len = 0;
        } else if (s_zl_len < sizeof(s_zl)) {
            s_zl[s_zl_len++] = c;
        } else {
            s_zl_len = 0; /* overlong: not a ZigProbe line */
        }
    }
}

static bool data_cb(const uint8_t *data, size_t len, void *arg)
{
    s_rx_bytes += len;
    zp_feed(data, len);
    xStreamBufferSend(s_rx, data, len, 0);
    return true;
}

static void event_cb(const cdc_acm_host_dev_event_data_t *e, void *ctx)
{
    if (e->type == CDC_ACM_HOST_DEVICE_DISCONNECTED) {
        ESP_LOGW(TAG, "C6 disconnected");
        s_connected = false;
        cdc_acm_host_close(e->data.cdc_hdl);
        s_cdc = NULL;
        results_set(TEST_USB, T_WARN, "unplugged (connects %lu)", (unsigned long)s_connects);
    }
}

static int t_read(uint8_t *buf, size_t cap, uint32_t timeout_ms, void *ctx)
{
    return (int)xStreamBufferReceive(s_rx, buf, cap, pdMS_TO_TICKS(timeout_ms));
}

static bool t_write(const uint8_t *d, size_t n, void *ctx)
{
    cdc_acm_dev_hdl_t h = s_cdc;
    if (!s_connected || !h) return false;
    if (cdc_acm_host_data_tx_blocking(h, d, n, 100) != ESP_OK) {
        s_tx_err++;
        return false;
    }
    s_tx_bytes += n;
    return true;
}

static void on_frame(dl_node_t *n, const dl_frame_t *f, void *ctx)
{
    if (f->hdr.type == DL_TEST_STREAM_DATA && f->len >= 4) {
        uint32_t c;
        memcpy(&c, f->payload, 4);
        if (s_stream_rx == 0) s_stream_t0 = esp_timer_get_time();
        if (c != s_stream_next && s_stream_rx) s_stream_gaps++;
        s_stream_next = c + 1;
        for (size_t i = 4; i < f->len; i += 13) {
            if (f->payload[i] != (uint8_t)(c * 31u + i)) { s_stream_bad++; break; }
        }
        s_stream_rx++;
    }
}

static void on_peer(dl_node_t *n, const dl_hello_t *p, bool rebooted, void *ctx)
{
    snprintf(s_peer, sizeof(s_peer), "%.16s %.10s", p->fw_name, p->fw_version);
    report_line("usb: C6 HELLO %s%s", s_peer, rebooted ? " (rebooted)" : "");
    results_set(TEST_USB, T_PASS, "%04X:%04X %s", s_vid, s_pid, s_peer);
}

static void usb_lib_task(void *arg)
{
    for (;;) {
        uint32_t flags;
        usb_host_lib_handle_events(portMAX_DELAY, &flags);
        if (flags & USB_HOST_LIB_EVENT_FLAGS_NO_CLIENTS) usb_host_device_free_all();
    }
}

static void connect_task(void *arg)
{
    for (;;) {
        if (s_connected) {
            vTaskDelay(pdMS_TO_TICKS(200));
            continue;
        }
        cdc_acm_host_device_config_t dc = {
            .connection_timeout_ms = 1000,
            .out_buffer_size = 1024,
            .in_buffer_size = 1024,
            .event_cb = event_cb,
            .data_cb = data_cb,
        };
        cdc_acm_dev_hdl_t h = NULL;
        /* Prefer Espressif USB-Serial-JTAG (303A:1001, CDC on interface 0);
         * fall back to any CDC-ACM device so other bridges still work. */
        if (cdc_acm_host_open(0x303A, 0x1001, 0, &dc, &h) == ESP_OK) {
            s_vid = 0x303A;
            s_pid = 0x1001;
        } else if (cdc_acm_host_open(CDC_HOST_ANY_VID, CDC_HOST_ANY_PID, 0, &dc, &h) == ESP_OK) {
            s_vid = s_pid = 0; /* unknown bridge: see descriptor dump in the log */
        } else {
            results_set(TEST_USB, T_RUNNING, "host up, no device");
            continue;
        }
        cdc_acm_host_desc_print(h);
        s_cdc = h;
        /* DTR on, RTS off: on USB-Serial-JTAG, RTS asserted resets the C6. */
        cdc_acm_host_set_control_line_state(h, true, false);
        s_connects++;
        s_connected = true;
        report_line("usb: CDC device opened (connect #%lu)", (unsigned long)s_connects);
        results_set(TEST_USB, T_RUNNING, "CDC open, waiting HELLO");
    }
}

void usbc6_start(void)
{
    if (s_started) return;
    s_started = true;
    report_line("usb: starting host (USB console goes away until reboot)");
    usb_host_config_t hc = {.intr_flags = ESP_INTR_FLAG_LEVEL1};
    esp_err_t e = usb_host_install(&hc);
    if (e != ESP_OK) {
        results_set(TEST_USB, T_FAIL, "host install %s", esp_err_to_name(e));
        return;
    }
    xTaskCreatePinnedToCore(usb_lib_task, "usb_lib", 4096, NULL, 15, NULL, 0);
    ESP_ERROR_CHECK(cdc_acm_host_install(NULL));
    s_rx = xStreamBufferCreate(16384, 1);
    dl_node_cfg_t cfg = {.fw_name = "dialos-diag", .fw_version = "0.1.0", .role = DL_ROLE_DIALOS,
                         .read = t_read, .write = t_write, .on_frame = on_frame,
                         .on_peer = on_peer, .heartbeat_ms = 500, .core = 0};
    s_node = dl_node_start(&cfg);
    xTaskCreatePinnedToCore(connect_task, "usb_conn", 4096, NULL, 9, NULL, 0);
    results_set(TEST_USB, T_RUNNING, "host up, plug the C6");
}

/* Tap on the USB page: start the host, or run a 5 s stream test. */
void usbc6_action(void)
{
    if (!s_started) {
        usbc6_start();
        return;
    }
    if (!s_node || !dl_node_peer_alive(s_node)) return;
    s_stream_rx = s_stream_gaps = s_stream_bad = 0;
    s_stream_next = 0;
    dl_stream_cfg_t sc = {.rate_hz = 0, .payload_len = 256, .count = 2000, .reliable = 0};
    dl_node_send(s_node, DL_TEST_STREAM_START, 0, DL_PRIO_HIGH, &sc, sizeof(sc), true, NULL);
}

void usbc6_status_lines(char l[][40], int max)
{
    int i = 0;
    dl_node_stats_t st = {0};
    if (s_node) dl_node_get_stats(s_node, &st);
    snprintf(l[i++], 40, "HOST: %s", s_started ? "READY" : "tap to start");
    snprintf(l[i++], 40, "DEVICE: %s", s_connected ? "CONNECTED" : "-");
    if (s_zp_ver[0])
        snprintf(l[i++], 40, "ZigProbe %s ch%d", s_zp_ver, s_zp_ch);
    else
        snprintf(l[i++], 40, "%s", s_node && dl_node_peer_alive(s_node) ? s_peer : "no DialLink");
    snprintf(l[i++], 40, "RX %lu TX %lu B", (unsigned long)s_rx_bytes, (unsigned long)s_tx_bytes);
    snprintf(l[i++], 40, "ERR crc%lu cobs%lu tx%lu", (unsigned long)st.rx.err_crc,
             (unsigned long)st.rx.err_cobs, (unsigned long)s_tx_err);
    float secs = s_stream_rx ? (esp_timer_get_time() - s_stream_t0) / 1e6f : 0;
    if (s_zp_ver[0])
        snprintf(l[i++], 40, "lin %lu bad %lu zb %lu", (unsigned long)s_zp_lines,
                 (unsigned long)s_zp_bad, (unsigned long)s_zp_frames);
    else
        snprintf(l[i++], 40, "stream %lu gap%lu bad%lu", (unsigned long)s_stream_rx,
                 (unsigned long)s_stream_gaps, (unsigned long)s_stream_bad);
    if (i < max)
        snprintf(l[i++], 40, "%.0f kB/s", secs > 0 ? s_stream_rx * 0.27f / secs : 0.0f);
    while (i < max) l[i++][0] = 0;
}
