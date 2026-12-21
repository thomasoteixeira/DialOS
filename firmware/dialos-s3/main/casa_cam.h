/*
 * Camera snapshots for the Casa app: one background task fetches the camera in
 * focus through HA (ha_camera_jpeg), decodes it to RGB565 in PSRAM and leaves
 * the frame for the UI. Only the newest frame is kept.
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint8_t *px; /* RGB565, w * h * 2 bytes, PSRAM; the taker frees it with free() */
    uint16_t w, h;
    char id[64]; /* the camera it shows */
    int8_t house; /* of which house */
    int64_t at_us; /* when it arrived (esp_timer) */
} cam_frame_t;

/* Start fetching (the task is created once and reused). */
void cam_start(int house);
/* What to fetch: camera id ("" = pause) and the widest frame wanted (px). */
void cam_set(const char *id, int max_w);
/* Take the newest frame, if any; the caller owns f->px. */
bool cam_take(cam_frame_t *f);
/* The last error for the current camera ("" when its last fetch worked).
 * Results of a request made for another camera or house are dropped. */
void cam_error(char *out, int n);
/* Stop: the task ends after the fetch in progress and drops what it has. */
void cam_stop(void);

/* Telemetry since boot (GET /api/metrics). */
typedef struct {
    uint32_t frames, fetch_err, decode_err, mem_skip;
    uint32_t fetch_ms_avg, fetch_ms_max;
    uint32_t stack_free; /* bytes never used, 0 = not running */
} cam_stats_t;
void cam_stats(cam_stats_t *out);
