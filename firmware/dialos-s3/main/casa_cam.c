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
static uint32_t s_gen; /* bumped when the camera or the house changes */

static void lock(void)
{
    xSemaphoreTake(s_mtx, portMAX_DELAY);
}

static void unlock(void)
{
    xSemaphoreGive(s_mtx);
}

static void set_err(uint32_t gen, const char *m)
{
    lock();
    if (gen == s_gen) snprintf(s_err, sizeof(s_err), "%s", m); /* else: about a camera no longer wanted */
    unlock();
}

/* JPEG -> RGB565, scaled down by 2/4/8 until it is at most max_w wide. */
/* The decoder's own 3100-byte work area is too small for the cameras' JPEGs
 * (jd_prepare fails with JDR_MEM1, checked on the PC); 8 kB leaves room. */
#define CAM_WORK 8192
static uint8_t *s_work;

static bool decode(uint8_t *jpg, size_t len, int max_w, cam_frame_t *f)
{
    if (!s_work) s_work = heap_caps_malloc(CAM_WORK, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!s_work) s_work = heap_caps_malloc(CAM_WORK, MALLOC_CAP_SPIRAM);
    if (!s_work) return false;
    esp_jpeg_image_cfg_t cfg = {.indata = jpg, .indata_size = len, .out_format = JPEG_IMAGE_FORMAT_RGB565,
                                .advanced = {.working_buffer = s_work, .working_buffer_size = CAM_WORK}};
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
            unlock();
            ha_camera_close();
            free(s_work);
            s_work = NULL;
            lock();
            if (s_run) { /* started again meanwhile: keep going */
                unlock();
                continue;
            }
            s_task = NULL;
            unlock();
            vTaskDelete(NULL);
            return;
        }
        snprintf(id, sizeof(id), "%s", s_want);
        w = s_want_w;
        int house = s_house;
        uint32_t gen = s_gen;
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
            set_err(gen, r == ESP_ERR_INVALID_STATE ? "sem acesso à câmera" : "câmera não respondeu");
            vTaskDelay(pdMS_TO_TICKS(2000));
            continue;
        }
        cam_frame_t f = {0};
        bool ok = decode(jpg, len, w, &f);
        free(jpg);
        if (!ok) {
            set_err(gen, "imagem inválida");
            vTaskDelay(pdMS_TO_TICKS(2000));
            continue;
        }
        snprintf(f.id, sizeof(f.id), "%s", id);
        f.house = (int8_t)house;
        f.at_us = esp_timer_get_time();
        lock();
        if (gen == s_gen) {
            free(s_frame.px);
            s_frame = f;
            s_err[0] = 0;
        } else {
            free(f.px); /* late: the camera or the house changed while it was fetched */
        }
        unlock();
        ESP_LOGD(TAG, "%s %dx%d in %d ms", id, f.w, f.h, (int)((esp_timer_get_time() - t0) / 1000));
        /* live: the next frame right away (on the same connection), at most
         * ~8 per second so HA and the camera are not hammered */
        int64_t dt = esp_timer_get_time() - t0;
        if (dt < 125000) vTaskDelay(pdMS_TO_TICKS((125000 - dt) / 1000));
        else vTaskDelay(1); /* let the UI task draw */
    }
}

void cam_start(int house)
{
    if (!s_mtx) s_mtx = xSemaphoreCreateMutex();
    lock();
    if (house != s_house) {
        s_gen++;
        free(s_frame.px);
        s_frame.px = NULL;
    }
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
    if (strcmp(s_want, id ? id : "")) {
        s_gen++;
        s_err[0] = 0; /* an error was about the other camera */
        free(s_frame.px); /* and so was a frame not taken yet */
        s_frame.px = NULL;
    }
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
