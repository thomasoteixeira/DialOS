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
#include <stdlib.h>
#include "driver/gpio.h"
#include "hal/gpio_ll.h"
#include "esp_log.h"
#include "esp_pm.h"
#include "esp_sleep.h"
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
/* light sleep (dial_input_set_sleep) */
static TaskHandle_t s_touch_task;
static esp_pm_lock_handle_t s_awake; /* held except while armed */
static volatile bool s_sleep_req, s_armed, s_was_armed;
static volatile int64_t s_touch_last;
#define QUIET_US 3000000

/* ISR: the first input while armed. Level interrupts would keep firing:
 * silence them, keep the chip awake and let the touch task restore edges. */
static void IRAM_ATTR disarm_isr(void)
{
    portENTER_CRITICAL_ISR(&s_mux);
    bool was = s_armed;
    s_armed = false;
    portEXIT_CRITICAL_ISR(&s_mux);
    if (!was) return;
    gpio_ll_intr_disable(&GPIO, DIAL_PIN_KNOB_CW);
    gpio_ll_intr_disable(&GPIO, DIAL_PIN_KNOB_CCW);
    gpio_ll_intr_disable(&GPIO, DIAL_PIN_TP_INT);
    if (s_awake) esp_pm_lock_acquire(s_awake);
    BaseType_t woken = pdFALSE;
    if (s_touch_task) vTaskNotifyGiveFromISR(s_touch_task, &woken);
    if (s_knob_notify) vTaskNotifyGiveFromISR(s_knob_notify, &woken);
    portYIELD_FROM_ISR(woken);
}

static void IRAM_ATTR touch_int_isr(void *arg)
{
    disarm_isr();
}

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
    disarm_isr(); /* armed: this low level woke the chip; it counts as a pulse */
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

/* ---- palm cover (dial_bsp.h) */
static dial_palm_sig_t s_sig; /* op OFF: no detection */
static void (*s_on_palm)(void);
static volatile bool s_palm;
static int64_t s_palm_t0, s_palm_last;
static bool s_palm_fired;
static uint8_t (*volatile s_cap)[DIAL_TOUCH_RAW];
static volatile int s_cap_max, s_cap_n;

void dial_touch_set_palm(const dial_palm_sig_t *sig, void (*on_palm)(void))
{
    portENTER_CRITICAL(&s_mux);
    s_sig = sig && sig->reg < DIAL_TOUCH_RAW ? *sig : (dial_palm_sig_t){0};
    s_on_palm = on_palm;
    if (s_sig.op == DIAL_PALM_OFF) s_palm = false;
    portEXIT_CRITICAL(&s_mux);
}

bool dial_touch_palm(void)
{
    return s_palm;
}

void dial_touch_capture(uint8_t (*buf)[DIAL_TOUCH_RAW], int max)
{
    portENTER_CRITICAL(&s_mux);
    s_cap_n = 0;
    s_cap_max = max;
    s_cap = buf;
    portEXIT_CRITICAL(&s_mux);
}

int dial_touch_capture_stop(void)
{
    portENTER_CRITICAL(&s_mux);
    s_cap = NULL;
    int n = s_cap_n;
    portEXIT_CRITICAL(&s_mux);
    return n;
}

static bool palm_match(const dial_palm_sig_t *g, const uint8_t *d)
{
    uint8_t v = d[g->reg];
    switch (g->op) {
    case DIAL_PALM_GE: return v >= g->val;
    case DIAL_PALM_LE: return v <= g->val;
    case DIAL_PALM_EQ: return v == g->val;
    default: return false;
    }
}

/* the derived bytes (dial_bsp.h): movement and distance from the centre */
static void derive(uint8_t *d, bool down)
{
    static int px = -1, py = -1;
    int x = ((d[3] & 0x0F) << 8) | d[4], y = ((d[5] & 0x0F) << 8) | d[6];
    d[16] = d[17] = 0;
    if (!down) {
        px = py = -1;
        return;
    }
    if (px >= 0) {
        int m = abs(x - px) + abs(y - py);
        d[16] = m > 255 ? 255 : (uint8_t)m;
    }
    px = x;
    py = y;
    int dx = abs(x - DIAL_LCD_W / 2), dy = abs(y - DIAL_LCD_H / 2);
    int r = dx > dy ? dx + dy / 2 : dy + dx / 2; /* about the distance */
    d[17] = r > 255 ? 255 : (uint8_t)r;
}

