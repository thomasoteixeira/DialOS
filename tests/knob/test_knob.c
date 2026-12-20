/* Knob dynamics (knob_dyn.c): slow turns stay 1:1, fast turns accelerate,
 * the coast after letting go is short and only in KD_FREE. */
#include <stdio.h>
#include <stdlib.h>

#include "knob_dyn.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

/* n detents, one every `gap_us`; then let go and run the coast for 1 s. */
static void spin(kd_t *k, int n, int dir, int64_t gap_us, int64_t *t, int *turned, int *coast)
{
    *turned = *coast = 0;
    for (int i = 0; i < n; i++) {
        *t += gap_us;
        *turned += kd_turn(k, dir, *t);
        for (int64_t u = 16000; u < gap_us; u += 16000) CHECK(kd_tick(k, *t + u) == 0); /* no coast mid-turn */
    }
    int64_t t0 = *t;
    for (int64_t u = 16000; u <= 1000000; u += 16000) *coast += kd_tick(k, t0 + u);
    *t = t0 + 1000000;
}

int main(void)
{
    kd_t k;
    int64_t t = 1000000;
    int turned, coast;

    /* off: always 1:1, nothing after */
    kd_init(&k, 0, 0);
    spin(&k, 30, 1, 20000, &t, &turned, &coast);
    CHECK(turned == 30 && coast == 0);

    /* slow turn (5 detents/s): 1:1 and no coast, even with everything on */
    kd_init(&k, 3, 3);
    spin(&k, 10, 1, 200000, &t, &turned, &coast);
    CHECK(turned == 10 && coast == 0);

    /* fast turn (50 detents/s): média accelerates, leve coasts a little */
    kd_init(&k, 2, 1);
    spin(&k, 30, 1, 20000, &t, &turned, &coast);
    printf("media/leve 50/s: 30 detents -> %d, coast %d\n", turned, coast);
    CHECK(turned > 40 && turned < 70);
    CHECK(coast >= 1 && coast <= 4);

    /* forte coasts more than leve, the same way round */
    kd_init(&k, 2, 3);
    spin(&k, 30, -1, 20000, &t, &turned, &coast);
    printf("media/forte 50/s: 30 detents -> %d, coast %d\n", turned, coast);
    CHECK(turned < -40 && coast <= -3 && coast >= -7);

    /* KD_VALUE: accelerates, never coasts; KD_PRECISE: 1:1 */
    kd_init(&k, 3, 3);
    k.mode = KD_VALUE;
    spin(&k, 30, 1, 20000, &t, &turned, &coast);
    CHECK(turned > 30 && coast == 0);
    k.mode = KD_PRECISE;
    spin(&k, 30, 1, 20000, &t, &turned, &coast);
    CHECK(turned == 30 && coast == 0);

    /* a touch (kd_stop) ends the coast at once */
    kd_init(&k, 2, 3);
    for (int i = 0; i < 20; i++) kd_turn(&k, 1, t += 20000);
    int got = 0;
    for (int64_t u = 16000; u < 200000; u += 16000) got += kd_tick(&k, t + u);
    kd_stop(&k);
    int after = 0;
    for (int64_t u = 200000; u < 1000000; u += 16000) after += kd_tick(&k, t + u);
    CHECK(after == 0);
    t += 1000000;

    /* reversing direction never carries the old speed */
    kd_init(&k, 3, 3);
    for (int i = 0; i < 20; i++) kd_turn(&k, 1, t += 15000);
    CHECK(kd_turn(&k, -1, t += 15000) == -1);

    printf(fails ? "knob: %d failures\n" : "knob: ok\n", fails);
    return fails != 0;
}
