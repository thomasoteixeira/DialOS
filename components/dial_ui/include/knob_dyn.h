/*
 * Knob dynamics, as a flywheel. Pure C (no IDF), tested on the host; dial_ui
 * runs it in the UI task between the knob pulses and the app.
 *
 *  - The hand: every pulse moves the position by 1/div (div = Sensibilidade),
 *    so a slow turn is exact, like the Casa app always was.
 *  - The impulse: turning faster than ~6 pulses/s also spins a flywheel; each
 *    pulse adds speed in proportion to how much faster than that it came
 *    (Aceleração sets how much), so the gain grows with the square of the speed.
 *  - Friction slows the flywheel; when the hand lets go it keeps turning and
 *    stops by itself: a bigger flick, a longer coast.
 *  - Every item crossed goes to the app one at a time (steps = +-1, a haptic
 *    tick each), never as a jump.
 *  - A lone pulse after a pause waits up to 100 ms: a nudge that does not
 *    reach the next detent springs back and sends the opposite pulse, and
 *    the two cancel (before, the list jumped one item and back).
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    KD_FREE = 0,    /* lists and menus: the flywheel, and its coast */
    KD_VALUE = 1,   /* a value being set: the flywheel while turning, stops with the hand */
    KD_PRECISE = 2, /* only the hand (PIN digits, slides) */
} kd_mode_t;

#define KD_LEVELS 4 /* Aceleração: 0 off, 1 leve, 2 média, 3 forte */

typedef struct {
    uint8_t accel, mode;
    int div;          /* pulses per item (Sensibilidade) */
    float pos;        /* items not yet handed out (signed, |pos| < 1 at rest) */
    float v;          /* flywheel, items/s (signed) */
    float hand;       /* hand speed, pulses/s */
    int dir;
    int pending;      /* whole items waiting to be handed out */
    int held;         /* a lone first pulse, waiting to see if the detent springs back */
    int64_t held_at;
    int64_t last_pulse, last_tick;
} kd_t;

void kd_init(kd_t *k, int accel, int div);
/* Pulses from the knob (signed). */
void kd_input(kd_t *k, int pulses, int64_t now_us);
/* Moves the flywheel to now; returns the items to hand out now (signed,
 * at most KD_MAX_PER_TICK), the app gets them one by one. */
#define KD_MAX_PER_TICK 3
int kd_take(kd_t *k, int64_t now_us);
/* Still moving: poll again within ~16 ms. */
bool kd_busy(const kd_t *k);
/* Touch, wake, mode change: the flywheel stops, nothing pending. */
void kd_stop(kd_t *k);

#ifdef __cplusplus
}
#endif
