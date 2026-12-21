#include "palm_learn.h"

#include <stdio.h>
#include <string.h>

bool palm_sig_match(const palm_sig_t *g, const uint8_t *d)
{
    if (g->reg >= PALM_RAW) return false;
    uint8_t v = d[g->reg];
    switch (g->op) {
    case PALM_GE: return v >= g->val;
    case PALM_LE: return v <= g->val;
    case PALM_EQ: return v == g->val;
    default: return false;
    }
}

static int hits(const uint8_t (*s)[PALM_RAW], int n, const palm_sig_t *g)
{
    int k = 0;
    for (int i = 0; i < n; i++) k += palm_sig_match(g, s[i]);
    return k;
}

int palm_learn(const uint8_t (*palm)[PALM_RAW], int np, const uint8_t (*other)[PALM_RAW], int no, palm_sig_t *out)
{
    palm_sig_t best = {0};
    int best_h = 0;
    memset(out, 0, sizeof(*out));
    if (np < PALM_MIN_SAMPLES || no < PALM_MIN_SAMPLES) return 0;
    int need = (np * PALM_MIN_HIT + 99) / 100;
    for (int r = 0; r < PALM_RAW; r++) {
        if (r >= 3 && r <= 6) continue; /* coordinates */
        bool seen[256] = {false};
        int lo = 255, hi = 0;
        for (int i = 0; i < no; i++) {
            uint8_t v = other[i][r];
            seen[v] = true;
            if (v < lo) lo = v;
            if (v > hi) hi = v;
        }
        palm_sig_t c[4];
        int nc = 0;
        if (hi < 255) { /* above everything else; one step of margin when it costs nothing */
            c[nc++] = (palm_sig_t){r, PALM_GE, (uint8_t)(hi + 1)};
            if (hi < 254) c[nc++] = (palm_sig_t){r, PALM_GE, (uint8_t)(hi + 2)};
        }
        if (lo > 0) {
            c[nc++] = (palm_sig_t){r, PALM_LE, (uint8_t)(lo - 1)};
            if (lo > 1) c[nc++] = (palm_sig_t){r, PALM_LE, (uint8_t)(lo - 2)};
        }
        /* margins first: the wider one wins a tie */
        for (int i = nc - 1; i >= 0; i--) {
            int h = hits(palm, np, &c[i]);
            if (h >= need && h > best_h) best = c[i], best_h = h;
        }
        int cnt[256] = {0};
        for (int i = 0; i < np; i++) cnt[palm[i][r]]++;
        for (int v = 0; v < 256; v++)
            if (!seen[v] && cnt[v] >= need && cnt[v] > best_h) best = (palm_sig_t){r, PALM_EQ, (uint8_t)v}, best_h = cnt[v];
    }
    if (!best_h) return 0;
    *out = best;
    return best_h * 100 / np;
}

void palm_sig_text(const palm_sig_t *g, char *out, size_t n)
{
    static const char *const op[] = {"-", ">=", "<=", "=="};
    if (g->op == PALM_OFF || g->op > PALM_EQ) snprintf(out, n, "nenhuma");
    else snprintf(out, n, "0x%02X %s %u", g->reg, op[g->op], g->val);
}

void palm_ranges(const uint8_t (*palm)[PALM_RAW], int np, const uint8_t (*other)[PALM_RAW], int no, char *out,
                 size_t n)
{
    size_t p = 0;
    out[0] = 0;
    for (int r = 0; r < PALM_RAW && p < n; r++) {
        int ol = 255, oh = 0, pl = 255, ph = 0;
        for (int i = 0; i < no; i++) {
            if (other[i][r] < ol) ol = other[i][r];
            if (other[i][r] > oh) oh = other[i][r];
        }
        for (int i = 0; i < np; i++) {
            if (palm[i][r] < pl) pl = palm[i][r];
            if (palm[i][r] > ph) ph = palm[i][r];
        }
        if (!no) ol = oh = 0;
        if (!np) pl = ph = 0;
        int w = snprintf(out + p, n - p, "%X:%d-%d/%d-%d ", r, ol, oh, pl, ph);
        if (w < 0) break;
        p += (size_t)w;
    }
}
