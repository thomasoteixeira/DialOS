/*
 * DialOS Hardware Diagnostics v0.1 — shared declarations.
 *
 * Board: Waveshare ESP32-S3-Knob-Touch-LCD-1.8. Every pin below is annotated
 * with where it comes from; see docs/01-hardware.md for the evidence and the
 * conflicts this firmware is designed to settle on the bench.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "sdkconfig.h"

/* ------------------------------------------------------------ pins (ESP32-S3) */
/* Display, ST77916 over QSPI — schematic + Waveshare demo + independent measurement */
#define PIN_LCD_CS 14
#define PIN_LCD_CLK 13
#define PIN_LCD_D0 15
#define PIN_LCD_D1 16
#define PIN_LCD_D2 17
#define PIN_LCD_D3 18
#define PIN_LCD_RST 21
#define PIN_LCD_BL 47
/* I2C: CST816D touch (0x15) + DRV2605L haptics (0x5A) */
#define PIN_I2C_SDA 11
#define PIN_I2C_SCL 12
#define PIN_TP_INT 9
#define PIN_TP_RST 10
#define I2C_ADDR_TOUCH 0x15
#define I2C_ADDR_HAPTIC 0x5A
/* Haptic enable: schematic ties HAPTIC_EN to 3V3, measurement says GPIO38. */
#define PIN_HAPTIC_EN 38
/* Knob: one active-low pulse line per direction (not quadrature). GPIO8 = CW. */
#define PIN_KNOB_CW 8
#define PIN_KNOB_CCW 7
/* microSD, SDMMC 4-bit */
#define PIN_SD_CLK 4
#define PIN_SD_CMD 3
#define PIN_SD_D0 5
#define PIN_SD_D1 6
#define PIN_SD_D2 42
#define PIN_SD_D3 2
/* Battery: BATT_ADC = "5V" rail / 2 (R62/R63 10k/10k). On battery the rail is VBAT. */
#define PIN_BATT_ADC 1
/* Internal UART to the classic ESP32: decided at run time, see link.c */

#ifdef CONFIG_DIAG_ROTATE_180
#define DIAG_ROT180 1
#else
#define DIAG_ROT180 0
#endif

#define LCD_W 360
#define LCD_H 360

/* ------------------------------------------------------------ test results */
typedef enum { T_PENDING = 0, T_RUNNING, T_PASS, T_WARN, T_FAIL, T_SKIP } tstate_t;

typedef enum {
    TEST_SYSTEM,
    TEST_DISPLAY,
    TEST_TOUCH,
    TEST_KNOB,
    TEST_HAPTIC,
    TEST_BATTERY,
    TEST_SD,
    TEST_LINK,
    TEST_USB,
    TEST_WIFI,
    TEST_COUNT
} test_id_t;

void results_set(test_id_t id, tstate_t st, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
tstate_t results_state(test_id_t id);
const char *results_text(test_id_t id);
const char *results_name(test_id_t id);
/* Appends a line to the report kept in RAM (and to the log). */
void report_line(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
/* Writes the report to /sdcard/dialos-diag/report-NNN.txt. Returns path or NULL. */
const char *report_save(void);

/* ------------------------------------------------------------ display (lcd.c, gfx.c) */
esp_err_t lcd_init(void);
void lcd_backlight(uint8_t pct);
/* Framebuffer in PSRAM, RGB565 already byte-swapped for the panel. */
uint16_t *lcd_fb(void);
/* Sends rows [y0, y1) of the framebuffer; blocks until queued transfers are done. */
void lcd_present_rows(int y0, int y1);
void lcd_present(void);
/* Benchmark: full-screen fills; returns average ms per frame. */
float lcd_benchmark(int frames);

#define RGB(r, g, b) ((uint16_t)((((r) & 0xF8) << 8) | (((g) & 0xFC) << 3) | ((b) >> 3)))
void gfx_clear(uint16_t color);
void gfx_fill_rect(int x, int y, int w, int h, uint16_t color);
void gfx_text(int x, int y, const char *s, uint16_t fg, uint16_t bg, int scale);
void gfx_text_center(int y, const char *s, uint16_t fg, uint16_t bg, int scale);
int gfx_text_width(const char *s, int scale);
void gfx_dot(int cx, int cy, int r, uint16_t color);
void gfx_ring(int cx, int cy, int r_in, int r_out, uint16_t color);

#define C_BG RGB(8, 10, 14)
#define C_FG RGB(230, 232, 236)
#define C_DIM RGB(120, 126, 136)
#define C_ACCENT RGB(64, 160, 255)
#define C_PASS RGB(60, 200, 110)
#define C_WARN RGB(240, 180, 40)
#define C_FAIL RGB(240, 70, 60)

/* ------------------------------------------------------------ input (input.c) */
esp_err_t input_init(void);
typedef struct {
    bool touched;
    uint16_t x, y;      /* viewer frame */
    uint8_t gesture;    /* last CST816 gesture code, 0 = none */
    uint32_t touch_count;
    uint32_t tap_count; /* taps detected by the firmware (press+release < 400 ms, small move) */
} touch_state_t;
void touch_get(touch_state_t *out);
bool touch_take_tap(uint16_t *x, uint16_t *y);
bool touch_take_swipe(int *dir); /* -1 left, +1 right */

typedef struct {
    int32_t position;     /* CW - CCW pulses */
    uint32_t cw, ccw;
    int64_t last_edge_us; /* esp_timer time of the most recent edge */
} knob_state_t;
void knob_get(knob_state_t *out);
/* Records "edge -> frame on glass" latency for the most recent edge. */
void knob_latency_sample(int64_t presented_us);
void knob_latency_stats(uint32_t *p50_us, uint32_t *p95_us, uint32_t *n);

/* ------------------------------------------------------------ haptics (haptic.c) */
esp_err_t haptic_init(bool drive_enable_pin);
void haptic_play(uint8_t effect);
uint8_t haptic_diag_status(void);

/* ------------------------------------------------------------ others */
esp_err_t battery_init(void);
int battery_rail_mv(void);          /* mV of the "5V" rail, -1 on error */
void sd_run_test(void);             /* mount + benchmark, fills TEST_SD */
bool sd_mounted(void);
void link_start(void);              /* probe pins, run DialLink to DialCore, fills TEST_LINK */
int link_pin_tx(void);              /* -1 until decided */
void link_action_tone(void);
void link_action_ping(void);
void link_status_lines(char lines[][40], int max);
void usbc6_start(void);             /* USB host + CDC + DialLink to the C6 (opt-in) */
void usbc6_action(void);
void usbc6_status_lines(char lines[][40], int max);
void wifi_scan_run(void);
void wifi_status_lines(char lines[][40], int max);
void system_status_lines(char lines[][40], int max);
void system_test(void);
void ui_start(void);
const char *diag_report_text(size_t *len);
