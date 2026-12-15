/*
 * Touch (CST816D, I2C 0x15, polled at 100 Hz: its INT line only pulses) and
 * knob (one active-low pulse line per direction, ~40 pulses per turn; there is
 * no push button under the knob).
 *
 * Knob debounce: a pulse counts only on a falling edge after the line has
 * been high for at least 2 ms, and at most once per 8 ms per line. The
 * release of a 15-30 ms pulse can chatter, and with a plain "5 ms since the
 * last edge" filter that chatter was counted as a second step.
 */
#include "dial_bsp.h"
#include "driver/gpio.h"
#include "hal/gpio_ll.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "bsp_input";

static i2c_master_bus_handle_t s_bus;
static i2c_master_dev_handle_t s_tp;
static volatile bool s_rot180;
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static volatile bool s_down;
static volatile uint16_t s_x, s_y;
static volatile int s_knob_acc;
static volatile int64_t s_knob_last, s_edge[2], s_rise[2];
static TaskHandle_t s_knob_notify;
static volatile int s_touch_period_ms = 10;

void dial_touch_set_period(int ms)
{
    s_touch_period_ms = ms < 10 ? 10 : ms > 200 ? 200 : ms;
}

void dial_knob_set_notify(TaskHandle_t task)
{
    s_knob_notify = task;
}

static void IRAM_ATTR knob_isr(void *arg)
{
    int idx = (int)(intptr_t)arg;
    int pin = idx == 0 ? DIAL_PIN_KNOB_CW : DIAL_PIN_KNOB_CCW;
    int64_t now = esp_timer_get_time();
    if (gpio_ll_get_level(&GPIO, pin)) { /* rising: pulse ended */
        s_rise[idx] = now;
        return;
    }
    if (now - s_rise[idx] < 2000) return; /* chatter right after a release */
    if (now - s_edge[idx] < 8000) return; /* chatter right after a press */
    s_edge[idx] = now;
    portENTER_CRITICAL_ISR(&s_mux);
    s_knob_acc += idx == 0 ? 1 : -1;
    s_knob_last = now;
    portEXIT_CRITICAL_ISR(&s_mux);
    if (s_knob_notify) {
        BaseType_t woken = pdFALSE;
        vTaskNotifyGiveFromISR(s_knob_notify, &woken);
        portYIELD_FROM_ISR(woken);
    }
}

int dial_knob_take(void)
{
    portENTER_CRITICAL(&s_mux);
    int v = s_knob_acc;
    s_knob_acc = 0;
    portEXIT_CRITICAL(&s_mux);
    return v;
}

int64_t dial_knob_last_us(void)
{
    return s_knob_last;
}

bool dial_touch_read(uint16_t *x, uint16_t *y)
{
    portENTER_CRITICAL(&s_mux);
    bool d = s_down;
    *x = s_x;
    *y = s_y;
    portEXIT_CRITICAL(&s_mux);
    return d;
}

void dial_input_set_rotate180(bool on)
{
    s_rot180 = on;
}

i2c_master_bus_handle_t dial_i2c_bus(void)
{
    return s_bus;
}

static void touch_task(void *arg)
{
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(s_touch_period_ms));
        uint8_t reg = 0x00, d[7];
        if (i2c_master_transmit_receive(s_tp, &reg, 1, d, sizeof(d), 20) != ESP_OK) continue;
        bool down = d[2] != 0;
        uint16_t x = ((d[3] & 0x0F) << 8) | d[4];
        uint16_t y = ((d[5] & 0x0F) << 8) | d[6];
        if (x >= DIAL_LCD_W) x = DIAL_LCD_W - 1;
        if (y >= DIAL_LCD_H) y = DIAL_LCD_H - 1;
        if (s_rot180) {
            x = DIAL_LCD_W - 1 - x;
            y = DIAL_LCD_H - 1 - y;
        }
        portENTER_CRITICAL(&s_mux);
        s_down = down;
        if (down) {
            s_x = x;
            s_y = y;
        }
        portEXIT_CRITICAL(&s_mux);
    }
}

esp_err_t dial_input_init(bool rotate180)
{
    s_rot180 = rotate180;
    i2c_master_bus_config_t bc = {
        .i2c_port = I2C_NUM_0,
        .sda_io_num = DIAL_PIN_I2C_SDA,
        .scl_io_num = DIAL_PIN_I2C_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    ESP_ERROR_CHECK(i2c_new_master_bus(&bc, &s_bus));

    gpio_config_t rst = {.pin_bit_mask = 1ULL << DIAL_PIN_TP_RST, .mode = GPIO_MODE_OUTPUT};
    gpio_config(&rst);
    gpio_set_level(DIAL_PIN_TP_RST, 0);
    vTaskDelay(pdMS_TO_TICKS(10));
    gpio_set_level(DIAL_PIN_TP_RST, 1);
    vTaskDelay(pdMS_TO_TICKS(60));

    gpio_config_t k = {
        .pin_bit_mask = (1ULL << DIAL_PIN_KNOB_CW) | (1ULL << DIAL_PIN_KNOB_CCW),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .intr_type = GPIO_INTR_ANYEDGE,
    };
    gpio_config(&k);
    gpio_install_isr_service(0);
    gpio_isr_handler_add(DIAL_PIN_KNOB_CW, knob_isr, (void *)0);
    gpio_isr_handler_add(DIAL_PIN_KNOB_CCW, knob_isr, (void *)1);

    i2c_device_config_t dc = {.dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = 0x15,
                              .scl_speed_hz = 300000};
    esp_err_t e = i2c_master_bus_add_device(s_bus, &dc, &s_tp);
    if (e != ESP_OK) return e;
    xTaskCreatePinnedToCore(touch_task, "touch", 3072, NULL, 12, NULL, 1);
    ESP_LOGI(TAG, "touch + knob ready");
    return ESP_OK;
}
