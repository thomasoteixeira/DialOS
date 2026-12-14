/* Exit measurements (see metrics.h). */
#include "metrics.h"

#include "esp_attr.h" /* EXT_RAM_BSS_ATTR: big tables in PSRAM, internal RAM is for TLS */
#include <string.h>

#include "dial_ui.h"
#include "esp_heap_caps.h"
#include "esp_rtc_time.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define WARMUP_MIN 30

static metrics_sample_t *s_ring;
static int s_n, s_head;
static uint32_t s_boot_ms;
static bool s_boot_power;

static void sample(void)
{
    metrics_sample_t m = {
        .t_min = (uint32_t)(esp_timer_get_time() / 60000000),
        .internal = heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
        .psram = heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
        .largest = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
    };
    s_ring[s_head] = m;
    s_head = (s_head + 1) % METRICS_SAMPLES;
    if (s_n < METRICS_SAMPLES) s_n++;
}

static void task(void *arg)
{
    /* Boot: the RTC timer runs from power on (bootloader included); after a
     * software reset (OTA, reboot) it keeps counting, so use the app clock then. */
    while (!dial_ui_first_frame_us()) vTaskDelay(pdMS_TO_TICKS(50));
    int64_t ff = dial_ui_first_frame_us();
    s_boot_power = esp_reset_reason() == ESP_RST_POWERON;
    if (s_boot_power) s_boot_ms = (uint32_t)((esp_rtc_get_time_us() - (esp_timer_get_time() - ff)) / 1000);
    else s_boot_ms = (uint32_t)(ff / 1000);
    vTaskDelay(pdMS_TO_TICKS(60000));
    for (;;) {
        sample();
        vTaskDelay(pdMS_TO_TICKS(5 * 60000));
    }
}

void metrics_start(void)
{
    s_ring = heap_caps_calloc(METRICS_SAMPLES, sizeof(metrics_sample_t), MALLOC_CAP_SPIRAM);
    if (s_ring) xTaskCreate(task, "metrics", 2560, NULL, 1, NULL);
}

int metrics_samples(metrics_sample_t *out, int max)
{
    int n = s_n < max ? s_n : max;
    int start = (s_head - s_n + METRICS_SAMPLES) % METRICS_SAMPLES;
    for (int i = 0; i < n; i++) out[i] = s_ring[(start + s_n - n + i) % METRICS_SAMPLES];
    return n;
}

/* Least-squares slope of y over t (minutes), in units per hour. */
static float slope(const metrics_sample_t *v, int n, bool psram, float *hours)
{
    double st = 0, sy = 0, stt = 0, sty = 0;
    int k = 0;
    uint32_t t0 = 0, t1 = 0;
    for (int i = 0; i < n; i++) {
        if (v[i].t_min < WARMUP_MIN) continue;
        double t = v[i].t_min, y = psram ? v[i].psram : v[i].internal;
        if (!k) t0 = v[i].t_min;
        t1 = v[i].t_min;
        st += t, sy += y, stt += t * t, sty += t * y;
        k++;
    }
    *hours = k ? (t1 - t0) / 60.0f : 0;
    double d = k * stt - st * st;
    if (k < 3 || d <= 0) return 0;
    return (float)((k * sty - st * sy) / d * 60.0);
}

void metrics_get(metrics_t *out)
{
    memset(out, 0, sizeof(*out));
    out->boot_ms = s_boot_ms;
    out->boot_from_power = s_boot_power;
    out->internal_min = heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL);
    if (!s_ring) return;
    EXT_RAM_BSS_ATTR static metrics_sample_t v[METRICS_SAMPLES];
    int n = metrics_samples(v, METRICS_SAMPLES);
    out->n = n;
    out->internal_slope = slope(v, n, false, &out->hours);
    float h;
    out->psram_slope = slope(v, n, true, &h);
}