/* one sample: is a palm on? (touch task) */
static bool palm_step(const uint8_t *d, bool down, int64_t now)
{
    void (*cb)(void) = NULL;
    portENTER_CRITICAL(&s_mux);
    if (s_cap && s_cap_n < s_cap_max) memcpy(s_cap[s_cap_n++], d, DIAL_TOUCH_RAW);
    dial_palm_sig_t g = s_sig;
    portEXIT_CRITICAL(&s_mux);
    bool m = g.op != DIAL_PALM_OFF && palm_match(&g, d);
    if (m && !s_palm) {
        s_palm = true;
        s_palm_t0 = now;
        s_palm_fired = false;
    }
    if (m || down) s_palm_last = now;
    if (s_palm && !s_palm_fired && m && now - s_palm_t0 >= DIAL_PALM_HOLD_MS * 1000LL) {
        s_palm_fired = true;
        cb = s_on_palm;
    }
    /* gone: nothing on the screen for 300 ms (the edge of the hand leaving is no tap) */
    if (s_palm && now - s_palm_last > 300000) s_palm = false;
    if (cb) cb();
    return s_palm;
}

void dial_input_set_rotate180(bool on)
{
    s_rot180 = on;
}

i2c_master_bus_handle_t dial_i2c_bus(void)
{
    return s_bus;
}

void dial_input_set_sleep(bool on)
{
    s_sleep_req = on;
    if (s_touch_task) xTaskNotifyGive(s_touch_task);
}

bool dial_input_armed(void)
{
    return s_armed;
}

/* This arm: the touch INT is a wake source. Not if it rested low when arming
 * (it would wake us at once, forever); then the task retries every second and
 * polls the touch meanwhile, instead of giving the touch up until a reboot. */
static volatile bool s_tp_wake;

static void tp_wake_on(void)
{
    s_tp_wake = true;
    gpio_wakeup_enable(DIAL_PIN_TP_INT, GPIO_INTR_LOW_LEVEL);
    gpio_intr_enable(DIAL_PIN_TP_INT);
}

static void arm(void)
{
    s_was_armed = true;
    s_tp_wake = gpio_get_level(DIAL_PIN_TP_INT);
    if (!s_tp_wake) ESP_LOGW(TAG, "touch INT low when arming: polling the touch until it rises");
    gpio_wakeup_enable(DIAL_PIN_KNOB_CW, GPIO_INTR_LOW_LEVEL);
    gpio_wakeup_enable(DIAL_PIN_KNOB_CCW, GPIO_INTR_LOW_LEVEL);
    if (s_tp_wake) gpio_wakeup_enable(DIAL_PIN_TP_INT, GPIO_INTR_LOW_LEVEL);
    s_armed = true;
    if (s_awake) esp_pm_lock_release(s_awake); /* the ISR takes it back on the first input */
    gpio_intr_enable(DIAL_PIN_KNOB_CW);
    gpio_intr_enable(DIAL_PIN_KNOB_CCW);
    if (s_tp_wake) gpio_intr_enable(DIAL_PIN_TP_INT);
}

/* Armed without the touch INT: one read of the controller. */
static bool touch_polled_down(void)
{
    uint8_t reg = 0x02, n = 0;
    return i2c_master_transmit_receive(s_tp, &reg, 1, &n, 1, 20) == ESP_OK && (n & 0x0F);
}

bool dial_input_touch_wakes(void)
{
    return true; /* hibernation checks the INT level itself, every time */
}

