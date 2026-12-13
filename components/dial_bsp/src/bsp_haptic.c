/*
 * DRV2605L (I2C 0x5A) driving an LRA (~169 Hz measured on Dial #1).
 * HAPTIC_EN is tied to 3V3 on this board (confirmed on the bench).
 * Never write MODE = 0x80 (device reset): the chip then misbehaves until a
 * power cycle.
 */
#include "dial_bsp.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

static const char *TAG = "bsp_haptic";
static i2c_master_dev_handle_t s_dev;
static QueueHandle_t s_q;

static esp_err_t wr(uint8_t reg, uint8_t v)
{
    if (reg == 0x01 && (v & 0x80)) return ESP_ERR_NOT_ALLOWED;
    uint8_t b[2] = {reg, v};
    return i2c_master_transmit(s_dev, b, 2, 50);
}

static uint8_t rd(uint8_t reg)
{
    uint8_t v = 0;
    i2c_master_transmit_receive(s_dev, &reg, 1, &v, 1, 50);
    return v;
}

static void haptic_task(void *arg)
{
    /* Auto-calibration first (~1 s), without blocking the boot. */
    wr(0x01, 0x07);
    wr(0x0C, 1);
    for (int t = 0; t < 150 && (rd(0x0C) & 1); t++) vTaskDelay(pdMS_TO_TICKS(10));
    wr(0x01, 0x00);
    ESP_LOGI(TAG, "LRA calibrated: status 0x%02X comp 0x%02X bemf 0x%02X", rd(0x00), rd(0x18),
             rd(0x19));
    uint8_t fx;
    for (;;) {
        if (xQueueReceive(s_q, &fx, portMAX_DELAY) != pdTRUE) continue;
        /* Coalesce bursts (fast knob spins): play only the latest effect. */
        while (xQueueReceive(s_q, &fx, 0) == pdTRUE) {
        }
        wr(0x04, fx);
        wr(0x05, 0);
        wr(0x0C, 1);
    }
}

void dial_haptic_play(uint8_t effect)
{
    if (s_q) xQueueSend(s_q, &effect, 0);
}

esp_err_t dial_haptic_init(void)
{
    i2c_master_bus_handle_t bus = dial_i2c_bus();
    if (!bus || i2c_master_probe(bus, 0x5A, 50) != ESP_OK) return ESP_ERR_NOT_FOUND;
    i2c_device_config_t dc = {.dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = 0x5A,
                              .scl_speed_hz = 300000};
    esp_err_t e = i2c_master_bus_add_device(bus, &dc, &s_dev);
    if (e != ESP_OK) return e;
    wr(0x01, 0x00);                     /* leave standby, internal trigger */
    wr(0x1A, (rd(0x1A) & 0x7F) | 0x80); /* LRA */
    wr(0x03, 6);                        /* LRA library */
    s_q = xQueueCreate(8, 1);
    xTaskCreatePinnedToCore(haptic_task, "haptic", 3072, NULL, 6, NULL, 0);
    return ESP_OK;
}
