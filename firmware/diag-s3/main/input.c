/*
 * Touch (CST816D on I2C) and knob (two pulse lines, one per direction).
 *
 * Touch: the INT line only pulses, so the controller is polled at 100 Hz.
 * Knob: falling edges counted in the ISR with a 5 ms per-line debounce; the
 * edge timestamp feeds the "knob -> pixels" latency measurement.
 */
#include <stdlib.h>
#include <string.h>

#include "diag.h"
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "input";

i2c_master_bus_handle_t g_i2c_bus; /* shared with haptic.c */
static i2c_master_dev_handle_t s_tp;

static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static touch_state_t s_touch;
static bool s_tap_pending, s_swipe_pending;
static uint16_t s_tap_x, s_tap_y;
static int s_swipe_dir;

static knob_state_t s_knob;
static int64_t s_last_edge[2];
#define LAT_N 64
static uint32_t s_lat[LAT_N];
static uint32_t s_lat_n;
static int64_t s_lat_edge_done;

/* ------------------------------------------------------------ knob */

static void IRAM_ATTR knob_isr(void *arg)
{
    int idx = (int)(intptr_t)arg;
    int64_t now = esp_timer_get_time();
    if (now - s_last_edge[idx] < 5000) return;
    s_last_edge[idx] = now;
    portENTER_CRITICAL_ISR(&s_mux);
    if (idx == 0) { s_knob.cw++; s_knob.position++; }
    else { s_knob.ccw++; s_knob.position--; }
    s_knob.last_edge_us = now;
    portEXIT_CRITICAL_ISR(&s_mux);
}

void knob_get(knob_state_t *out)
{
    portENTER_CRITICAL(&s_mux);
    *out = s_knob;
    portEXIT_CRITICAL(&s_mux);
}

void knob_latency_sample(int64_t presented_us)
{
    knob_state_t k;
    knob_get(&k);
    if (k.last_edge_us == 0 || k.last_edge_us == s_lat_edge_done) return;
    s_lat_edge_done = k.last_edge_us;
    s_lat[s_lat_n % LAT_N] = (uint32_t)(presented_us - k.last_edge_us);
    s_lat_n++;
}

static int cmp_u32(const void *a, const void *b)
{
    uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return x < y ? -1 : x > y;
}

void knob_latency_stats(uint32_t *p50, uint32_t *p95, uint32_t *n)
{
    uint32_t cnt = s_lat_n < LAT_N ? s_lat_n : LAT_N;
    *n = s_lat_n;
    *p50 = *p95 = 0;
    if (!cnt) return;
    uint32_t tmp[LAT_N];
    memcpy(tmp, s_lat, cnt * sizeof(uint32_t));
    qsort(tmp, cnt, sizeof(uint32_t), cmp_u32);
    *p50 = tmp[cnt / 2];
    *p95 = tmp[(cnt * 95) / 100 >= cnt ? cnt - 1 : (cnt * 95) / 100];
}

/* ------------------------------------------------------------ touch */

void touch_get(touch_state_t *out)
{
    portENTER_CRITICAL(&s_mux);
    *out = s_touch;
    portEXIT_CRITICAL(&s_mux);
}

bool touch_take_tap(uint16_t *x, uint16_t *y)
{
    bool r;
    portENTER_CRITICAL(&s_mux);
    r = s_tap_pending;
    s_tap_pending = false;
    if (x) *x = s_tap_x;
    if (y) *y = s_tap_y;
    portEXIT_CRITICAL(&s_mux);
    return r;
}

bool touch_take_swipe(int *dir)
{
    bool r;
    portENTER_CRITICAL(&s_mux);
    r = s_swipe_pending;
    s_swipe_pending = false;
    *dir = s_swipe_dir;
    portEXIT_CRITICAL(&s_mux);
    return r;
}

