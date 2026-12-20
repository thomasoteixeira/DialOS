#include "knob_dyn.h"

#include <math.h>
#include <stdlib.h>

/* Extra gain at full speed per level (1 + this), and the speed range it ramps over:
 * up to 8 steps/s every detent is exactly one step, from 40 steps/s the full gain. */
static const float A_GAIN[KD_LEVELS] = {0.0f, 0.5f, 1.0f, 2.0f}; /* full speed: 1.5x, 2x, 3x */
#define A_FROM 8.0f
#define A_TO 40.0f
/* Coast: starts at this share of the hand's speed (detents/s, not the
 * accelerated output), fades with this time constant. Distance ~ speed *
 * share * tau: at 50 detents/s, leve ~1, média ~2, forte ~5 steps. */
static const float I_SHARE[KD_LEVELS] = {0.0f, 0.35f, 0.45f, 0.6f};
static const float I_TAU[KD_LEVELS] = {0.0f, 0.1f, 0.13f, 0.18f};
#define I_MIN_SPEED 15.0f /* slower turns stop dead */
#define I_STOP 2.0f       /* steps/s where the coast ends */
#define REST_US 250000    /* a pause this long: the next turn starts slow */

static float clampf(float v, float lo, float hi)
{
    return v < lo ? lo : v > hi ? hi : v;
}

void kd_init(kd_t *k, int accel, int inertia)
{
    *k = (kd_t){0};
    k->accel = (uint8_t)(accel < 0 ? 0 : accel >= KD_LEVELS ? KD_LEVELS - 1 : accel);
    k->inertia = (uint8_t)(inertia < 0 ? 0 : inertia >= KD_LEVELS ? KD_LEVELS - 1 : inertia);
}

void kd_stop(kd_t *k)
{
    k->coasting = false;
    k->coasted = true; /* no coast until the next turn */
    k->vc = 0;
    k->frac = 0;
}

int kd_turn(kd_t *k, int steps, int64_t now)
{
    if (!steps) return 0;
    int dir = steps > 0 ? 1 : -1;
    k->coasting = false;
    k->coasted = false;
    int64_t dt = k->last_us ? now - k->last_us : REST_US;
    if (dt >= REST_US || dir != k->dir) {
        k->rate = 0;
        k->frac = 0;
    } else {
        float inst = (float)abs(steps) * 1e6f / (float)(dt < 2000 ? 2000 : dt);
        k->rate = k->rate > 0 ? 0.5f * k->rate + 0.5f * inst : inst;
    }
    k->last_us = now;
    k->dir = dir;
    float gain = 1.0f;
    if (k->mode != KD_PRECISE) gain += A_GAIN[k->accel] * clampf((k->rate - A_FROM) / (A_TO - A_FROM), 0, 1);
    float out = (float)steps * gain + k->frac;
    int o = (int)out; /* toward zero; |out| >= 1 since gain >= 1 and frac has the same sign */
    if (!o) o = dir;
    k->frac = out - (float)o;
    k->out_rate = (float)dir * k->rate; /* the coast follows the hand, not the gain */
    return o;
}

/* The coast waits for a gap longer than the turn's own rhythm. */
static int64_t start_after(const kd_t *k)
{
    float r = fabsf(k->rate);
    int64_t gap = r > 0 ? (int64_t)(1.5e6f / r) : 0;
    return gap > 60000 ? gap : 60000;
}

bool kd_busy(const kd_t *k, int64_t now)
{
    if (k->coasting) return true;
    return !k->coasted && k->last_us && now - k->last_us < 300000 && k->mode == KD_FREE && k->inertia;
}

int kd_tick(kd_t *k, int64_t now)
{
    if (!k->coasting) {
        if (k->coasted || !k->last_us || k->mode != KD_FREE || !k->inertia) return 0;
        int64_t idle = now - k->last_us;
        if (idle < start_after(k)) return 0;
        k->coasted = true;
        if (idle > 300000 || fabsf(k->out_rate) < I_MIN_SPEED) return 0;
        k->coasting = true;
        k->vc = k->out_rate * I_SHARE[k->inertia];
        k->coast_us = now;
        k->frac = 0;
        return 0;
    }
    float dt = (float)(now - k->coast_us) / 1e6f;
    k->coast_us = now;
    if (dt <= 0) return 0;
    if (dt > 0.1f) dt = 0.1f;
    k->frac += k->vc * dt;
    k->vc *= expf(-dt / I_TAU[k->inertia]);
    int o = (int)k->frac;
    k->frac -= (float)o;
    if (fabsf(k->vc) < I_STOP) {
        k->coasting = false;
        k->vc = 0;
        k->frac = 0;
    }
    return o;
}
