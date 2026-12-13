/*
 * ST77916 360x360 over QSPI, driven through esp_lcd's SPI panel IO.
 *
 * QSPI command framing used by this controller family:
 *   register write : 32-bit "command" = 0x02 << 24 | reg << 8, params on 1 line
 *   pixel write    : 0x32 << 24 | 0x2C << 8 (RAMWR), pixels on 4 lines
 *
 * The panel keeps its own frame memory, so the host only sends what changed.
 * The PSRAM framebuffer cannot feed the SPI DMA at 80 MHz (measured elsewhere:
 * PSRAM ~32 MB/s < bus 40 MB/s, stripes appear), so rows are staged through
 * two internal-RAM DMA buffers (ping-pong).
 */
#include "esp_check.h"
#include <string.h>

#include "diag.h"
#include "driver/gpio.h"
#include "driver/ledc.h"
#include "driver/spi_master.h"
#include "esp_heap_caps.h"
#include "esp_lcd_panel_io.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "st77916_init.h"

static const char *TAG = "lcd";

#define BAND_ROWS 30
#define BAND_BYTES (LCD_W * BAND_ROWS * 2)

static esp_lcd_panel_io_handle_t s_io;
static uint16_t *s_fb;
static uint8_t *s_band[2];
static SemaphoreHandle_t s_band_free;

static bool on_color_done(esp_lcd_panel_io_handle_t io, esp_lcd_panel_io_event_data_t *e,
                          void *ctx)
{
    BaseType_t woken = pdFALSE;
    xSemaphoreGiveFromISR(s_band_free, &woken);
    return woken == pdTRUE;
}

static esp_err_t wr_reg(uint8_t reg, const uint8_t *data, size_t len)
{
    return esp_lcd_panel_io_tx_param(s_io, (0x02 << 24) | (reg << 8), data, len);
}

static void set_window(int x0, int y0, int x1, int y1)
{
    uint8_t c[4] = {x0 >> 8, x0 & 0xFF, (x1 - 1) >> 8, (x1 - 1) & 0xFF};
    uint8_t r[4] = {y0 >> 8, y0 & 0xFF, (y1 - 1) >> 8, (y1 - 1) & 0xFF};
    wr_reg(0x2A, c, 4);
    wr_reg(0x2B, r, 4);
}

void lcd_backlight(uint8_t pct)
{
    ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, pct > 100 ? 255 : pct * 255 / 100);
    ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0);
}

