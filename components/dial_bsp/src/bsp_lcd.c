/*
 * ST77916 360x360 over QSPI (esp_lcd SPI panel IO, quad mode).
 *
 *   register write : 32-bit command = 0x02 << 24 | reg << 8, params on 1 line
 *   pixel write    : 0x32 << 24 | 0x2C << 8 (RAMWR), pixels on 4 lines
 *
 * Bench (Dial #1): the Waveshare init table + MADCTL 0x00 give correct colours
 * and orientation; a full frame takes 21.6 ms at 40 MHz.
 */
#include <string.h>

#include "dial_bsp.h"
#include "driver/gpio.h"
#include "driver/ledc.h"
#include "driver/spi_master.h"
#include "esp_check.h"
#include "esp_lcd_panel_io.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "st77916_init.h"

static const char *TAG = "bsp_lcd";


/* Largest single transfer: LVGL draw buffers are at most this many rows. */
#define MAX_ROWS 60

static esp_lcd_panel_io_handle_t s_io;
static esp_lcd_panel_io_spi_config_t s_io_cfg;
static int s_pclk_mhz;
static dial_lcd_done_cb_t s_done;
static void *s_ctx;

static bool on_color_done(esp_lcd_panel_io_handle_t io, esp_lcd_panel_io_event_data_t *e, void *ctx)
{
    if (s_done) s_done(s_ctx);
    return false;
}

static esp_err_t wr_reg(uint8_t reg, const uint8_t *data, size_t len)
{
    return esp_lcd_panel_io_tx_param(s_io, (0x02 << 24) | (reg << 8), data, len);
}

void dial_lcd_backlight(uint8_t pct)
{
    if (pct > 100) pct = 100;
    /* Perceptual curve: low settings stay usable at night. 10-bit PWM so the
     * always-on clock (1..20 %) still has fine steps near black. */
    uint32_t duty = (uint32_t)pct * pct * 1023 / 10000;
    if (pct && duty == 0) duty = 1;
    ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, duty);
    ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0);
}

esp_err_t dial_lcd_init(int pclk_mhz, bool rotate180, dial_lcd_done_cb_t done, void *ctx)
{
    s_done = done;
    s_ctx = ctx;
    ledc_timer_config_t t = {.speed_mode = LEDC_LOW_SPEED_MODE, .duty_resolution = LEDC_TIMER_10_BIT,
                             .timer_num = LEDC_TIMER_0, .freq_hz = 20000, .clk_cfg = LEDC_AUTO_CLK};
    ESP_RETURN_ON_ERROR(ledc_timer_config(&t), TAG, "ledc timer");
    ledc_channel_config_t c = {.gpio_num = DIAL_PIN_LCD_BL, .speed_mode = LEDC_LOW_SPEED_MODE,
                               .channel = LEDC_CHANNEL_0, .timer_sel = LEDC_TIMER_0, .duty = 0};
    ESP_RETURN_ON_ERROR(ledc_channel_config(&c), TAG, "ledc channel");

    spi_bus_config_t bus = {
        .data0_io_num = DIAL_PIN_LCD_D0,
        .data1_io_num = DIAL_PIN_LCD_D1,
        .sclk_io_num = DIAL_PIN_LCD_CLK,
        .data2_io_num = DIAL_PIN_LCD_D2,
        .data3_io_num = DIAL_PIN_LCD_D3,
        .max_transfer_sz = DIAL_LCD_W * MAX_ROWS * 2,
    };
    ESP_RETURN_ON_ERROR(spi_bus_initialize(SPI2_HOST, &bus, SPI_DMA_CH_AUTO), TAG, "bus");

    /* The init table always goes out at 40 MHz (the bench value); the pixel
     * clock asked for is applied afterwards. */
    esp_lcd_panel_io_spi_config_t io = {
        .cs_gpio_num = DIAL_PIN_LCD_CS,
        .dc_gpio_num = -1,
        .spi_mode = 0,
        .pclk_hz = 40 * 1000 * 1000,
        .trans_queue_depth = 4,
        .on_color_trans_done = on_color_done,
        .lcd_cmd_bits = 32,
        .lcd_param_bits = 8,
        .flags = {.quad_mode = 1},
    };
    s_io_cfg = io;
    s_pclk_mhz = 40;
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)SPI2_HOST, &io, &s_io),
                        TAG, "io");

    gpio_config_t rst = {.pin_bit_mask = 1ULL << DIAL_PIN_LCD_RST, .mode = GPIO_MODE_OUTPUT};
    gpio_config(&rst);
    gpio_set_level(DIAL_PIN_LCD_RST, 0);
    vTaskDelay(pdMS_TO_TICKS(20));
    gpio_set_level(DIAL_PIN_LCD_RST, 1);
    vTaskDelay(pdMS_TO_TICKS(200));

    for (size_t i = 0; i < sizeof(st77916_init_table) / sizeof(st77916_init_table[0]); i++) {
        const st77916_init_t *e = &st77916_init_table[i];
        ESP_RETURN_ON_ERROR(wr_reg(e->cmd, e->data, e->len), TAG, "init %u", (unsigned)i);
        if (e->delay_ms) vTaskDelay(pdMS_TO_TICKS(e->delay_ms));
    }
    uint8_t madctl = rotate180 ? 0xC0 : 0x00;
    wr_reg(0x36, &madctl, 1);
    uint8_t colmod = 0x55; /* RGB565 */
    wr_reg(0x3A, &colmod, 1);
    if (pclk_mhz != 40) dial_lcd_set_pclk(pclk_mhz);
    ESP_LOGI(TAG, "ST77916 ready, QSPI %d MHz", s_pclk_mhz);
    return ESP_OK;
}

