/*
 * The ring of the Casa app: items around the edge of the round screen, the
 * gap at the top left for the back button (docs/10 §1).
 *
 *   RING_BARS    one thin segment per item, its height is `level` (like the
 *                ZProbe channels); groups are split by a wider gap
 *   RING_SLICES  big wedges with an icon and a short value (≤ 12 items)
 *   RING_NONE    draws nothing (an editor is on screen), still takes taps
 *
 * One object draws every segment itself (LV_EVENT_DRAW_MAIN) and a focus
 * change only invalidates the two segments involved, so a knob step does not
 * redraw the screen. Taps are reported by position: ring_hit().
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>

#include "lvgl.h"

#define RING_MAX 48
#define RING_SLICE_MAX 12

typedef enum { RING_NONE, RING_BARS, RING_SLICES } ring_mode_t;

typedef struct {
    uint32_t color;
    uint8_t level;    /* bars: 0..100 */
    bool on;          /* bars: off items are dimmer */
    uint8_t group;    /* bars: a change of group leaves a wider gap */
    const char *icon; /* slices: glyph in dial_font_20 (or a short text) */
    char val[8];      /* slices: small text under the icon */
} ring_item_t;

lv_obj_t *ring_create(lv_obj_t *parent);
/* Replace the items (relayout only when the count, groups or mode change). */
void ring_set(ring_mode_t mode, const ring_item_t *items, int n);
void ring_set_sel(int sel);
int ring_sel(void);
int ring_count(void);
/* Screen point -> item index, RING_HIT_CENTER or RING_HIT_NONE (the top gap). */
#define RING_HIT_CENTER (-1)
#define RING_HIT_NONE (-2)
int ring_hit(const lv_point_t *p);
/* Inner radius of the open ring (the hit test's centre). The content keeps to
   the core, r <= RING_CORE (docs/13 §1.5). */
int ring_inner(void);
#define RING_CORE 124

/* Collapse (docs/13 §1.4): the ring opens on input and becomes a line 2.5 s
   later. ring_touch() = input (open now, restart the delay). */
void ring_touch(void);
bool ring_open(void); /* fully open: a tap on an item acts */
int ring_amount(void); /* 0 collapsed .. 1000 open (animating in between) */
bool ring_band(void); /* fully collapsed: the centre band (hint) shows */
void ring_set_pinned(bool on);     /* never collapse (the PIN) */
void ring_on_state(void (*cb)(void)); /* called on every change of the open amount */
