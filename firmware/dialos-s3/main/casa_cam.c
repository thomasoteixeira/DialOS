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
static cam_stats_t s_st;
static uint64_t s_st_sum;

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

/* Limits, whatever the camera sends: the source at most 8192 px a side, the
 * frame at most max_w wide and 2 max_w tall, and enough PSRAM left after it. */
#define SRC_MAX 8192
#define PSRAM_SPARE (512 * 1024)

static esp_err_t decode(uint8_t *jpg, size_t len, int max_w, cam_frame_t *f)
{
    if (!s_work) s_work = heap_caps_malloc(CAM_WORK, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!s_work) s_work = heap_caps_malloc(CAM_WORK, MALLOC_CAP_SPIRAM);
    if (!s_work) return ESP_ERR_NO_MEM;
    if (max_w < 16) max_w = 16;
    esp_jpeg_image_cfg_t cfg = {.indata = jpg, .indata_size = len, .out_format = JPEG_IMAGE_FORMAT_RGB565,
                                .advanced = {.working_buffer = s_work, .working_buffer_size = CAM_WORK}};
    esp_jpeg_image_output_t info;
    if (esp_jpeg_get_image_info(&cfg, &info) != ESP_OK || !info.width || !info.height) return ESP_FAIL;
    if (info.width > SRC_MAX || info.height > SRC_MAX) return ESP_ERR_INVALID_SIZE;
    int s = 0;
    while (s < 3 && ((info.width >> s) > max_w || (info.height >> s) > 2 * max_w)) s++;
    int w = info.width >> s, h = info.height >> s;
    if (!w || !h || w > max_w || h > 2 * max_w) return ESP_ERR_INVALID_SIZE; /* 1/8 is the decoder's limit */
    cfg.out_scale = (esp_jpeg_image_scale_t)s;
    size_t need = (size_t)w * h * 2;
    if (heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM) < need + PSRAM_SPARE) return ESP_ERR_NO_MEM;
    uint8_t *px = heap_caps_malloc(need, MALLOC_CAP_SPIRAM);
    if (!px) return ESP_ERR_NO_MEM;
    cfg.outbuf = px;
    cfg.outbuf_size = need;
    esp_jpeg_image_output_t out;
    /* what came out must be what was planned (the buffer was sized for it) */
    if (esp_jpeg_decode(&cfg, &out) != ESP_OK || out.width != w || out.height != h) {
        free(px);
        return ESP_FAIL;
    }
    f->px = px;
    f->w = (uint16_t)w;
    f->h = (uint16_t)h;
    return ESP_OK;
}

/* decoded and handed to the UI (false: could not decode, the error is set) */
static bool publish(uint8_t *jpg, size_t len, int w, const char *id, int house, uint32_t gen, uint32_t fms)
{
    cam_frame_t f = {0};
    esp_err_t dr = decode(jpg, len, w, &f);
    if (dr != ESP_OK) {
        if (dr == ESP_ERR_NO_MEM) s_st.mem_skip++;
        else s_st.decode_err++;
        set_err(gen, dr == ESP_ERR_NO_MEM ? "pouca memória: imagem pulada"
                     : dr == ESP_ERR_INVALID_SIZE ? "imagem grande demais" : "imagem inválida");
        return false;
    }
    s_st.frames++;
    s_st_sum += fms;
    if (fms > s_st.fetch_ms_max) s_st.fetch_ms_max = fms;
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
    return true;
}

/* a light stream (UniFi low / medium, Reolink fluent): played as MJPEG */
static bool light_stream(const char *id)
{
    size_t n = strlen(id);
    return strstr(id, "_low_resolution") || strstr(id, "_medium_resolution") ||
           (n > 7 && !strcmp(id + n - 7, "_fluent"));
}

static bool s_no_stream; /* HA gave no stream for the current camera */

struct live {
    uint32_t gen;
    int w, house;
    int64_t t0;
    int frames;
    char id[64];
};

