/* Knob flywheel (knob_dyn.c): a slow turn is exactly the hand; a flick
 * accelerates and coasts, more with more impulse; items go out one by one. */
#include <stdio.h>
#include <stdlib.h>

#include "knob_dyn.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

/* n pulses, one every gap_us, ticking every 16 ms like the UI task; then 2 s
 * without the hand. Counts the items handed out while turning and after. */
static void spin(kd_t *k, int n, int dir, int64_t gap_us, int64_t *t, int *turned, int *coast)
{
    *turned = *coast = 0;
    int64_t next = *t + gap_us, end = *t + n * gap_us;
    for (int64_t u = *t; u <= end; u += 1000) {
        if (u >= next && next <= end) {
            kd_input(k, dir, u);
            next += gap_us;
        }
        if (u % 16000 == 0) {
            int s = kd_take(k, u);
            CHECK(abs(s) <= KD_MAX_PER_TICK);
            *turned += s;
        }
    }
    for (int64_t u = end + 16000; u <= end + 2000000; u += 16000) *coast += kd_take(k, u);
    CHECK(!kd_busy(k));
    *t = end + 2000000;
}

int main(void)
{
    kd_t k;
    int64_t t = 1000000;
    int turned, coast;

    /* a nudge that springs back (one pulse, the opposite 60 ms later): nothing */
    kd_init(&k, 2, 1);
    {
        int sum = 0;
        kd_input(&k, 1, t);
        for (int64_t u = t; u < t + 400000; u += 16000) {
            if (u == t + 64000) kd_input(&k, -1, u);
            sum += kd_take(&k, u);
        }
        CHECK(sum == 0 && !kd_busy(&k));
        t += 1000000;
        /* a lone real step: out after 100 ms, exactly one */
        sum = 0;
        kd_input(&k, -1, t);
        for (int64_t u = t; u < t + 400000; u += 16000) sum += kd_take(&k, u);
        CHECK(sum == -1 && !kd_busy(&k));
        t += 1000000;
    }

    /* off: exactly the hand */
    kd_init(&k, 0, 1);
    spin(&k, 30, 1, 20000, &t, &turned, &coast);
    CHECK(turned + coast == 30 && coast == 0);

    /* slow (4 pulses/s), even forte: exact, nothing after */
    kd_init(&k, 3, 1);
    spin(&k, 10, 1, 250000, &t, &turned, &coast);
    CHECK(turned + coast == 10 && coast <= 1);

    /* Sensibilidade 2 pulses per item: 10 slow pulses = 5 items */
    kd_init(&k, 3, 2);
    spin(&k, 10, -1, 250000, &t, &turned, &coast);
    CHECK(turned + coast == -5 && coast >= -1);

    /* more impulse, more of everything; forte > média > leve */
    int tot[4][2];
    for (int a = 1; a <= 3; a++) {
        for (int s = 0; s < 2; s++) {
            kd_init(&k, a, 1);
            int64_t gap = s ? 33000 : 66000; /* 30/s, 15/s */
            spin(&k, s ? 30 : 15, 1, gap, &t, &turned, &coast);
            tot[a][s] = turned + coast;
            printf("accel %d at %2d/s, 1 s of turning: %3d items (%d while turning, %d coasting)\n", a,
                   s ? 30 : 15, turned + coast, turned, coast);
            CHECK(coast >= 0);
        }
        CHECK(tot[a][1] > 30);
    }
    CHECK(tot[3][1] > tot[2][1] && tot[2][1] > tot[1][1]);
    CHECK(tot[3][1] >= 90); /* forte: a real flick goes far */

    /* KD_VALUE accelerates but stops with the hand; KD_PRECISE is the hand */
    kd_init(&k, 3, 1);
    k.mode = KD_VALUE;
    spin(&k, 30, 1, 33000, &t, &turned, &coast);
    CHECK(turned > 30 && coast <= KD_MAX_PER_TICK /* only the last pulse's items */);
    k.mode = KD_PRECISE;
    spin(&k, 30, 1, 33000, &t, &turned, &coast);
    CHECK(turned + coast == 30);

    /* a touch stops it at once */
    kd_init(&k, 3, 1);
    for (int i = 0; i < 30; i++) kd_input(&k, 1, t += 33000), kd_take(&k, t);
    kd_stop(&k);
    CHECK(kd_take(&k, t + 16000) == 0 && !kd_busy(&k));
    t += 1000000;

    /* reversing brakes: the first pulse back is one item back */
    kd_init(&k, 3, 1);
    for (int i = 0; i < 30; i++) kd_input(&k, 1, t += 20000), kd_take(&k, t);
    kd_input(&k, -1, t += 20000);
    CHECK(kd_take(&k, t) == -1 && !kd_busy(&k));

    printf(fails ? "knob: %d failures\n" : "knob: ok\n", fails);
    return fails != 0;
}
