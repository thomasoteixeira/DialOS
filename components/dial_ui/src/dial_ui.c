/*
 * LVGL 9 glue for the Dial.
 *
 *  - Two partial draw buffers (DIAL_UI_BUF_ROWS full-width rows each) in
 *    internal DMA RAM: LVGL renders one while the other goes out over QSPI.
 *  - Rendered directly as byte-swapped RGB565 (no swap pass in flush).
 *  - Areas are widened to full rows with even bounds (ST77916 needs even
 *    row windows), so a flush is one RAMWR with no column math.
 *  - Flush completion is a semaphore given from the SPI DMA ISR: the render
 *    task sleeps instead of spinning while pixels go out.
 */
#include <stdlib.h>
#include <string.h>

#include "dial_bsp.h"
#include "dial_ui.h"
#include "knob_dyn.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static const char *TAG = "dial_ui";

#define DIAL_UI_BUF_ROWS 40

static lv_display_t *s_disp;
static SemaphoreHandle_t s_flush_sem;
static volatile dial_knob_cb_t s_knob_cb;
static volatile int s_knob_div = 1; /* knob pulses per UI step */
static kd_t s_kd;                    /* the knob's flywheel (knob_dyn.c), UI task */
static int s_kd_accel = 2;
static volatile bool s_kd_dirty = true;
static volatile bool s_rot180, s_rot_pending;
static volatile bool s_sleep_want, s_sleep_on;
static volatile int s_mhz_pending; /* 0 = no change asked */
static void (*s_build)(void);
static uint8_t s_bright = 70;
static volatile bool s_fading;
static volatile int s_bl_override = -1; /* -1 = s_bright */
static volatile uint8_t s_bl_cap = 100;  /* low battery limit */
static volatile uint8_t s_bl_target, s_bl_shown;
static volatile int64_t s_last_input_us;
static volatile bool s_gate;
static volatile dial_wake_cb_t s_wake_cb;
static bool s_touch_block, s_touch_gated;
static TaskHandle_t s_ui_task;
static volatile bool s_frame_ok;
static uint32_t s_fps, s_frame_ms, s_frames_acc, s_ms_acc;
static int64_t s_render_t0, s_perf_t0;
/* Transfers complete in order: the ISR stamps the end of the transfer that
 * carried the last area of a frame. */
static volatile uint32_t s_xfer_queued, s_xfer_done, s_xfer_last;
static volatile int64_t s_frame_end_us;
static volatile bool s_frame_end;
/* knob -> pixel: time from the knob edge to the end of the flush that shows it */
static int64_t s_knob_t;        /* 0 = nothing pending */
static int64_t s_knob_render_t; /* knob event seen by the frame being rendered */
#define LAT_N 32
static uint32_t s_lat[LAT_N];
static uint32_t s_lat_n;
/* event -> pixel (e.g. a Home Assistant change): marked by the app that drew it */
static int64_t s_ev_t, s_ev_render_t;
#define ELAT_N 64
static uint32_t s_elat[ELAT_N];
static uint32_t s_elat_n;
static int64_t s_first_frame_us;

/* LVGL runs without an OS layer (LV_OS_NONE): this recursive mutex is the
 * only LVGL lock. The UI task holds it while it runs LVGL. */
static SemaphoreHandle_t s_lv_mutex;

void dial_ui_lock(void)
{
    xSemaphoreTakeRecursive(s_lv_mutex, portMAX_DELAY);
}

void dial_ui_unlock(void)
{
    xSemaphoreGiveRecursive(s_lv_mutex);
}

void dial_ui_set_knob_cb(dial_knob_cb_t cb)
{
    s_knob_cb = cb;
}

void dial_ui_set_knob_accel(int accel)
{
    s_kd_accel = accel;
    s_kd_dirty = true; /* applied by the UI task */
}

void dial_ui_set_knob_mode(int mode)
{
    if (s_kd.mode == (uint8_t)mode) return;
    kd_stop(&s_kd);
    s_kd.mode = (uint8_t)mode;
}