esp_err_t lcd_init(void)
{
    /* Backlight PWM first, off, so the init garbage is never visible. */
    ledc_timer_config_t t = {.speed_mode = LEDC_LOW_SPEED_MODE, .duty_resolution = LEDC_TIMER_8_BIT,
                             .timer_num = LEDC_TIMER_0, .freq_hz = 20000, .clk_cfg = LEDC_AUTO_CLK};
    ESP_ERROR_CHECK(ledc_timer_config(&t));
    ledc_channel_config_t c = {.gpio_num = PIN_LCD_BL, .speed_mode = LEDC_LOW_SPEED_MODE,
                               .channel = LEDC_CHANNEL_0, .timer_sel = LEDC_TIMER_0, .duty = 0};
    ESP_ERROR_CHECK(ledc_channel_config(&c));

    spi_bus_config_t bus = {
        .data0_io_num = PIN_LCD_D0,
        .data1_io_num = PIN_LCD_D1,
        .sclk_io_num = PIN_LCD_CLK,
        .data2_io_num = PIN_LCD_D2,
        .data3_io_num = PIN_LCD_D3,
        .max_transfer_sz = BAND_BYTES,
    };
    ESP_RETURN_ON_ERROR(spi_bus_initialize(SPI2_HOST, &bus, SPI_DMA_CH_AUTO), TAG, "bus");

    esp_lcd_panel_io_spi_config_t io = {
        .cs_gpio_num = PIN_LCD_CS,
        .dc_gpio_num = -1,
        .spi_mode = 0,
        .pclk_hz = CONFIG_DIAG_LCD_PCLK_MHZ * 1000 * 1000,
        .trans_queue_depth = 4,
        .on_color_trans_done = on_color_done,
        .lcd_cmd_bits = 32,
        .lcd_param_bits = 8,
        .flags = {.quad_mode = 1},
    };
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)SPI2_HOST, &io, &s_io),
                        TAG, "io");

    /* Generous reset timing: the minimum from the datasheet was unreliable on this board. */
    gpio_config_t rst = {.pin_bit_mask = 1ULL << PIN_LCD_RST, .mode = GPIO_MODE_OUTPUT};
    gpio_config(&rst);
    gpio_set_level(PIN_LCD_RST, 0);
    vTaskDelay(pdMS_TO_TICKS(20));
    gpio_set_level(PIN_LCD_RST, 1);
    vTaskDelay(pdMS_TO_TICKS(200));

    for (size_t i = 0; i < sizeof(st77916_init_table) / sizeof(st77916_init_table[0]); i++) {
        const st77916_init_t *e = &st77916_init_table[i];
        ESP_RETURN_ON_ERROR(wr_reg(e->cmd, e->data, e->len), TAG, "init %u", (unsigned)i);
        if (e->delay_ms) {
            vTaskDelay(pdMS_TO_TICKS(e->delay_ms));
        }
    }
    /* MADCTL: 0x00 = Waveshare demo orientation, 0xC0 = rotated 180 degrees. */
    uint8_t madctl = DIAG_ROT180 ? 0xC0 : 0x00;
    wr_reg(0x36, &madctl, 1);
    uint8_t colmod = 0x55; /* RGB565 */
    wr_reg(0x3A, &colmod, 1);

    s_fb = heap_caps_calloc(LCD_W * LCD_H, 2, MALLOC_CAP_SPIRAM);
    for (int i = 0; i < 2; i++) {
        s_band[i] = heap_caps_malloc(BAND_BYTES, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    }
    if (!s_fb || !s_band[0] || !s_band[1]) {
        ESP_LOGE(TAG, "out of memory for framebuffer/bands");
        return ESP_ERR_NO_MEM;
    }
    s_band_free = xSemaphoreCreateCounting(2, 2);
    ESP_LOGI(TAG, "ST77916 ready, QSPI %d MHz, rotate180=%d", CONFIG_DIAG_LCD_PCLK_MHZ,
             DIAG_ROT180);
    return ESP_OK;
}

uint16_t *lcd_fb(void)
{
    return s_fb;
}

void lcd_present_rows(int y0, int y1)
{
    if (y0 < 0) y0 = 0;
    if (y1 > LCD_H) y1 = LCD_H;
    /* The controller wants even-aligned windows. */
    y0 &= ~1;
    y1 = (y1 + 1) & ~1;
    if (y1 > LCD_H) y1 = LCD_H;
    if (y0 >= y1) return;

    set_window(0, y0, LCD_W, y1);
    int k = 0;
    bool first = true;
    for (int y = y0; y < y1; y += BAND_ROWS) {
        int rows = (y1 - y) < BAND_ROWS ? (y1 - y) : BAND_ROWS;
        xSemaphoreTake(s_band_free, portMAX_DELAY);
        memcpy(s_band[k], &s_fb[y * LCD_W], rows * LCD_W * 2);
        /* RAMWR starts at the window origin, RAMWRC (0x3C) continues. */
        uint32_t cmd = (0x32 << 24) | ((first ? 0x2C : 0x3C) << 8);
        esp_lcd_panel_io_tx_color(s_io, cmd, s_band[k], rows * LCD_W * 2);
        first = false;
        k ^= 1;
    }
    /* Wait for both bands to come back, so the caller may draw again safely. */
    xSemaphoreTake(s_band_free, portMAX_DELAY);
    xSemaphoreTake(s_band_free, portMAX_DELAY);
    xSemaphoreGive(s_band_free);
    xSemaphoreGive(s_band_free);
}

void lcd_present(void)
{
    lcd_present_rows(0, LCD_H);
}

float lcd_benchmark(int frames)
{
    static const uint16_t colors[] = {RGB(255, 0, 0), RGB(0, 255, 0), RGB(0, 0, 255),
                                      RGB(255, 255, 255)};
    int64_t t0 = esp_timer_get_time();
    for (int i = 0; i < frames; i++) {
        gfx_clear(colors[i & 3]);
        lcd_present();
    }
    float ms = (esp_timer_get_time() - t0) / 1000.0f / frames;
    return ms;
}
