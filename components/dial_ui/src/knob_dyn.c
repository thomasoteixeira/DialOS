#include "knob_dyn.h"

#include <math.h>
#include <stdlib.h>

/* Flywheel speed added per pulse, per pulse/s above H0 (items/s), before /div.
 * While spinning at h pulses/s the flywheel settles at TAU * h * K * (h - H0) / div:
 *            h = 15/s        h = 30/s          coast after letting go (~ v * TAU)
 *   leve     +2.7 items/s    +11 (1.4x)        ~1 item at 15/s, ~3 at 30/s
 *   média    +8              +32 (2x)          ~2, ~8
 *   forte    +20             +81 (3.7x)        ~5, ~20
 * Below H0 nothing is added: a slow turn is exactly the hand. */
static const float K[KD_LEVELS] = {0.0f, 0.06f, 0.18f, 0.45f};
#define H0 6.0f       /* pulses/s where the impulse starts */
#define TAU 0.25f     /* friction: the flywheel loses 63% in 0.25 s */
#define V_MAX 250.0f  /* items/s */
#define V_STOP 1.5f   /* below this the flywheel stops */
#define REST_US 600000 /* a half-made item is forgotten after this pause */
#define HAND_GAP_US 250000 /* a longer gap: the next pulse starts slow */
#define HOLD_US 100000     /* a lone first pulse waits this long for a spring-back */

void kd_init(kd_t *k, int accel, int div)
{
    *k = (kd_t){0};
    k->accel = (uint8_t)(accel < 0 ? 0 : accel >= KD_LEVELS ? KD_LEVELS - 1 : accel);
    k->div = div < 1 ? 1 : div;
}

void kd_stop(kd_t *k)
{
    k->v = 0;
    k->pending = 0;
    k->pos = 0;
    k->hand = 0;
    k->held = 0;
}

static void input(kd_t *k, int pulses, int64_t now);

void kd_input(kd_t *k, int pulses, int64_t now)
{
    if (!pulses) return;
    if (k->held) {
        if (pulses == -k->held && now - k->held_at < HOLD_US) {
            k->held = 0; /* the detent sprang back: nothing happened */
            return;
        }
        int h = k->held;
        k->held = 0;
        input(k, h, k->held_at);
    }
    bool rest = !k->last_pulse || now - k->last_pulse >= HAND_GAP_US;
    if (rest && (pulses == 1 || pulses == -1) && !k->v && !k->pending) {
        k->held = pulses;
        k->held_at = now;
        return;
    }
    input(k, pulses, now);
}

static void input(kd_t *k, int pulses, int64_t now)
{
    int dir = pulses > 0 ? 1 : -1;
    int64_t dt = k->last_pulse ? now - k->last_pulse : HAND_GAP_US;
    if (dir != k->dir) {
        /* reversing brakes at once: no flywheel, nothing queued the old way */
        k->v = 0;
        k->pending = 0;
        k->pos = 0;
        k->hand = 0;
    } else if (dt >= REST_US && !k->v && !k->pending) {
        k->pos = 0; /* the knob never remembers a nudge from long ago */
    }
    if (dt >= HAND_GAP_US || dir != k->dir) {
        k->hand = 0;
    } else {
        float inst = (float)abs(pulses) * 1e6f / (float)(dt < 2000 ? 2000 : dt);
        k->hand = k->hand > 0 ? 0.5f * k->hand + 0.5f * inst : inst;
    }
    k->dir = dir;
    k->last_pulse = now;
    /* the hand: exact */
    k->pos += (float)pulses / (float)k->div;
    /* a value moves only with the pulses: the flywheel's share of the time
     * since the last one, so it stops dead with the hand */
    if (k->mode == KD_VALUE && k->v) k->pos += k->v * (float)(dt < 60000 ? dt : 60000) / 1e6f;
    /* the impulse */
    if (k->mode != KD_PRECISE && k->hand > H0) {
        k->v += (float)dir * K[k->accel] * (k->hand - H0) * (float)abs(pulses) / (float)k->div;
        if (k->v > V_MAX) k->v = V_MAX;
        if (k->v < -V_MAX) k->v = -V_MAX;
    }
}

int kd_take(kd_t *k, int64_t now)
{
    if (k->held && now - k->held_at >= HOLD_US) { /* no spring-back: a real step */
        int h = k->held;
        k->held = 0;
        input(k, h, k->held_at);
    }
    float dt = k->last_tick ? (float)(now - k->last_tick) / 1e6f : 0;
    k->last_tick = now;
    if (dt > 0.1f) dt = 0.1f;
    if (k->v) {
        /* exact integral of v * exp(-t / TAU) over dt */
        float decay = expf(-dt / TAU);
        if (k->mode != KD_VALUE) k->pos += k->v * TAU * (1.0f - decay);
        k->v *= decay;
        if (fabsf(k->v) < V_STOP && now - k->last_pulse > 100000) k->v = 0;
    }
    int whole = (int)k->pos; /* toward zero */
    k->pos -= (float)whole;
    k->pending += whole;
    int out = k->pending;
    if (out > KD_MAX_PER_TICK) out = KD_MAX_PER_TICK;
    if (out < -KD_MAX_PER_TICK) out = -KD_MAX_PER_TICK;
    k->pending -= out;
    return out;
}

bool kd_busy(const kd_t *k)
{
    return k->v != 0 || k->pending != 0 || k->held != 0;
}