void dial_ui_knob_stop(void)
{
    kd_stop(&s_kd);
}

void dial_ui_set_knob_divisor(int pulses_per_step)
{
    s_knob_div = pulses_per_step < 1 ? 1 : pulses_per_step;
    s_kd_dirty = true;
}

void dial_ui_set_lcd_mhz(int mhz)
{
    s_mhz_pending = mhz; /* applied by the UI task with no transfer in flight */
}

int dial_ui_lcd_mhz(void)
{
    return s_mhz_pending ? s_mhz_pending : dial_lcd_pclk();
}

void dial_ui_set_rotate180(bool on)
{
    s_rot180 = on;
    s_rot_pending = true; /* applied by the UI task between frames */
}

void dial_ui_set_panel_sleep(bool on)
{
    s_sleep_want = on; /* applied by the UI task between frames */
}

bool dial_ui_rotate180(void)
{
    return s_rot180;
}

void dial_ui_set_brightness(uint8_t pct)
{
    s_bright = pct > 100 ? 100 : pct;
    if (s_bl_override < 0) dial_ui_set_backlight_override(-1, false);
}

void dial_ui_set_backlight_override(int pct, bool fade)
{
    s_bl_override = pct > 100 ? 100 : pct;
    s_bl_target = s_bl_override >= 0 ? (uint8_t)s_bl_override : s_bright;
    if (s_bl_target > s_bl_cap) s_bl_target = s_bl_cap;
    if (!s_frame_ok) return; /* the first-frame fade-in will reach the target */
    if (fade) {
        s_fading = true;
        if (s_ui_task) xTaskNotifyGive(s_ui_task);
    } else {
        s_fading = false;
        s_bl_shown = s_bl_target;
        dial_lcd_backlight(s_bl_shown);
    }
}

void dial_ui_set_backlight_cap(uint8_t pct)
{
    if (pct > 100) pct = 100;
    if (pct == s_bl_cap) return;
    s_bl_cap = pct;
    dial_ui_set_backlight_override(s_bl_override, true);
}

uint8_t dial_ui_backlight_shown(void)
{
    return s_bl_shown;
}

int64_t dial_ui_last_input_us(void)
{
    return s_last_input_us;
}

void dial_ui_arm_wake_gate(dial_wake_cb_t cb)
{
    s_wake_cb = cb;
    s_gate = true;
}

void dial_ui_disarm_wake_gate(void)
{
    s_gate = false;
}

/* An input arrived: true = the wake gate took it and the UI must not see it. */
static bool input_seen(dial_wake_ev_t ev, int pulses)
{
    if (!s_gate) {
        s_last_input_us = esp_timer_get_time();
        return false;
    }
    if (s_wake_cb) s_wake_cb(ev, pulses);
    return true;
}

uint8_t dial_ui_brightness(void)
{
    return s_bright;
}

bool dial_ui_frame_ok(void)
{
    return s_frame_ok;
}

void dial_ui_perf(uint32_t *fps, uint32_t *frame_ms)
{
    if (fps) *fps = s_fps;
    if (frame_ms) *frame_ms = s_frame_ms;
}

/* ------------------------------------------------------------ display */

static void lcd_done(void *ctx)
{
    BaseType_t woken = pdFALSE;
    if (++s_xfer_done == s_xfer_last) {
        s_frame_end_us = esp_timer_get_time();
        s_frame_end = true;
    }
    xSemaphoreGiveFromISR(s_flush_sem, &woken);
    portYIELD_FROM_ISR(woken);
}