static void touch_task(void *arg)
{
    bool was_down = false;
    int64_t down_at = 0;
    uint16_t x0 = 0, y0 = 0, lx = 0, ly = 0;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(10));
        uint8_t reg = 0x00, d[7];
        if (i2c_master_transmit_receive(s_tp, &reg, 1, d, sizeof(d), 20) != ESP_OK) continue;
        bool down = d[2] != 0;
        uint16_t x = ((d[3] & 0x0F) << 8) | d[4];
        uint16_t y = ((d[5] & 0x0F) << 8) | d[6];
        if (DIAG_ROT180) {
            x = LCD_W - 1 - (x < LCD_W ? x : LCD_W - 1);
            y = LCD_H - 1 - (y < LCD_H ? y : LCD_H - 1);
        }
        int64_t now = esp_timer_get_time();
        portENTER_CRITICAL(&s_mux);
        s_touch.touched = down;
        if (d[1]) s_touch.gesture = d[1];
        if (down) {
            s_touch.x = x;
            s_touch.y = y;
        }
        if (down && !was_down) {
            s_touch.touch_count++;
            down_at = now;
            x0 = x;
            y0 = y;
        }
        if (down) { lx = x; ly = y; }
        if (!down && was_down) {
            int dx = (int)lx - x0, dy = (int)ly - y0;
            if (now - down_at < 400000 && abs(dx) < 25 && abs(dy) < 25) {
                s_tap_pending = true;
                s_tap_x = lx;
                s_tap_y = ly;
                s_touch.tap_count++;
            } else if (abs(dx) > 60 && abs(dx) > abs(dy) * 2) {
                s_swipe_pending = true;
                s_swipe_dir = dx > 0 ? +1 : -1;
            }
        }
        portEXIT_CRITICAL(&s_mux);
        was_down = down;
    }
}

esp_err_t input_init(void)
{
    i2c_master_bus_config_t bc = {
        .i2c_port = I2C_NUM_0,
        .sda_io_num = PIN_I2C_SDA,
        .scl_io_num = PIN_I2C_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true, /* board has 5k1 pull-ups too */
    };
    ESP_ERROR_CHECK(i2c_new_master_bus(&bc, &g_i2c_bus));

    /* Short reset pulse on the (possible) touch reset line; harmless if unconnected. */
    gpio_config_t rst = {.pin_bit_mask = 1ULL << PIN_TP_RST, .mode = GPIO_MODE_OUTPUT};
    gpio_config(&rst);
    gpio_set_level(PIN_TP_RST, 0);
    vTaskDelay(pdMS_TO_TICKS(10));
    gpio_set_level(PIN_TP_RST, 1);
    vTaskDelay(pdMS_TO_TICKS(60));

    /* Knob */
    gpio_config_t k = {
        .pin_bit_mask = (1ULL << PIN_KNOB_CW) | (1ULL << PIN_KNOB_CCW),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .intr_type = GPIO_INTR_NEGEDGE,
    };
    gpio_config(&k);
    gpio_install_isr_service(0);
    gpio_isr_handler_add(PIN_KNOB_CW, knob_isr, (void *)0);
    gpio_isr_handler_add(PIN_KNOB_CCW, knob_isr, (void *)1);

    /* Touch controller identity */
    esp_err_t e = i2c_master_probe(g_i2c_bus, I2C_ADDR_TOUCH, 50);
    if (e != ESP_OK) {
        results_set(TEST_TOUCH, T_FAIL, "CST816 not on I2C 0x15");
        return e;
    }
    i2c_device_config_t dc = {.dev_addr_length = I2C_ADDR_BIT_LEN_7,
                              .device_address = I2C_ADDR_TOUCH, .scl_speed_hz = 300000};
    ESP_ERROR_CHECK(i2c_master_bus_add_device(g_i2c_bus, &dc, &s_tp));
    uint8_t reg = 0xA7, chip = 0, fw = 0;
    i2c_master_transmit_receive(s_tp, &reg, 1, &chip, 1, 50);
    reg = 0xA9;
    i2c_master_transmit_receive(s_tp, &reg, 1, &fw, 1, 50);
    report_line("touch: chip id 0x%02X (0xB6 = CST816D), fw 0x%02X", chip, fw);
    results_set(TEST_TOUCH, T_RUNNING, "id %02X - tap the screen", chip);
    xTaskCreatePinnedToCore(touch_task, "touch", 3072, NULL, 12, NULL, 1);
    ESP_LOGI(TAG, "input ready");
    return ESP_OK;
}
