/*
 * DialCore Diagnostics — minimal firmware for the board's second chip
 * (ESP32-U4WDH, classic ESP32) that validates everything DialCore will build on:
 *
 *   - the internal UART to the ESP32-S3 (IO23 = TX to S3, IO18 = RX from S3)
 *   - DialLink baseline: HELLO, caps, status, ping, echo, stream, counters
 *   - the second rotary encoder (EC2_A = IO19, EC2_B = IO22)   -> DL_INPUT_KNOB2
 *   - the PCM5100A DAC it owns: XSMT mute on IO32, I2S BCK IO25 / DIN IO26 /
 *     LRCK IO27                                                  -> DL_AUDIO_TONE
 *   - rollback: the image stays "pending verify" until DialOS confirms it
 *   - OTA over DialLink (ota.c): DialOS downloads the image and streams it here
 *   - ESP-NOW relay + Wi-Fi channel monitor for the ZProbe app (espnow.c)
 *
 * WARNING: flashing this replaces Waveshare's factory Bluetooth-audio firmware.
 * Back the 4 MB flash up first (docs/01-hardware.md, "Backup antes de gravar").
 */
#include <math.h>
#include <string.h>

#include "dialink_node.h"
#include "driver/gpio.h"
#include "driver/i2s_std.h"
#include "driver/uart.h"
#include "esp_app_desc.h"
#include "esp_chip_info.h"
#include "esp_flash.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "ota.h"
#include "ble.h"
#include "power.h"
#include "espnow.h"

static const char *TAG = "dialcore";
#define FW_VERSION (esp_app_get_description()->version)

#define LINK_UART UART_NUM_1
#define LINK_BAUD 921600
#define PIN_LINK_TX GPIO_NUM_23 /* net ESP32S3_RX */
#define PIN_LINK_RX GPIO_NUM_18 /* net ESP32S3_TX */

#define PIN_EC2_A GPIO_NUM_19
#define PIN_EC2_B GPIO_NUM_22
#define PIN_DAC_XSMT GPIO_NUM_32
#define PIN_I2S_BCK GPIO_NUM_25
#define PIN_I2S_DIN GPIO_NUM_26
#define PIN_I2S_WS GPIO_NUM_27

/* ------------------------------------------------------------ link transport */

static int uart_rd(uint8_t *buf, size_t cap, uint32_t timeout_ms, void *ctx)
{
    (void)ctx;
    /* Low power: poll less often, so the chip sleeps in longer stretches. */
    if (power_quiet()) timeout_ms = 50;
    int n = uart_read_bytes(LINK_UART, buf, cap, pdMS_TO_TICKS(timeout_ms));
    power_rx_seen(n > 0 ? (size_t)n : 0);
    return n;
}

static bool uart_wr(const uint8_t *data, size_t len, void *ctx)
{
    (void)ctx;
    /* Low power: no light sleep until the bytes are out of the FIFO. */
    bool hold = power_tx_begin();
    if (power_peer_sleeps()) {
        /* the S3 may be in light sleep: its RX line wakes it, losing what
           woke it. Two bursts of delimiters (harmless to the decoder) first,
           the second one landing while it is awake. */
        static const uint8_t wake[8] = {0};
        uart_write_bytes(LINK_UART, wake, sizeof(wake));
        uart_wait_tx_done(LINK_UART, pdMS_TO_TICKS(5));
        esp_rom_delay_us(1500);
        uart_write_bytes(LINK_UART, wake, sizeof(wake));
        uart_wait_tx_done(LINK_UART, pdMS_TO_TICKS(5));
        esp_rom_delay_us(500);
    }
    bool ok = uart_write_bytes(LINK_UART, data, len) == (int)len;
    if (hold) {
        uart_wait_tx_done(LINK_UART, pdMS_TO_TICKS(20));
        power_tx_end();
    }
    return ok;
}

/* ------------------------------------------------------------ second encoder */
/*
 * Measured on the S3 side (docs/01-hardware.md): the knob lines are not a
 * quadrature pair but one active-low pulse line per direction, 15–30 ms long.
 * Count falling edges with a 5 ms software debounce. Which line is clockwise
 * on this chip is confirmed in Phase 0 (the factory image reports IO19 = A).
 */
static QueueHandle_t s_knob_q;
static volatile int64_t s_last_edge_us[2];

static void IRAM_ATTR knob_isr(void *arg)
{
    int idx = (int)(intptr_t)arg;
    int64_t now = esp_timer_get_time();
    if (now - s_last_edge_us[idx] < 5000) {
        return;
    }
    s_last_edge_us[idx] = now;
    int8_t step = idx == 0 ? +1 : -1;
    BaseType_t woken = pdFALSE;
    xQueueSendFromISR(s_knob_q, &step, &woken);
    portYIELD_FROM_ISR(woken);
}