static void frame_done(int64_t now)
{
    s_frames_acc++;
    s_ms_acc += (uint32_t)((now - s_render_t0) / 1000);
    if (s_knob_render_t) {
        s_lat[s_lat_n++ % LAT_N] = (uint32_t)(now - s_knob_render_t);
        s_knob_render_t = 0;
    }
    if (s_ev_render_t) {
        if (now > s_ev_render_t && now - s_ev_render_t < 10000000) s_elat[s_elat_n++ % ELAT_N] = (uint32_t)(now - s_ev_render_t);
        s_ev_render_t = 0;
    }
    if (!s_first_frame_us) s_first_frame_us = now;
    if (now - s_perf_t0 >= 1000000) {
        s_fps = s_frames_acc;
        s_frame_ms = s_frames_acc ? s_ms_acc / s_frames_acc : 0;
        s_frames_acc = s_ms_acc = 0;
        s_perf_t0 = now;
    }
}

static void flush_cb(lv_display_t *d, const lv_area_t *a, uint8_t *px)
{
    uint32_t q = ++s_xfer_queued;
    if (lv_display_flush_is_last(d)) s_xfer_last = q;
    dial_lcd_draw_rows(a->y1, a->y2 + 1, px);
}

static void flush_wait_cb(lv_display_t *d)
{
    xSemaphoreTake(s_flush_sem, portMAX_DELAY);
}

static int cmp_u32(const void *a, const void *b)
{
    uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return x < y ? -1 : x > y;
}

static bool percentiles(const uint32_t *ring, uint32_t total, uint32_t cap, uint32_t *p50_us, uint32_t *p95_us)
{
    uint32_t n = total < cap ? total : cap;
    if (!n) return false;
    uint32_t v[ELAT_N];
    memcpy(v, ring, n * sizeof(v[0]));
    qsort(v, n, sizeof(v[0]), cmp_u32);
    if (p50_us) *p50_us = v[n / 2];
    if (p95_us) *p95_us = v[(n * 95 + 99) / 100 - 1];
    return true;
}

bool dial_ui_knob_latency(uint32_t *p50_us, uint32_t *p95_us)
{
    return percentiles(s_lat, s_lat_n, LAT_N, p50_us, p95_us);
}

void dial_ui_mark_event(int64_t t_us)
{
    if (t_us > 0 && (!s_ev_t || t_us < s_ev_t)) s_ev_t = t_us;
}

bool dial_ui_event_latency(uint32_t *p50_us, uint32_t *p95_us, uint32_t *count)
{
    if (count) *count = s_elat_n;
    return percentiles(s_elat, s_elat_n, ELAT_N, p50_us, p95_us);
}

int64_t dial_ui_first_frame_us(void)
{
    return s_first_frame_us;
}

static void rounder_cb(lv_event_t *e)
{
    lv_area_t *a = lv_event_get_param(e);
    a->x1 = 0;
    a->x2 = DIAL_LCD_W - 1;
    a->y1 &= ~1;
    a->y2 |= 1;
}

static void render_start_cb(lv_event_t *e)
{
    s_render_t0 = esp_timer_get_time();
    if (s_knob_t) {
        s_knob_render_t = s_knob_t;
        s_knob_t = 0;
    }
    if (s_ev_t) {
        s_ev_render_t = s_ev_t;
        s_ev_t = 0;
    }
}

static void render_ready_cb(lv_event_t *e)
{
    if (!s_frame_ok) {
        s_frame_ok = true;
        s_fading = true; /* fade the backlight in from black */
    }
}

/* ------------------------------------------------------------ touch */

static void touch_read_cb(lv_indev_t *in, lv_indev_data_t *data)
{
    static bool pressed;
    uint16_t x, y;
    if (dial_touch_read(&x, &y)) {
        if (kd_busy(&s_kd)) kd_stop(&s_kd); /* a finger stops the coast */
        /* A touch that wakes the screen is ignored until the finger lifts. */
        if (s_gate || s_touch_gated) {
            if (!s_touch_gated) {
                s_touch_gated = true;
                input_seen(DIAL_WAKE_TOUCH_DOWN, 0);
            }
            s_touch_block = true;
        } else if (!s_touch_block) {
            input_seen(DIAL_WAKE_TOUCH_DOWN, 0);
        }
        data->point.x = x;
        data->point.y = y;
        data->state = s_touch_block ? LV_INDEV_STATE_RELEASED : LV_INDEV_STATE_PRESSED;
        pressed = data->state == LV_INDEV_STATE_PRESSED;
    } else {
        /* the press turned out to be a palm: it never happened (no click on lifting) */
        if (pressed && dial_touch_palm()) lv_indev_reset(in, NULL);
        pressed = false;
        if (s_touch_gated) {
            s_touch_gated = false;
            input_seen(DIAL_WAKE_TOUCH_UP, 0);
        }
        s_touch_block = false;
        data->state = LV_INDEV_STATE_RELEASED;
    }
}

