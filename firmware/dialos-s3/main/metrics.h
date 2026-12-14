/*
 * Exit measurements of the roadmap, on the device itself (docs/09):
 *   boot          power on -> first frame on the panel (Fase 1: < 1,5 s)
 *   knob -> pixel p50/p95 (Fase 1: p95 < 25 ms), from dial_ui
 *   HA -> pixel   p50/p95 of entity changes drawn by Casa / packages (Fase 2: < 100 ms)
 *   heap trend    free RAM sampled every 5 min for 24 h, slope by least squares
 *                 after a 30 min warm-up (Fase 2: 24 h without leaking)
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>

#define METRICS_SAMPLES 288 /* 24 h at 5 min */

typedef struct {
    uint32_t t_min;   /* minutes since boot */
    uint32_t internal, psram, largest; /* free bytes, largest internal block */
} metrics_sample_t;

typedef struct {
    uint32_t boot_ms;      /* 0 = not measured yet */
    bool boot_from_power;  /* false: since the app started (after a software reset) */
    float hours;           /* time covered by the trend samples */
    float internal_slope;  /* bytes per hour (negative = shrinking) */
    float psram_slope;
    uint32_t internal_min; /* lowest free internal RAM ever */
    int n;
} metrics_t;

void metrics_start(void);
void metrics_get(metrics_t *out);
/* Copies the samples, oldest first; returns how many. */
int metrics_samples(metrics_sample_t *out, int max);
