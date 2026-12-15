#include "casa_cam.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "ha.h"
#include "jpeg_decoder.h"

static const char *TAG = "cam";

static SemaphoreHandle_t s_mtx;
static TaskHandle_t s_task;
static bool s_run;
static int s_house;
static char s_want[64];
static int s_want_w;
static cam_frame_t s_frame; /* newest decoded, not taken yet */
static char s_err[48];

static void lock(void)
{
    xSemaphoreTake(s_mtx, portMAX_DELAY);
}

static void unlock(void)
{
    xSemaphoreGive(s_mtx);
}

static void set_err(const char *m)
{
    lock();
    snprintf(s_err, sizeof(s_err), "%s", m);
    unlock();
}

/* JPEG -> RGB565, scaled down by 2/4/8 until it is at most max_w wide. */
static bool decode(uint8_t *jpg, size_t len, int max_w, cam_frame_t *f)
{
    esp_jpeg_image_cfg_t cfg = {.indata = jpg, .indata_size = len, .out_format = JPEG_IMAGE_FORMAT_RGB565};
    esp_jpeg_image_output_t info;
    if (esp_jpeg_get_image_info(&cfg, &info) != ESP_OK || !info.width || !info.height) return false;
    int s = 0;
    while (s < 3 && (info.width >> s) > max_w) s++;
    cfg.out_scale = (esp_jpeg_image_scale_t)s;
    int div = 1 << s;
    size_t need = (size_t)(info.width / div) * (info.height / div) * 2;
    uint8_t *px = heap_caps_malloc(need, MALLOC_CAP_SPIRAM);
    if (!px) return false;
    cfg.outbuf = px;
    cfg.outbuf_size = need;
    esp_jpeg_image_output_t out;
    if (esp_jpeg_decode(&cfg, &out) != ESP_OK) {
        free(px);
        return false;
    }
    f->px = px;
    f->w = (uint16_t)(info.width / div);
    f->h = (uint16_t)(info.height / div);
    return true;
}

static void cam_task(void *arg)
{
    for (;;) {
        char id[64];
        int w;
        lock();
        if (!s_run) {
            free(s_frame.px);
            s_frame.px = NULL;
            s_task = NULL;
            unlock();
            vTaskDelete(NULL);
            return;
        }
        snprintf(id, sizeof(id), "%s", s_want);
        w = s_want_w;
        int house = s_house;
        unlock();
        if (!id[0]) {
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }
        int64_t t0 = esp_timer_get_time();
        uint8_t *jpg;
        size_t len;
        esp_err_t r = ha_camera_jpeg(house, id, w, &jpg, &len);
        if (r != ESP_OK) {
            set_err(r == ESP_ERR_INVALID_STATE ? "sem acesso à câmera" : "câmera não respondeu");
            vTaskDelay(pdMS_TO_TICKS(2000));
            continue;
        }
        cam_frame_t f = {0};
        bool ok = decode(jpg, len, w, &f);
        free(jpg);
        if (!ok) {
            set_err("imagem inválida");
            vTaskDelay(pdMS_TO_TICKS(2000));
            continue;
        }
        snprintf(f.id, sizeof(f.id), "%s", id);
        lock();
        free(s_frame.px);
        s_frame = f;
        s_err[0] = 0;
        unlock();
        ESP_LOGD(TAG, "%s %dx%d in %d ms", id, f.w, f.h, (int)((esp_timer_get_time() - t0) / 1000));
        /* at most ~2 per second; the next request starts as soon as this one is shown */
        int64_t dt = esp_timer_get_time() - t0;
        if (dt < 500000) vTaskDelay(pdMS_TO_TICKS((500000 - dt) / 1000));
    }
}

void cam_start(int house)
{
    if (!s_mtx) s_mtx = xSemaphoreCreateMutex();
    lock();
    s_house = house;
    s_run = true;
    s_err[0] = 0;
    bool need = !s_task;
    unlock();
    /* 8 kB: HTTP (and TLS for https) plus the decoder's work area on the heap */
    if (need && xTaskCreatePinnedToCore(cam_task, "cam", 8192, NULL, 3, &s_task, 0) != pdPASS) {
        lock();
        s_task = NULL;
        s_run = false;
        unlock();
    }
}

void cam_set(const char *id, int max_w)
{
    if (!s_mtx) return;
    lock();
    if (strcmp(s_want, id ? id : "")) s_err[0] = 0; /* an error was about the other camera */
    snprintf(s_want, sizeof(s_want), "%s", id ? id : "");
    s_want_w = max_w;
    unlock();
}

bool cam_take(cam_frame_t *f)
{
    if (!s_mtx) return false;
    lock();
    bool r = s_frame.px != NULL;
    if (r) {
        *f = s_frame;
        s_frame.px = NULL;
    }
    unlock();
    return r;
}

void cam_error(char *out, int n)
{
    if (!s_mtx) {
        out[0] = 0;
        return;
    }
    lock();
    snprintf(out, n, "%s", s_err);
    unlock();
}

void cam_stop(void)
{
    if (!s_mtx) return;
    lock();
    s_run = false;
    s_want[0] = 0;
    unlock();
}
