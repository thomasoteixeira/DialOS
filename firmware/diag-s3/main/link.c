/*
 * Internal UART to the classic ESP32 (DialCore).
 *
 * Sources disagree on the S3 pins:
 *   schematic sheet 2        : S3 TX = GPIO38, S3 RX = GPIO48
 *   factory firmware + scope : S3 TX = GPIO40, S3 RX = GPIO39 (921600 8N1)
 * The ESP32 side is IO23 (TX) / IO18 (RX) in every source.
 *
 * The classic ESP32 idles its TX line high, so the S3 pin that reads high
 * against an internal pull-down is the RX pin. This probe settles it on each
 * board and the result is written in the report.
 */
#include <string.h>

#include "diag.h"
#include "dialink_node.h"
#include "driver/gpio.h"
#include "driver/uart.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"

#define LINK_UART UART_NUM_1
#define LINK_BAUD 921600

static int s_tx = -1, s_rx = -1;
static dl_node_t *s_node;
static volatile uint32_t s_raw_bytes, s_bd_bytes, s_knob2;
static volatile int32_t s_knob2_pos;
static char s_peer_name[40];

int link_pin_tx(void)
{
    return s_tx;
}

static int probe_level(int pin)
{
    gpio_config_t c = {.pin_bit_mask = 1ULL << pin, .mode = GPIO_MODE_INPUT,
                       .pull_down_en = GPIO_PULLDOWN_ENABLE};
    gpio_config(&c);
    esp_rom_delay_us(500);
    int high = 0;
    for (int i = 0; i < 20; i++) {
        high += gpio_get_level(pin);
        esp_rom_delay_us(50);
    }
    gpio_reset_pin(pin);
    return high; /* 20 = held high the whole time */
}

static void choose_pins(void)
{
#if CONFIG_DIAG_LINK_PINS_40_39
    s_tx = 40, s_rx = 39;
    report_line("link: pins forced TX40/RX39");
#elif CONFIG_DIAG_LINK_PINS_38_48
    s_tx = 38, s_rx = 48;
    report_line("link: pins forced TX38/RX48");
#else
    int h39 = probe_level(39), h48 = probe_level(48);
    report_line("link probe: GPIO39 high %d/20, GPIO48 high %d/20 (pull-down)", h39, h48);
    if (h39 >= 18 && h48 < 18) {
        s_tx = 40, s_rx = 39;
    } else if (h48 >= 18 && h39 < 18) {
        s_tx = 38, s_rx = 48;
    } else {
        s_tx = 40, s_rx = 39; /* measured default */
        report_line("link probe inconclusive, using measured default TX40/RX39");
    }
#endif
}

static int rd(uint8_t *buf, size_t cap, uint32_t timeout_ms, void *ctx)
{
    int n = uart_read_bytes(LINK_UART, buf, cap, pdMS_TO_TICKS(timeout_ms));
    for (int i = 0; i < n; i++) s_bd_bytes += buf[i] == 0xBD;
    if (n > 0) s_raw_bytes += n;
    return n;
}

static bool wr(const uint8_t *d, size_t n, void *ctx)
{
    return uart_write_bytes(LINK_UART, d, n) == (int)n;
}

static void on_peer(dl_node_t *n, const dl_hello_t *p, bool rebooted, void *ctx)
{
    snprintf(s_peer_name, sizeof(s_peer_name), "%.16s %.12s", p->fw_name, p->fw_version);
    report_line("link: DialCore says HELLO: %s, chip %u rev %u, caps 0x%08" PRIx32 "%s",
                s_peer_name, p->chip, p->chip_rev, p->caps_bitmap, rebooted ? " (rebooted)" : "");
    results_set(TEST_LINK, T_PASS, "%s TX%d", s_peer_name, s_tx);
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
    results_set(TEST_LINK, T_WARN, "DialCore lost");
}

void link_start(void)
{
    choose_pins();
    uart_config_t uc = {.baud_rate = LINK_BAUD, .data_bits = UART_DATA_8_BITS,
                        .parity = UART_PARITY_DISABLE, .stop_bits = UART_STOP_BITS_1,
                        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE, .source_clk = UART_SCLK_DEFAULT};
    ESP_ERROR_CHECK(uart_driver_install(LINK_UART, 8192, 8192, 0, NULL, 0));
    ESP_ERROR_CHECK(uart_param_config(LINK_UART, &uc));
    ESP_ERROR_CHECK(uart_set_pin(LINK_UART, s_tx, s_rx, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE));
    dl_node_cfg_t cfg = {.fw_name = "dialos-diag", .fw_version = "0.1.0",
                         .role = DL_ROLE_DIALOS, .read = rd, .write = wr, .on_frame = on_frame,
                         .on_peer = on_peer, .on_peer_lost = on_lost, .heartbeat_ms = 500,
                         .core = 0};
    s_node = dl_node_start(&cfg);
    results_set(TEST_LINK, T_RUNNING, "waiting HELLO (TX%d RX%d)", s_tx, s_rx);
}

void link_action_ping(void)
{
    if (s_node) dl_node_ping(s_node);
}

void link_action_tone(void)
{
    if (!s_node) return;
    dl_tone_t t = {.freq_hz = 880, .duration_ms = 250, .volume_pct = 30};
    dl_node_send(s_node, DL_AUDIO_TONE, 0, DL_PRIO_HIGH, &t, sizeof(t), true, NULL);
}

void link_status_lines(char l[][40], int max)
{
    int i = 0;
    dl_node_stats_t st = {0};
    if (s_node) dl_node_get_stats(s_node, &st);
    snprintf(l[i++], 40, "pins TX%d RX%d 921600", s_tx, s_rx);
    snprintf(l[i++], 40, "%s", s_node && dl_node_peer_alive(s_node) ? s_peer_name : "no DialLink peer");
    snprintf(l[i++], 40, "raw %lu B  0xBD %lu", (unsigned long)s_raw_bytes, (unsigned long)s_bd_bytes);
    snprintf(l[i++], 40, "rx %lu crc %lu cobs %lu", (unsigned long)st.link.rx_frames,
             (unsigned long)st.rx.err_crc, (unsigned long)st.rx.err_cobs);
    snprintf(l[i++], 40, "rtt %lu us retx %lu", (unsigned long)st.last_rtt_us,
             (unsigned long)st.link.tx_retransmits);
    snprintf(l[i++], 40, "knob2 %ld (%lu ev)", (long)s_knob2_pos, (unsigned long)s_knob2);
    if (i < max && s_bd_bytes && !(s_node && dl_node_peer_alive(s_node)))
        snprintf(l[i++], 40, "factory fw talking?");
    while (i < max) l[i++][0] = 0;
}
