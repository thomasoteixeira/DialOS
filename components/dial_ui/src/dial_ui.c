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
#include <string.h>

#include "dial_bsp.h"
#include "dial_ui.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static const char *TAG = "dial_ui";

#define DIAL_UI_BUF_ROWS 24

static lv_display_t *s_disp;
static SemaphoreHandle_t s_flush_sem;
static volatile dial_knob_cb_t s_knob_cb;
static void (*s_build)(void);
static uint8_t s_bright = 70;
static volatile bool s_fading;
static volatile bool s_frame_ok;
static uint32_t s_fps, s_frame_ms, s_frames_acc, s_ms_acc;
static int64_t s_render_t0, s_perf_t0;

void dial_ui_lock(void)
{
    lv_lock();
}

void dial_ui_unlock(void)
{
    lv_unlock();
}

void dial_ui_set_knob_cb(dial_knob_cb_t cb)
{
    s_knob_cb = cb;
}

void dial_ui_set_brightness(uint8_t pct)
{
    s_bright = pct > 100 ? 100 : pct;
    if (s_frame_ok && !s_fading) dial_lcd_backlight(s_bright);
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
    xSemaphoreGiveFromISR(s_flush_sem, &woken);
    portYIELD_FROM_ISR(woken);
}

static void flush_cb(lv_display_t *d, const lv_area_t *a, uint8_t *px)
{
    dial_lcd_draw_rows(a->y1, a->y2 + 1, px);
}

static void flush_wait_cb(lv_display_t *d)
{
    xSemaphoreTake(s_flush_sem, portMAX_DELAY);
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
}

static void render_ready_cb(lv_event_t *e)
{
    int64_t now = esp_timer_get_time();
    s_frames_acc++;
    s_ms_acc += (uint32_t)((now - s_render_t0) / 1000);
    if (now - s_perf_t0 >= 1000000) {
        s_fps = s_frames_acc;
        s_frame_ms = s_frames_acc ? s_ms_acc / s_frames_acc : 0;
        s_frames_acc = s_ms_acc = 0;
        s_perf_t0 = now;
    }
    if (!s_frame_ok) {
        s_frame_ok = true;
        s_fading = true; /* fade the backlight in from black */
    }
}

/* ------------------------------------------------------------ touch */

static void touch_read_cb(lv_indev_t *in, lv_indev_data_t *data)
{
    uint16_t x, y;
    if (dial_touch_read(&x, &y)) {
        data->point.x = x;
        data->point.y = y;
        data->state = LV_INDEV_STATE_PRESSED;
    } else {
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
    lv_lock();
    if (s_build) s_build();
    lv_unlock();
    uint8_t shown = 0;
    for (;;) {
        int steps = dial_knob_take();
        lv_lock();
        if (steps && s_knob_cb) s_knob_cb(steps);
        uint32_t wait = lv_timer_handler();
        lv_unlock();
        if (s_fading) {
            /* ~250 ms fade-in after the first frame. */
            shown = shown + 4 < s_bright ? shown + 4 : s_bright;
            dial_lcd_backlight(shown);
            if (shown >= s_bright) s_fading = false;
        }
        /* The knob is polled here: never sleep longer than 8 ms. */
        if (wait > 8) wait = 8;
        if (wait < 1) wait = 1;
        vTaskDelay(pdMS_TO_TICKS(wait));
    }
}

esp_err_t dial_ui_start(const dial_ui_cfg_t *cfg, void (*build)(void))
{
    s_build = build;
    s_bright = cfg->brightness ? cfg->brightness : 70;
    s_flush_sem = xSemaphoreCreateBinary();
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
    BaseType_t ok = xTaskCreatePinnedToCore(ui_task, "ui", 8192, NULL, 4, NULL, 1);
    ESP_RETURN_ON_FALSE(ok == pdPASS, ESP_ERR_NO_MEM, TAG, "task");
    ESP_LOGI(TAG, "LVGL %d.%d.%d up, 2 x %u B draw buffers", LVGL_VERSION_MAJOR, LVGL_VERSION_MINOR,
             LVGL_VERSION_PATCH, (unsigned)buf_sz);
    return ESP_OK;
}
