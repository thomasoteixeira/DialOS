#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "palm_learn.h"

static uint8_t P[200][PALM_RAW], O[300][PALM_RAW];

static void base(void)
{
    memset(P, 0, sizeof(P));
    memset(O, 0, sizeof(O));
    for (int i = 0; i < 300; i++) { /* idle, then a finger moving around */
        if (i >= 100) {
            O[i][2] = 1;
            O[i][3] = (uint8_t)(i % 2);
            O[i][4] = (uint8_t)(i * 7);
            O[i][6] = (uint8_t)(i * 3);
            O[i][1] = (uint8_t)(i % 3 == 0 ? 0x05 : 0); /* tap gesture now and then */
        }
    }
}

int main(void)
{
    palm_sig_t g;
    char t[600];

    /* 1. the palm sets a register no finger ever does */
    base();
    for (int i = 0; i < 200; i++) {
        P[i][2] = 1;
        P[i][4] = 180;
        P[i][9] = (uint8_t)(i < 20 ? 0 : 40 + i % 10); /* 90 % of the samples */
    }
    int h = palm_learn(P, 200, O, 300, &g);
    palm_sig_text(&g, t, sizeof(t));
    printf("1: %d%% %s\n", h, t);
    assert(h == 90 && g.reg == 9 && g.op == PALM_GE && g.val == 2);

    /* 2. a value of its own (gesture 0x0C under the palm) */
    base();
    for (int i = 0; i < 200; i++) P[i][1] = 0x0C;
    h = palm_learn(P, 200, O, 300, &g);
    palm_sig_text(&g, t, sizeof(t));
    printf("2: %d%% %s\n", h, t);
    assert(h == 100 && g.reg == 1 && palm_sig_match(&g, P[0]));
    for (int i = 0; i < 300; i++) assert(!palm_sig_match(&g, O[i]));

    /* 3. the palm looks like a finger or nothing: no signature */
    base();
    for (int i = 0; i < 200; i++) P[i][2] = (uint8_t)(i % 2), P[i][4] = 90;
    h = palm_learn(P, 200, O, 300, &g);
    printf("3: %d%%\n", h);
    assert(h == 0 && g.op == PALM_OFF);

    /* 4. coordinates alone never count */
    base();
    for (int i = 0; i < 200; i++) P[i][3] = 0x0F;
    assert(palm_learn(P, 200, O, 300, &g) == 0);

    /* 5. too few samples */
    base();
    for (int i = 0; i < 200; i++) P[i][9] = 50;
    assert(palm_learn(P, 10, O, 300, &g) == 0);

    /* 6. caught too rarely (< 60 %) */
    base();
    for (int i = 0; i < 200; i++) P[i][9] = (uint8_t)(i < 100 ? 50 : 0);
    assert(palm_learn(P, 200, O, 300, &g) == 0);

    palm_ranges(P, 200, O, 300, t, sizeof(t));
    printf("ranges: %s\n", t);
    puts("palm: ok");
    return 0;
}