static void knob_init(void)
{
    s_knob_q = xQueueCreate(64, sizeof(int8_t));
    gpio_config_t io = {
        .pin_bit_mask = (1ULL << PIN_EC2_A) | (1ULL << PIN_EC2_B),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE, /* the board also has 10k pull-ups */
        .intr_type = GPIO_INTR_NEGEDGE,
    };
    ESP_ERROR_CHECK(gpio_config(&io));
    ESP_ERROR_CHECK(gpio_install_isr_service(0));
    gpio_isr_handler_add(PIN_EC2_A, knob_isr, (void *)0);
    gpio_isr_handler_add(PIN_EC2_B, knob_isr, (void *)1);
}

typedef struct __attribute__((packed)) {
    int8_t steps;
    uint32_t t_us;
} knob_evt_t;

static void knob_task(void *arg)
{
    dl_node_t *node = arg;
    for (;;) {
        int8_t step;
        if (xQueueReceive(s_knob_q, &step, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        /* Coalesce bursts: one frame per 10 ms at most. */
        int sum = step;
        vTaskDelay(pdMS_TO_TICKS(10));
        while (xQueueReceive(s_knob_q, &step, 0) == pdTRUE) {
            sum += step;
        }
        if (sum > 127) sum = 127;
        if (sum < -127) sum = -127;
        knob_evt_t e = {.steps = (int8_t)sum, .t_us = (uint32_t)esp_timer_get_time()};
        dl_node_send(node, DL_INPUT_KNOB2, DL_F_EVENT, DL_PRIO_HIGH, &e, sizeof(e), false, NULL);
    }
}

/* ------------------------------------------------------------ DAC tone */

static i2s_chan_handle_t s_tx;
static QueueHandle_t s_tone_q;

static void dac_mute(bool mute)
{
    gpio_set_level(PIN_DAC_XSMT, mute ? 0 : 1); /* XSMT is active-low soft mute */
}

static void audio_init(void)
{
    gpio_config_t io = {.pin_bit_mask = 1ULL << PIN_DAC_XSMT, .mode = GPIO_MODE_OUTPUT};
    ESP_ERROR_CHECK(gpio_config(&io));
    dac_mute(true);

    i2s_chan_config_t chan = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    ESP_ERROR_CHECK(i2s_new_channel(&chan, &s_tx, NULL));
    i2s_std_config_t std = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(44100),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT,
                                                        I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .mclk = I2S_GPIO_UNUSED, /* PCM5100A SCK is grounded: PLL from BCK */
            .bclk = PIN_I2S_BCK,
            .ws = PIN_I2S_WS,
            .dout = PIN_I2S_DIN,
            .din = I2S_GPIO_UNUSED,
        },
    };
    ESP_ERROR_CHECK(i2s_channel_init_std_mode(s_tx, &std));
    ESP_ERROR_CHECK(i2s_channel_enable(s_tx));
}

