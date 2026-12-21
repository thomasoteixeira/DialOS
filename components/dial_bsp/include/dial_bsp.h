/*
 * Board support for the Waveshare ESP32-S3-Knob-Touch-LCD-1.8 ("Dial"), ESP32-S3 side.
 *
 * Every pin and behaviour here was confirmed on the bench with the Phase 0
 * diagnostics (docs/01-hardware.md, "Resultados da bancada").
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "driver/i2c_master.h"
#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ----------------------------------------------------------------- pins */
#define DIAL_PIN_LCD_CS 14
#define DIAL_PIN_LCD_CLK 13
#define DIAL_PIN_LCD_D0 15
#define DIAL_PIN_LCD_D1 16
#define DIAL_PIN_LCD_D2 17
#define DIAL_PIN_LCD_D3 18
#define DIAL_PIN_LCD_RST 21
#define DIAL_PIN_LCD_BL 47
#define DIAL_PIN_I2C_SDA 11
#define DIAL_PIN_I2C_SCL 12
#define DIAL_PIN_TP_RST 10
#define DIAL_PIN_TP_INT 9 /* pulses low on a touch: only used to wake from light sleep */
#define DIAL_PIN_KNOB_CW 8
#define DIAL_PIN_KNOB_CCW 7
#define DIAL_PIN_BATT_ADC 1
#define DIAL_PIN_SD_CLK 4
#define DIAL_PIN_SD_CMD 3
#define DIAL_PIN_SD_D0 5
#define DIAL_PIN_SD_D1 6
#define DIAL_PIN_SD_D2 42
#define DIAL_PIN_SD_D3 2
/* UART to DialCore (classic ESP32): confirmed TX=38 / RX=48 at 921600 baud.
 * HAPTIC_EN is tied to 3V3 on this board, so GPIO38 is free for the UART. */
#define DIAL_PIN_LINK_TX 38
#define DIAL_PIN_LINK_RX 48
#define DIAL_LINK_BAUD 921600

#define DIAL_LCD_W 360
#define DIAL_LCD_H 360

/* ----------------------------------------------------------------- display */
/* Called from ISR context when the last queued pixel transfer is done. */
typedef void (*dial_lcd_done_cb_t)(void *ctx);

esp_err_t dial_lcd_init(int pclk_mhz, bool rotate180, dial_lcd_done_cb_t done, void *ctx);
void dial_lcd_backlight(uint8_t pct);
void dial_lcd_set_rotate180(bool on);
/* Panel sleep (screen off): a few mA less. No transfer may be in flight. */
void dial_lcd_sleep(bool on);
/* QSPI pixel clock (40 = bench value, 80 = twice the frame rate if the panel
 * takes it). No transfer may be in flight: dial_ui calls it between frames. */
esp_err_t dial_lcd_set_pclk(int mhz);
int dial_lcd_pclk(void);
/* Queues full-width rows [y0, y1) from `px` (RGB565, byte-swapped, internal DMA
 * memory). y0 must be even and y1 - y0 even. Returns immediately; `done` fires
 * when the transfer is finished and `px` may be reused. */
void dial_lcd_draw_rows(int y0, int y1, const void *px);

/* ----------------------------------------------------------------- input */
esp_err_t dial_input_init(bool rotate180);
void dial_input_set_rotate180(bool on);
i2c_master_bus_handle_t dial_i2c_bus(void);
/* Latest touch sample (polled at 100 Hz). */
bool dial_touch_read(uint16_t *x, uint16_t *y);
/* Palm cover: the CST816D reports one point only, so a palm is recognised by a
 * signature of its raw registers (0x00..0x0F), learnt on the Dial (Ajustes).
 * A sample matching it hides the touch at once (dial_touch_read says up) until
 * the hand is gone; held DIAL_PALM_HOLD_MS, the callback runs (touch task). */
/* 16 chip registers, then two derived bytes: [16] movement since the last
 * sample (|dx|+|dy|, a palm wobbles), [17] distance from the centre; 0 when up */
#define DIAL_TOUCH_RAW 18
#define DIAL_TOUCH_REGS 16
#define DIAL_PALM_HOLD_MS 500
enum { DIAL_PALM_OFF, DIAL_PALM_GE, DIAL_PALM_LE, DIAL_PALM_EQ };
typedef struct {
    uint8_t reg, op, val; /* d[reg] >= / <= / == val */
} dial_palm_sig_t;
void dial_touch_set_palm(const dial_palm_sig_t *sig, void (*on_palm)(void));
bool dial_touch_palm(void); /* a palm is on the screen now */
/* Calibration: every sample (raw registers) goes into buf until it is full. */
void dial_touch_capture(uint8_t (*buf)[DIAL_TOUCH_RAW], int max);
int dial_touch_capture_stop(void); /* samples taken */
/* Touch polling period, 10 ms (default) .. 200 ms; slower with the screen off. */
void dial_touch_set_period(int ms);
/* Light sleep with the screen off (energy.c): once the knob and the touch have
 * been quiet for 3 s, they turn into wake sources (low level on the knob lines
 * and the touch INT) and the touch stops being polled. The first pulse or touch
 * wakes the chip, counts as usual and the inputs go back to normal (edges,
 * polling) until quiet again. Off: always normal. Needs light sleep allowed in
 * esp_pm_configure; without it this only stops the polling while quiet. */
void dial_input_set_sleep(bool on);
/* The inputs are waiting as wake sources right now (nothing to poll). */
bool dial_input_armed(void);
/* The touch INT works as a wake source (it rests high). */
bool dial_input_touch_wakes(void);
/* Knob steps since the previous call (+ clockwise). */
int dial_knob_take(void);
/* Timestamp (esp_timer us) of the most recent knob step. */
int64_t dial_knob_last_us(void);
/* Wake `task` (task notification) on every counted knob pulse. */
void dial_knob_set_notify(TaskHandle_t task);

/* ----------------------------------------------------------------- haptics */
esp_err_t dial_haptic_init(void); /* LRA mode, auto-calibration in background */
void dial_haptic_play(uint8_t effect);
enum {
    DIAL_HAPTIC_CLICK = 1,       /* strong click */
    DIAL_HAPTIC_TICK = 24,       /* sharp tick: knob detent */
    DIAL_HAPTIC_TICK_80 = 25,    /* sharp tick, 80 % */
    DIAL_HAPTIC_TICK_60 = 26,    /* sharp tick, 60 % */
    DIAL_HAPTIC_BUMP_LOW = 9,    /* soft bump, 30 % */
    DIAL_HAPTIC_SOFT = 10,       /* double click */
    DIAL_HAPTIC_BUZZ = 47,       /* buzz: error */
};

/* ----------------------------------------------------------------- power */
esp_err_t dial_power_init(void);
/* mV on the "5V" rail. On battery this is VBAT; on USB the battery is hidden. */
int dial_power_rail_mv(void);
bool dial_power_on_usb(void);
/* Rough Li-ion state of charge from the rail voltage, -1 on USB. */
int dial_power_battery_pct(void);

/* ----------------------------------------------------------------- microSD */
#define DIAL_SD_MOUNT "/sdcard"
esp_err_t dial_sd_mount(void);
bool dial_sd_mounted(void);
uint32_t dial_sd_size_mb(void);

#ifdef __cplusplus
}
#endif