/* ------------------------------------------------------------ task */

static uint32_t tick_cb(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

static void ui_task(void *arg)
{
    s_ui_task = xTaskGetCurrentTaskHandle();
    dial_knob_set_notify(xTaskGetCurrentTaskHandle());
    dial_ui_lock();
    if (s_build) s_build();
    dial_ui_unlock();
    for (;;) {
        /* Pulses -> the flywheel (knob_dyn.c): Sensibilidade sets pulses per
         * item, Aceleração how much a fast turn speeds up and coasts. */
        int pulses = dial_knob_take();
        int64_t now_us = esp_timer_get_time();
        if (s_kd_dirty) {
            s_kd_dirty = false;
            uint8_t mode = s_kd.mode;
            kd_init(&s_kd, s_kd_accel, s_knob_div);
            s_kd.mode = mode;
        }
        if (pulses) {
            dial_ui_lock();
            bool woke = input_seen(DIAL_WAKE_KNOB, pulses);
            dial_ui_unlock();
            if (woke) pulses = 0, kd_stop(&s_kd);
        }
        if (pulses) kd_input(&s_kd, pulses, now_us);
        int steps = kd_take(&s_kd, now_us);
        dial_ui_lock();
        if (s_mhz_pending) {
            int mhz = s_mhz_pending;
            /* The last frame's transfers may still be going out. */
            for (int i = 0; i < 100 && s_xfer_done != s_xfer_queued; i++) vTaskDelay(1);
            if (mhz != dial_lcd_pclk()) {
                dial_lcd_set_pclk(mhz);
                lv_obj_invalidate(lv_screen_active());
                lv_obj_invalidate(lv_layer_top());
            }
            s_mhz_pending = 0;
        }
        if (s_sleep_want != s_sleep_on) {
            for (int i = 0; i < 100 && s_xfer_done != s_xfer_queued; i++) vTaskDelay(1);
            s_sleep_on = s_sleep_want;
            dial_lcd_sleep(s_sleep_on);
        }
        if (s_rot_pending) {
            s_rot_pending = false;
            dial_lcd_set_rotate180(s_rot180);
            dial_input_set_rotate180(s_rot180);
            lv_obj_invalidate(lv_screen_active());
            lv_obj_invalidate(lv_layer_top());
        }
        if (steps && s_knob_cb) {
            if (!s_knob_t) s_knob_t = dial_knob_last_us();
            /* one item at a time: every item crossed gets its own tick */
            for (int i = 0; i < abs(steps); i++) s_knob_cb(steps > 0 ? 1 : -1);
            /* Draw now instead of waiting for the next refresh period. */
            lv_refr_now(s_disp);
        }
        uint32_t wait = lv_timer_handler();
        dial_ui_unlock();
        if (s_frame_end) {
            s_frame_end = false;
            frame_done(s_frame_end_us);
        }
        if (s_fading) {
            /* Fades: in after the first frame (~250 ms), down to dim / clock / off. */
            uint8_t t = s_bl_target, v = s_bl_shown;
            v = v < t ? (v + 4 < t ? v + 4 : t) : (v > t + 2 ? v - 2 : t);
            s_bl_shown = v;
            dial_lcd_backlight(v);
            if (v == t) s_fading = false;
        }
        /* Sleep until LVGL needs us or the knob ISR wakes us. */
        /* inputs armed as wake sources (light sleep, screen off): nothing to
         * poll, the knob/touch ISR wakes this task; LVGL timers may run late */
        uint32_t cap = dial_input_armed() ? 1000 : 50;
        if (wait > cap || dial_input_armed()) wait = cap;
        if (s_fading && wait > 10) wait = 10;
        if (kd_busy(&s_kd) && wait > 16) wait = 16; /* the coast moves at frame rate */
        if (wait < 1) wait = 1;
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(wait));
    }
}

