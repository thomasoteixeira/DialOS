/*
 * DialLink to DialCore (classic ESP32) over the internal UART.
 * Pins confirmed on the bench: S3 TX = GPIO38, RX = GPIO48, 921600 8N1.
 */
#include <stdio.h>
#include <string.h>

#include "dial_bsp.h"
#include "dialink_node.h"
#include "driver/uart.h"
#include "esp_app_desc.h"
#include "esp_log.h"
#include "link.h"

static const char *TAG = "link";
#define LINK_UART UART_NUM_1

static dl_node_t *s_node;
static volatile uint32_t s_knob2;
static volatile int32_t s_knob2_pos;
static char s_peer[40];

static int rd(uint8_t *buf, size_t cap, uint32_t timeout_ms, void *ctx)
{
    return uart_read_bytes(LINK_UART, buf, cap, pdMS_TO_TICKS(timeout_ms));
}

static bool wr(const uint8_t *d, size_t n, void *ctx)
{
    return uart_write_bytes(LINK_UART, d, n) == (int)n;
}

static void on_peer(dl_node_t *n, const dl_hello_t *p, bool rebooted, void *ctx)
{
    snprintf(s_peer, sizeof(s_peer), "%.16s %.12s", p->fw_name, p->fw_version);
    ESP_LOGI(TAG, "DialCore HELLO: %s%s", s_peer, rebooted ? " (rebooted)" : "");
    /* Tell DialCore its image works, so its bootloader keeps it (rollback guard). */
    dl_node_send(n, DL_OTA_CONFIRM, 0, DL_PRIO_CONTROL, NULL, 0, true, NULL);
}

static void on_frame(dl_node_t *n, const dl_frame_t *f, void *ctx)
{
    if (f->hdr.type == DL_INPUT_KNOB2 && f->len >= 1) {
        s_knob2++;
        s_knob2_pos += (int8_t)f->payload[0];
    }
}

static void on_lost(dl_node_t *n, void *ctx)
{
    ESP_LOGW(TAG, "DialCore lost");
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
    s_node = dl_node_start(&cfg);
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
