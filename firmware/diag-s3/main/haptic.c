/*
 * DRV2605L haptic driver (I2C 0x5A) with an LRA (~161 Hz measured elsewhere).
 *
 * Two board facts this file depends on:
 *  - the output stage is enabled by GPIO38 held high (schematic says 3V3);
 *    with it low the chip talks normally but the motor never moves and the
 *    diagnostic reports 0xE9 instead of 0xE0;
 *  - MODE = 0x80 (device reset) must NEVER be written on this board: the chip
 *    then answers at another address until the next power cycle.
 */
#include "diag.h"
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

extern i2c_master_bus_handle_t g_i2c_bus;
static i2c_master_dev_handle_t s_dev;
static uint8_t s_diag = 0xFF;

static esp_err_t wr(uint8_t reg, uint8_t v)
{
    if (reg == 0x01 && (v & 0x80)) {
        return ESP_ERR_NOT_ALLOWED; /* never reset the chip, see header */
    }
    uint8_t b[2] = {reg, v};
    return i2c_master_transmit(s_dev, b, 2, 50);
}

static uint8_t rd(uint8_t reg)
{
    uint8_t v = 0;
    i2c_master_transmit_receive(s_dev, &reg, 1, &v, 1, 50);
    return v;
}

static bool go_and_wait(int timeout_ms)
{
    wr(0x0C, 1);
    for (int t = 0; t < timeout_ms; t += 10) {
        vTaskDelay(pdMS_TO_TICKS(10));
        if (!(rd(0x0C) & 1)) return true;
    }
    return false;
}

uint8_t haptic_diag_status(void)
{
    return s_diag;
}

void haptic_play(uint8_t effect)
{
    if (!s_dev) return;
    wr(0x01, 0x00);   /* internal trigger */
    wr(0x04, effect); /* waveform sequencer slot 1 */
    wr(0x05, 0);
    wr(0x0C, 1);
}

esp_err_t haptic_init(bool drive_enable_pin)
{
    if (drive_enable_pin) {
        gpio_config_t en = {.pin_bit_mask = 1ULL << PIN_HAPTIC_EN, .mode = GPIO_MODE_OUTPUT};
        gpio_config(&en);
        gpio_set_level(PIN_HAPTIC_EN, 1);
        vTaskDelay(pdMS_TO_TICKS(2));
    }
    if (i2c_master_probe(g_i2c_bus, I2C_ADDR_HAPTIC, 50) != ESP_OK) {
        results_set(TEST_HAPTIC, T_FAIL, "DRV2605 not on I2C 0x5A");
        return ESP_ERR_NOT_FOUND;
    }
    i2c_device_config_t dc = {.dev_addr_length = I2C_ADDR_BIT_LEN_7,
                              .device_address = I2C_ADDR_HAPTIC, .scl_speed_hz = 300000};
    ESP_ERROR_CHECK(i2c_master_bus_add_device(g_i2c_bus, &dc, &s_dev));

    uint8_t status = rd(0x00);
    report_line("haptic: status 0x%02X, device id %u (7 = DRV2605L)", status, status >> 5);

    wr(0x01, 0x00);                         /* leave standby */
    wr(0x1A, (rd(0x1A) & 0x7F) | 0x80);     /* N_ERM_LRA = 1: LRA */
    wr(0x03, 6);                            /* LRA effect library */

    /* Built-in diagnostic: tells "motor connected" from "output stage off". */
    wr(0x01, 0x06);
    go_and_wait(1000);
    s_diag = rd(0x00);
    /* Auto-calibration for the LRA (rated/clamp left at defaults for v0.1). */
    wr(0x01, 0x07);
    bool cal_ok = go_and_wait(1500);
    uint8_t after = rd(0x00);
    uint8_t comp = rd(0x18), bemf = rd(0x19), period = rd(0x22);
    wr(0x01, 0x00);
    report_line("haptic: diag 0x%02X, cal %s status 0x%02X comp 0x%02X bemf 0x%02X "
                "lra_period %u (x98.46us)",
                s_diag, cal_ok ? "done" : "timeout", after, comp, bemf, period);

    bool ok = (s_diag & 0x08) == 0;
    results_set(TEST_HAPTIC, ok ? T_PASS : T_FAIL, "diag %02X %s", s_diag,
                ok ? "motor OK" : (drive_enable_pin ? "open/short" : "EN not driven"));
    haptic_play(1); /* strong click: you should feel it now */
    return ESP_OK;
}