static void tone_task(void *arg)
{
    (void)arg;
    static int16_t buf[2 * 256];
    for (;;) {
        dl_tone_t t;
        if (xQueueReceive(s_tone_q, &t, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        float amp = 32767.0f * (t.volume_pct > 100 ? 100 : t.volume_pct) / 100.0f * 0.5f;
        uint32_t total = 44100u * t.duration_ms / 1000u;
        float phase = 0, inc = 2.0f * (float)M_PI * t.freq_hz / 44100.0f;
        dac_mute(false);
        for (uint32_t done = 0; done < total;) {
            uint32_t n = total - done > 256 ? 256 : total - done;
            for (uint32_t i = 0; i < n; i++) {
                /* 5 ms fade in/out avoids clicks */
                float env = 1.0f;
                uint32_t pos = done + i, edge = 220;
                if (pos < edge) env = (float)pos / edge;
                if (total - pos < edge) env = (float)(total - pos) / edge;
                int16_t s = (int16_t)(amp * env * sinf(phase));
                phase += inc;
                if (phase > 2.0f * (float)M_PI) phase -= 2.0f * (float)M_PI;
                buf[2 * i] = s;
                buf[2 * i + 1] = s;
            }
            size_t written;
            i2s_channel_write(s_tx, buf, n * 4, &written, portMAX_DELAY);
            done += n;
        }
        dac_mute(true);
    }
}

/* ------------------------------------------------------------ messages */

static void on_frame(dl_node_t *node, const dl_frame_t *f, void *ctx)
{
    (void)ctx;
    if (f->hdr.flags & DL_F_RESPONSE) {
        return;
    }
    if (power_on_frame(node, f) || dc_ota_frame(node, f) || espnow_on_frame(node, f) || ble_on_frame(node, f)) {
        return;
    }
    switch (f->hdr.type) {
    case DL_AUDIO_TONE: {
        dl_tone_t t = {.freq_hz = 880, .duration_ms = 200, .volume_pct = 30};
        memcpy(&t, f->payload, f->len < sizeof(t) ? f->len : sizeof(t));
        if (t.duration_ms > 5000) t.duration_ms = 5000;
        bool ok = xQueueSend(s_tone_q, &t, 0) == pdTRUE;
        dl_node_result(node, f, ok ? 0 : -16, ok ? NULL : "busy");
        return;
    }
    case DL_AUDIO_MUTE:
        dac_mute(f->len ? f->payload[0] != 0 : true);
        dl_node_result(node, f, 0, NULL);
        return;
    case DL_OTA_CONFIRM: {
        /* DialOS saw this firmware answer correctly: keep it. */
        esp_err_t e = esp_ota_mark_app_valid_cancel_rollback();
        dl_node_result(node, f, e == ESP_OK ? 0 : -5, esp_err_to_name(e));
        ESP_LOGI(TAG, "image confirmed by DialOS: %s", esp_err_to_name(e));
        return;
    }
    default:
        dl_node_result(node, f, -38, "unsupported");
        return;
    }
}

static void on_peer(dl_node_t *node, const dl_hello_t *peer, bool rebooted, void *ctx)
{
    (void)node;
    (void)ctx;
    ESP_LOGI(TAG, "DialOS peer: %.*s %.*s%s", (int)sizeof(peer->fw_name), peer->fw_name,
             (int)sizeof(peer->fw_version), peer->fw_version, rebooted ? " (rebooted)" : "");
    if (rebooted) {
        espnow_peer_lost(); /* a fresh DialOS asks for the radio again */
        power_peer_rebooted();
    }
}

static void on_lost(dl_node_t *node, void *ctx)
{
    (void)node;
    (void)ctx;
    espnow_peer_lost();
}

static void log_chip(void)
{
    esp_chip_info_t ci;
    esp_chip_info(&ci);
    uint32_t flash = 0;
    esp_flash_get_size(NULL, &flash);
    const esp_partition_t *run = esp_ota_get_running_partition();
    esp_ota_img_states_t st = ESP_OTA_IMG_UNDEFINED;
    esp_ota_get_state_partition(run, &st);
    ESP_LOGI(TAG, "DialCore diag %s | ESP32 rev v%d.%d, %d core(s), flash %" PRIu32 " MB, "
                  "running %s (state %d)",
             FW_VERSION, ci.revision / 100, ci.revision % 100, ci.cores, flash >> 20,
             run->label, (int)st);
}

void app_main(void)
{
    log_chip();

    uart_config_t uc = {
        .baud_rate = LINK_BAUD,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
    ESP_ERROR_CHECK(uart_driver_install(LINK_UART, 8192, 8192, 0, NULL, 0));
    ESP_ERROR_CHECK(uart_param_config(LINK_UART, &uc));
    ESP_ERROR_CHECK(uart_set_pin(LINK_UART, PIN_LINK_TX, PIN_LINK_RX, UART_PIN_NO_CHANGE,
                                 UART_PIN_NO_CHANGE));

    power_init(PIN_LINK_RX);
    knob_init();
    audio_init();
    s_tone_q = xQueueCreate(4, sizeof(dl_tone_t));

    static const dl_cap_t caps[] = {
        {.service = DL_SVC_SYS, .version = 2, .state = 1, .flags = 0x01 /* power contract: DL_SYS_POWER replies "pw2 L S" */},
        {.service = DL_SVC_INPUT, .version = 1, .state = 1},
        {.service = DL_SVC_AUDIO, .version = 1, .state = 1, .flags = 0x01 /* tone only */},
        {.service = DL_SVC_OTA, .version = 1, .state = 1},
        {.service = DL_SVC_ESPNOW, .version = 1, .state = 1},
        {.service = DL_SVC_BLE, .version = 1, .state = 1, .flags = 0x01 /* passive scan */},
    };
    dl_node_cfg_t cfg = {
        .fw_name = "dialcore-diag",
        .fw_version = FW_VERSION,
        .role = DL_ROLE_DIALCORE,
        .read = uart_rd,
        .write = uart_wr,
        .on_frame = on_frame,
        .on_peer = on_peer,
        .on_peer_lost = on_lost,
        .caps = caps,
        .n_caps = sizeof(caps) / sizeof(caps[0]),
        .heartbeat_ms = 500,
        .core = 1,
    };
    dl_node_t *node = dl_node_start(&cfg);
    power_set_node(node);
    dc_ota_init(node);
    espnow_init(node);
    ble_init(node);
    xTaskCreate(knob_task, "knob2", 3072, node, 9, NULL);
    xTaskCreate(tone_task, "tone", 4096, NULL, 6, NULL);

    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(5000));
        dl_node_stats_t st;
        dl_node_get_stats(node, &st);
        ESP_LOGI(TAG, "peer=%d rx=%" PRIu32 " crc=%" PRIu32 " cobs=%" PRIu32 " retx=%" PRIu32
                      " heap=%" PRIu32,
                 dl_node_peer_alive(node), st.link.rx_frames, st.rx.err_crc, st.rx.err_cobs,
                 st.link.tx_retransmits, esp_get_free_heap_size());
    }
}