/* Back to edges and polling (the ISR already disabled the level interrupts). */
static void restore(void)
{
    portENTER_CRITICAL(&s_mux);
    bool was = s_armed; /* asked to stop while armed */
    s_armed = false;
    if (was) {
        gpio_ll_intr_disable(&GPIO, DIAL_PIN_KNOB_CW);
        gpio_ll_intr_disable(&GPIO, DIAL_PIN_KNOB_CCW);
        gpio_ll_intr_disable(&GPIO, DIAL_PIN_TP_INT);
    }
    portEXIT_CRITICAL(&s_mux);
    if (was && s_awake) esp_pm_lock_acquire(s_awake);
    s_was_armed = false;
    gpio_wakeup_disable(DIAL_PIN_KNOB_CW);
    gpio_wakeup_disable(DIAL_PIN_KNOB_CCW);
    gpio_wakeup_disable(DIAL_PIN_TP_INT);
    gpio_set_intr_type(DIAL_PIN_KNOB_CW, GPIO_INTR_ANYEDGE);
    gpio_set_intr_type(DIAL_PIN_KNOB_CCW, GPIO_INTR_ANYEDGE);
    gpio_intr_enable(DIAL_PIN_KNOB_CW);
    gpio_intr_enable(DIAL_PIN_KNOB_CCW);
    s_touch_last = esp_timer_get_time(); /* a touch may have woken us: poll a while */
}

static void touch_task(void *arg)
{
    s_touch_task = xTaskGetCurrentTaskHandle();
    for (;;) {
        if (s_armed) {
            /* nothing to poll: a wake input or a request (each second if the touch could not be armed) */
            bool got = ulTaskNotifyTake(pdTRUE, s_tp_wake ? portMAX_DELAY : pdMS_TO_TICKS(1000));
            if (!got && s_armed && !s_tp_wake) {
                if (gpio_get_level(DIAL_PIN_TP_INT)) tp_wake_on();
                else if (touch_polled_down()) {
                    restore(); /* a touch: awake, as if it had woken us */
                    if (s_knob_notify) xTaskNotifyGive(s_knob_notify);
                    continue;
                }
            }
            if (s_armed && s_sleep_req) continue;
        }
        if (s_was_armed) restore();
        int64_t now = esp_timer_get_time();
        if (s_sleep_req && !s_down && now - s_touch_last > QUIET_US && now - s_knob_last > QUIET_US) {
            arm();
            continue;
        }
        vTaskDelay(pdMS_TO_TICKS(s_touch_period_ms));
        uint8_t reg = 0x00, d[DIAL_TOUCH_RAW];
        if (i2c_master_transmit_receive(s_tp, &reg, 1, d, DIAL_TOUCH_REGS, 20) != ESP_OK) continue;
        bool down = d[2] != 0;
        derive(d, down);
        int64_t t = esp_timer_get_time();
        if (down) s_touch_last = t;
        if (palm_step(d, down, t)) down = false; /* a palm is no touch */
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

    /* touch INT: a wake source only (dial_input_set_sleep) */
    gpio_config_t ti = {.pin_bit_mask = 1ULL << DIAL_PIN_TP_INT, .mode = GPIO_MODE_INPUT,
                        .pull_up_en = GPIO_PULLUP_ENABLE, .intr_type = GPIO_INTR_DISABLE};
    gpio_config(&ti);
    gpio_isr_handler_add(DIAL_PIN_TP_INT, touch_int_isr, NULL);
    esp_sleep_enable_gpio_wakeup();
    if (esp_pm_lock_create(ESP_PM_NO_LIGHT_SLEEP, 0, "input", &s_awake) == ESP_OK) esp_pm_lock_acquire(s_awake);

    i2c_device_config_t dc = {.dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = 0x15,
                              .scl_speed_hz = 300000};
    esp_err_t e = i2c_master_bus_add_device(s_bus, &dc, &s_tp);
    if (e != ESP_OK) return e;
    xTaskCreatePinnedToCore(touch_task, "touch", 3072, NULL, 12, NULL, 1);
    ESP_LOGI(TAG, "touch + knob ready");
    return ESP_OK;
}
