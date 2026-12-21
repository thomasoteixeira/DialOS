/*
 * Palm cover: learning the signature (pure C, host tests in tests/palm).
 * The touch controller reports one point, so a palm is told apart by one raw
 * register (0x00..0x0F) whose values under the palm never show up with the
 * screen untouched or under a finger. The coordinates (0x03..0x06) are left
 * out: a finger can be anywhere.
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define PALM_RAW 18 /* = DIAL_TOUCH_RAW: 16 registers + movement + distance */
#define PALM_MIN_SAMPLES 20
#define PALM_MIN_HIT 60 /* % of the palm samples the signature must catch */
enum { PALM_OFF, PALM_GE, PALM_LE, PALM_EQ }; /* same values as DIAL_PALM_* */
typedef struct {
    uint8_t reg, op, val;
} palm_sig_t;

/* The signature catching most palm samples and none of the others. Returns the
 * % of palm samples it catches (>= PALM_MIN_HIT), or 0 with out->op = PALM_OFF. */
int palm_learn(const uint8_t (*palm)[PALM_RAW], int np, const uint8_t (*other)[PALM_RAW], int no, palm_sig_t *out);
bool palm_sig_match(const palm_sig_t *g, const uint8_t *d);
/* "0x01 >= 12" */
void palm_sig_text(const palm_sig_t *g, char *out, size_t n);
/* per register: "r:min-max/min-max " (others / palm), to tune by hand */
void palm_ranges(const uint8_t (*palm)[PALM_RAW], int np, const uint8_t (*other)[PALM_RAW], int no, char *out,
                 size_t n);