esp_err_t dial_lcd_set_pclk(int mhz)
{
    if (mhz == s_pclk_mhz) return ESP_OK;
    /* The SPI device clock is fixed at creation: re-create the panel IO.
     * Caller guarantees no pixel transfer is in flight. */
    esp_lcd_panel_io_del(s_io);
    s_io_cfg.pclk_hz = mhz * 1000 * 1000;
    esp_err_t e = esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)SPI2_HOST, &s_io_cfg, &s_io);
    if (e != ESP_OK) {
        s_io_cfg.pclk_hz = s_pclk_mhz * 1000 * 1000;
        esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)SPI2_HOST, &s_io_cfg, &s_io);
        return e;
    }
    s_pclk_mhz = mhz;
    ESP_LOGI(TAG, "QSPI now %d MHz", mhz);
    return ESP_OK;
}

int dial_lcd_pclk(void)
{
    return s_pclk_mhz;
}

void dial_lcd_sleep(bool on)
{
    /* Display off + sleep in (the frame memory is kept); back: sleep out, then
       display on. tx_param waits for queued pixel transfers. */
    if (on) {
        wr_reg(0x28, NULL, 0);
        wr_reg(0x10, NULL, 0);
    } else {
        wr_reg(0x11, NULL, 0);
        vTaskDelay(pdMS_TO_TICKS(10));
        wr_reg(0x29, NULL, 0);
    }
}

void dial_lcd_set_rotate180(bool on)
{
    /* tx_param waits for queued pixel transfers, so this is safe between flushes. */
    uint8_t madctl = on ? 0xC0 : 0x00;
    wr_reg(0x36, &madctl, 1);
}

void dial_lcd_draw_rows(int y0, int y1, const void *px)
{
    uint8_t ca[4] = {0, 0, (DIAL_LCD_W - 1) >> 8, (DIAL_LCD_W - 1) & 0xFF};
    uint8_t ra[4] = {y0 >> 8, y0 & 0xFF, (y1 - 1) >> 8, (y1 - 1) & 0xFF};
    wr_reg(0x2A, ca, 4);
    wr_reg(0x2B, ra, 4);
    esp_lcd_panel_io_tx_color(s_io, (0x32 << 24) | (0x2C << 8), px, (size_t)(y1 - y0) * DIAL_LCD_W * 2);
}