esp_err_t dial_ui_start(const dial_ui_cfg_t *cfg, void (*build)(void))
{
    s_build = build;
    s_bright = cfg->brightness ? cfg->brightness : 70;
    s_bl_target = s_bright;
    s_last_input_us = esp_timer_get_time();
    s_rot180 = cfg->rotate180;
    s_knob_div = cfg->knob_divisor ? cfg->knob_divisor : 1;
    s_flush_sem = xSemaphoreCreateBinary();
    s_lv_mutex = xSemaphoreCreateRecursiveMutex();
    ESP_RETURN_ON_FALSE(s_flush_sem, ESP_ERR_NO_MEM, TAG, "sem");
    ESP_RETURN_ON_ERROR(dial_lcd_init(cfg->lcd_pclk_mhz ? cfg->lcd_pclk_mhz : 40, cfg->rotate180,
                                      lcd_done, NULL), TAG, "lcd");
    ESP_RETURN_ON_ERROR(dial_input_init(cfg->rotate180), TAG, "input");
    if (dial_haptic_init() != ESP_OK) ESP_LOGW(TAG, "no haptics");

    lv_init();
    lv_tick_set_cb(tick_cb);

    size_t buf_sz = DIAL_LCD_W * DIAL_UI_BUF_ROWS * 2;
    void *b1 = heap_caps_malloc(buf_sz, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    void *b2 = heap_caps_malloc(buf_sz, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    ESP_RETURN_ON_FALSE(b1 && b2, ESP_ERR_NO_MEM, TAG, "draw buffers");

    s_disp = lv_display_create(DIAL_LCD_W, DIAL_LCD_H);
    lv_display_set_color_format(s_disp, LV_COLOR_FORMAT_RGB565_SWAPPED);
    lv_display_set_buffers(s_disp, b1, b2, buf_sz, LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_flush_cb(s_disp, flush_cb);
    lv_display_set_flush_wait_cb(s_disp, flush_wait_cb);
    lv_display_add_event_cb(s_disp, rounder_cb, LV_EVENT_INVALIDATE_AREA, NULL);
    lv_display_add_event_cb(s_disp, render_start_cb, LV_EVENT_RENDER_START, NULL);
    lv_display_add_event_cb(s_disp, render_ready_cb, LV_EVENT_RENDER_READY, NULL);

    lv_theme_t *th = lv_theme_default_init(s_disp, DIAL_COLOR_ACCENT, DIAL_COLOR_OK, true, &dial_font_20);
    lv_display_set_theme(s_disp, th);

    lv_indev_t *touch = lv_indev_create();
    lv_indev_set_type(touch, LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(touch, touch_read_cb);
    lv_indev_set_display(touch, s_disp);

    s_perf_t0 = esp_timer_get_time();
    /* Core 1 (Wi-Fi lives on core 0), above the app's other tasks, so a knob
     * step is drawn without waiting on other work. */
    BaseType_t ok = xTaskCreatePinnedToCore(ui_task, "ui", 10240, NULL, 8, NULL, 1);
    ESP_RETURN_ON_FALSE(ok == pdPASS, ESP_ERR_NO_MEM, TAG, "task");
    ESP_LOGI(TAG, "LVGL %d.%d.%d up, 2 x %u B draw buffers", LVGL_VERSION_MAJOR, LVGL_VERSION_MINOR,
             LVGL_VERSION_PATCH, (unsigned)buf_sz);
    return ESP_OK;
}