/* each MJPEG part (or NULL while waiting): false = stop this stream */
static bool on_live(uint8_t *jpg, size_t len, void *ctx)
{
    struct live *lv = ctx;
    lock();
    bool keep = s_run && lv->gen == s_gen;
    unlock();
    if (!keep || !jpg) return keep;
    int64_t now = esp_timer_get_time();
    uint32_t fms = (uint32_t)((now - lv->t0) / 1000); /* since the last frame: the pace */
    lv->t0 = now;
    if (publish(jpg, len, lv->w, lv->id, lv->house, lv->gen, fms)) lv->frames++;
    /* the UI task draws between frames; short PSRAM: slower */
    vTaskDelay(heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM) < 2 * PSRAM_SPARE ? pdMS_TO_TICKS(1000) : 1);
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
        if (light_stream(id) && !s_no_stream) {
            struct live lv = {.gen = gen, .w = w, .house = house, .t0 = esp_timer_get_time()};
            snprintf(lv.id, sizeof(lv.id), "%s", id);
            esp_err_t r = ha_camera_stream(house, id, on_live, &lv);
            if (r == ESP_OK) continue; /* stopped: another camera, or closed */
            ESP_LOGW(TAG, "%s: stream ended (%s) after %d frames", id, esp_err_to_name(r), lv.frames);
            if (r == ESP_ERR_NOT_FINISHED) {
                set_err(gen, "conectando…");
                vTaskDelay(pdMS_TO_TICKS(300));
                continue;
            }
            s_st.fetch_err++;
            if (r == ESP_ERR_NOT_SUPPORTED) {
                s_no_stream = true; /* this camera: photos instead */
                continue;
            }
            if (!lv.frames) set_err(gen, r == ESP_ERR_INVALID_STATE ? "HA recusou o acesso à câmera"
                                                                    : "câmera não respondeu");
            vTaskDelay(pdMS_TO_TICKS(1000));
            continue;
        }
        int64_t t0 = esp_timer_get_time();
        uint8_t *jpg;
        size_t len;
        esp_err_t r = ha_camera_jpeg(house, id, w, &jpg, &len);
        uint32_t fms = (uint32_t)((esp_timer_get_time() - t0) / 1000);
        if (r == ESP_ERR_NOT_FINISHED) { /* Wi-Fi coming up (screen just woke) */
            set_err(gen, "conectando…");
            vTaskDelay(pdMS_TO_TICKS(300));
            continue;
        }
        if (r != ESP_OK) {
            s_st.fetch_err++;
            set_err(gen, r == ESP_ERR_INVALID_STATE ? "HA recusou o acesso à câmera"
                         : r == ESP_ERR_INVALID_SIZE ? "imagem cortada ou grande demais" : "câmera não respondeu");
            vTaskDelay(pdMS_TO_TICKS(1000));
            continue;
        }
        bool ok = publish(jpg, len, w, id, house, gen, fms);
        free(jpg);
        if (!ok) {
            vTaskDelay(pdMS_TO_TICKS(2000));
            continue;
        }
        /* photos (a full-size camera, resized by HA): up to ~8 per second (a
         * fetch slower than that is the pace by itself); 1/s with PSRAM short */
        int64_t dt = esp_timer_get_time() - t0;
        int64_t gap = dt < 125000 ? 125000 - dt : 0;
        if (heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM) < 2 * PSRAM_SPARE) gap = 1000000;
        vTaskDelay(gap >= 1000 ? pdMS_TO_TICKS(gap / 1000) : 1); /* and the UI task draws */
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
        s_no_stream = false; /* the next one may have a stream */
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

void cam_stats(cam_stats_t *o)
{
    *o = s_st;
    o->fetch_ms_avg = s_st.frames ? (uint32_t)(s_st_sum / s_st.frames) : 0;
    TaskHandle_t t = s_task;
    o->stack_free = t ? (uint32_t)uxTaskGetStackHighWaterMark(t) : 0;
}
