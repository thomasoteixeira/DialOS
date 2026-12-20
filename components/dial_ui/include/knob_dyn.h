/*
 * Knob dynamics: acceleration (the faster the turn, the bigger each step)
 * and a short inertia after the hand lets go. Pure C (no IDF), tested on the
 * host; dial_ui runs it in the UI task between the knob pulses and the app.
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    KD_FREE = 0,  /* lists and menus: acceleration and inertia */
    KD_VALUE = 1, /* a value being set (brightness, setpoint): acceleration, no inertia */
    KD_PRECISE = 2, /* one step per detent (PIN digits): neither */
} kd_mode_t;

#define KD_LEVELS 4 /* 0 off, 1 leve, 2 média, 3 forte */

typedef struct {
    uint8_t accel, inertia; /* 0..3 */
    uint8_t mode;           /* kd_mode_t */
    float rate;             /* input steps/s, smoothed */
    float out_rate;         /* hand speed, detents/s (signed), for the coast */
    float frac;             /* sub-step carried between calls */
    int64_t last_us;        /* last turn (0 = none) */
    int dir;
    bool coasting, coasted; /* one coast per release */
    float vc;               /* coast speed, steps/s (signed) */
    int64_t coast_us;
} kd_t;

void kd_init(kd_t *k, int accel, int inertia);
/* Steps from the knob (after the sensitivity divisor) -> steps for the app. */
int kd_turn(kd_t *k, int steps, int64_t now_us);
/* Call often (every loop): steps of the coast after the hand let go, 0 if none. */
int kd_tick(kd_t *k, int64_t now_us);
/* A coast may start or is running: poll again within ~16 ms. */
bool kd_busy(const kd_t *k, int64_t now_us);
/* Touch, app change, mode change: stop any coast. */
void kd_stop(kd_t *k);

#ifdef __cplusplus
}
#endif
