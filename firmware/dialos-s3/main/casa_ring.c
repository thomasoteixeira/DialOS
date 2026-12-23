/*
 * The Casa ring (see casa_ring.h).
 *
 * Angles here: 0° at 12 o'clock, clockwise (LVGL's 0° is 3 o'clock). The
 * items share 300°, from 30° to 330°, so the back button has the top gap.
 */
#include "casa_ring.h"

#include <math.h>
#include <string.h>

#include "dial_bsp.h"
#include "dial_ui.h"

#define START 30.0f
#define SPAN 300.0f
#define GROUP_GAP 0.7f /* in item widths */

#define R_OUT 176  /* outer edge of the bars and their track */
#define R_MARK 180 /* focus mark of the bars */
#define BAR_MIN 5
#define BAR_MAX 33
#define SL_IN 132 /* slices (cards, docs/13 §1.4): inner radius */
#define SL_IN_SEL 126
#define SL_OUT 172
#define SL_OUT_SEL 178
#define SL_LABEL_R 152
#define K_W 4     /* collapsed: a line at the edge */
#define K_W_SEL 7
#define T_FULL 1000

static lv_obj_t *s_obj;
static ring_mode_t s_mode;
static ring_item_t s_it[RING_MAX];
static float s_a0[RING_MAX], s_a1[RING_MAX]; /* each item's whole sector, gaps between items included */
static int s_n, s_sel;
static lv_obj_t *s_icon[RING_SLICE_MAX], *s_val[RING_SLICE_MAX];
static int s_t = T_FULL; /* 0 collapsed .. 1000 open */
static bool s_pinned;    /* never collapses (the PIN's digits) */
static lv_timer_t *s_coll;
static void (*s_on_state)(void);

static int lerp(int a, int b, int t)
{
    return a + (b - a) * t / T_FULL;
}

static void polar(float r, float a, float *x, float *y)
{
    float t = a * (float)M_PI / 180.0f;
    *x = r * sinf(t);
    *y = -r * cosf(t);
}

static int lv_angle(float a)
{
    int v = (int)lroundf(a) + 270;
    return ((v % 360) + 360) % 360;
}

static void layout(void)
{
    float units = (float)s_n;
    for (int i = 1; i < s_n; i++) {
        if (s_it[i].group != s_it[i - 1].group) units += GROUP_GAP;
    }
    float u = s_n ? SPAN / units : SPAN;
    float a = START;
    for (int i = 0; i < s_n; i++) {
        if (i > 0 && s_it[i].group != s_it[i - 1].group) a += GROUP_GAP * u;
        s_a0[i] = a;
        s_a1[i] = a + u;
        a += u;
    }
}

static float pad_of(void)
{
    if (s_mode == RING_SLICES) return 1.2f;
    return s_n > 12 ? 0.9f : 1.4f;
}

static void draw_arc(lv_layer_t *layer, int cx, int cy, int r, int w, float a0, float a1, lv_color_t c, lv_opa_t opa)
{
    if (a1 - a0 < 0.5f) return;
    lv_draw_arc_dsc_t d;
    lv_draw_arc_dsc_init(&d);
    d.center.x = cx;
    d.center.y = cy;
    d.radius = (uint16_t)r;
    d.width = w;
    d.start_angle = (lv_value_precise_t)lv_angle(a0);
    d.end_angle = (lv_value_precise_t)lv_angle(a1);
    d.color = c;
    d.opa = opa;
    d.rounded = 0;
    lv_draw_arc(layer, &d);
}

static void draw_cb(lv_event_t *e)
{
    lv_layer_t *layer = lv_event_get_layer(e);
    lv_area_t co;
    lv_obj_get_coords(s_obj, &co);
    int cx = co.x1 + lv_area_get_width(&co) / 2, cy = co.y1 + lv_area_get_height(&co) / 2;
    float pad = pad_of();
    for (int i = 0; i < s_n; i++) {
        const ring_item_t *it = &s_it[i];
        float a0 = s_a0[i] + pad, a1 = s_a1[i] - pad;
        bool sel = i == s_sel;
        lv_color_t c = lv_color_hex(it->color);
        if (s_mode == RING_SLICES) {
            int r1 = lerp(R_OUT - 2, sel ? SL_OUT_SEL : SL_OUT, s_t);
            int r0 = lerp(R_OUT - 2 - (sel ? K_W_SEL : K_W), sel ? SL_IN_SEL : SL_IN, s_t);
            draw_arc(layer, cx, cy, r1, r1 - r0, a0, a1, c, sel ? 240 : (lv_opa_t)lerp(150, 56, s_t));
        } else if (s_mode == RING_BARS) {
            int h = BAR_MIN + (it->level > 100 ? 100 : it->level) * (BAR_MAX - BAR_MIN) / 100;
            h = lerp(sel ? K_W_SEL : K_W, h, s_t);
            if (s_t == T_FULL) draw_arc(layer, cx, cy, R_OUT, 4, a0, a1, lv_color_hex(0x1C2230), LV_OPA_COVER);
            draw_arc(layer, cx, cy, R_OUT, h, a0, a1, c, sel ? LV_OPA_COVER : it->on ? 150 : 90);
            if (sel && s_t == T_FULL) draw_arc(layer, cx, cy, R_MARK, 3, a0 + 0.3f, a1 - 0.3f, DIAL_COLOR_TEXT, LV_OPA_COVER);
        }
    }
}

/* Bounding box of item i's sector, for a partial redraw. */
static void invalidate_item(int i)
{
    if (!s_obj || i < 0 || i >= s_n) return;
    lv_area_t co;
    lv_obj_get_coords(s_obj, &co);
    int cx = co.x1 + lv_area_get_width(&co) / 2, cy = co.y1 + lv_area_get_height(&co) / 2;
    float rin = s_mode == RING_SLICES ? SL_IN - 2 : R_OUT - BAR_MAX - 2;
    float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
    for (float a = s_a0[i];; a += 4.0f) {
        if (a > s_a1[i]) a = s_a1[i];
        float r[2] = {rin, R_MARK + 1};
        for (int k = 0; k < 2; k++) {
            float x, y;
            polar(r[k], a, &x, &y);
            x0 = fminf(x0, x), y0 = fminf(y0, y), x1 = fmaxf(x1, x), y1 = fmaxf(y1, y);
        }
        if (a >= s_a1[i]) break;
    }
    lv_area_t ar = {(int32_t)(cx + x0) - 3, (int32_t)(cy + y0) - 3, (int32_t)(cx + x1) + 3, (int32_t)(cy + y1) + 3};
    lv_obj_invalidate_area(s_obj, &ar);
}

static void place_labels(void)
{
    for (int i = 0; i < RING_SLICE_MAX; i++) {
        bool show = s_mode == RING_SLICES && i < s_n && s_t == T_FULL;
        lv_obj_set_hidden(s_icon[i], !show);
        lv_obj_set_hidden(s_val[i], !show || !s_it[i].val[0]);
        if (!show) continue;
        float x, y;
        polar(SL_LABEL_R, (s_a0[i] + s_a1[i]) / 2, &x, &y);
        bool two = s_it[i].val[0] != 0;
        lv_label_set_text(s_icon[i], s_it[i].icon ? s_it[i].icon : "");
        lv_label_set_text(s_val[i], s_it[i].val);
        lv_color_t c = i == s_sel ? DIAL_COLOR_BG : lv_color_hex(s_it[i].color);
        lv_obj_set_style_text_color(s_icon[i], c, 0);
        lv_obj_set_style_text_color(s_val[i], c, 0);
        lv_obj_align(s_icon[i], LV_ALIGN_CENTER, (int32_t)x, (int32_t)y - (two ? 10 : 0));
        lv_obj_align(s_val[i], LV_ALIGN_CENTER, (int32_t)x, (int32_t)y + 12);
    }
}

/* ------------------------------------------------------------ collapse */

static void t_anim(void *var, int32_t v)
{
    if (!s_obj) return;
    bool ends = v == T_FULL || v == 0 || (s_t == T_FULL) || (s_t == 0);
    s_t = v;
    lv_obj_invalidate(s_obj);
    if (ends) place_labels();
    if (s_on_state) s_on_state();
}

static void animate_to(int to)
{
    lv_anim_delete(&s_t, t_anim);
    if (s_t == to) return;
    if (to > s_t && s_on_state) {
        s_t = s_t ? s_t : 1; /* leaving "collapsed" now: the band goes before the first frame */
        s_on_state();
    }
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, &s_t);
    lv_anim_set_exec_cb(&a, t_anim);
    lv_anim_set_values(&a, s_t, to);
    lv_anim_set_duration(&a, to > s_t ? 120 : 250);
    lv_anim_set_path_cb(&a, to > s_t ? lv_anim_path_ease_out : lv_anim_path_ease_in_out);
    lv_anim_start(&a);
}

static void coll_cb(lv_timer_t *t)
{
    lv_timer_pause(t);
    if (s_obj && !s_pinned && s_mode != RING_NONE) animate_to(0);
}

void ring_touch(void)
{
    if (!s_obj) return;
    animate_to(T_FULL);
    lv_timer_reset(s_coll);
    lv_timer_resume(s_coll);
}

int ring_amount(void)
{
    return s_t;
}

bool ring_open(void)
{
    return s_t == T_FULL;
}

bool ring_band(void)
{
    return s_t == 0;
}

void ring_set_pinned(bool on)
{
    s_pinned = on;
    if (on) ring_touch();
}

void ring_on_state(void (*cb)(void))
{
    s_on_state = cb;
}

static void delete_cb(lv_event_t *e)
{
    lv_anim_delete(&s_t, t_anim);
    if (s_coll) lv_timer_delete(s_coll);
    s_coll = NULL;
    s_obj = NULL;
    s_on_state = NULL;
}

lv_obj_t *ring_create(lv_obj_t *parent)
{
    s_obj = lv_obj_create(parent);
    lv_obj_remove_style_all(s_obj);
    lv_obj_set_size(s_obj, DIAL_LCD_W, DIAL_LCD_H);
    lv_obj_center(s_obj);
    lv_obj_set_scrollable(s_obj, false);
    lv_obj_set_clickable(s_obj, true);
    lv_obj_add_event_cb(s_obj, draw_cb, LV_EVENT_DRAW_MAIN, NULL);
    lv_obj_add_event_cb(s_obj, delete_cb, LV_EVENT_DELETE, NULL);
    s_t = T_FULL;
    s_pinned = false;
    s_coll = lv_timer_create(coll_cb, 2500, NULL); /* UI_RING_COLLAPSE_MS (ui.h) */
    for (int i = 0; i < RING_SLICE_MAX; i++) {
        s_icon[i] = lv_label_create(s_obj);
        lv_obj_set_style_text_font(s_icon[i], &dial_font_20, 0);
        s_val[i] = lv_label_create(s_obj);
        lv_obj_set_style_text_font(s_val[i], &dial_font_16, 0);
        lv_obj_set_hidden(s_icon[i], true);
        lv_obj_set_hidden(s_val[i], true);
    }
    s_n = s_sel = 0;
    s_mode = RING_NONE;
    return s_obj;
}

static bool same_item(const ring_item_t *a, const ring_item_t *b)
{
    return a->color == b->color && a->level == b->level && a->on == b->on && a->group == b->group &&
           a->icon == b->icon && !strcmp(a->val, b->val);
}

void ring_set(ring_mode_t mode, const ring_item_t *items, int n)
{
    if (!s_obj) return;
    if (n > RING_MAX) n = RING_MAX;
    if (mode == RING_SLICES && n > RING_SLICE_MAX) mode = RING_BARS;
    bool relayout = mode != s_mode || n != s_n;
    for (int i = 0; !relayout && i < n; i++) relayout = items[i].group != s_it[i].group;
    if (relayout) {
        s_mode = mode;
        s_n = n;
        memcpy(s_it, items, sizeof(ring_item_t) * n);
        if (s_sel >= n) s_sel = n ? n - 1 : 0;
        layout();
        place_labels();
        lv_obj_invalidate(s_obj);
        ring_touch(); /* another level: open, then collapse */
        return;
    }
    bool labels = false;
    for (int i = 0; i < n; i++) {
        if (same_item(&items[i], &s_it[i])) continue;
        s_it[i] = items[i];
        invalidate_item(i);
        labels = true;
    }
    if (labels && s_mode == RING_SLICES) place_labels();
}

void ring_set_sel(int sel)
{
    if (sel < 0) sel = 0;
    if (sel >= s_n) sel = s_n ? s_n - 1 : 0;
    if (sel == s_sel) return;
    invalidate_item(s_sel);
    s_sel = sel;
    invalidate_item(s_sel);
    if (s_mode == RING_SLICES) place_labels();
}

int ring_sel(void)
{
    return s_sel;
}

int ring_count(void)
{
    return s_n;
}

int ring_inner(void)
{
    return s_mode == RING_SLICES ? SL_IN - 4 : R_OUT - BAR_MAX - 6; /* open: the hit test's centre */
}

int ring_hit(const lv_point_t *p)
{
    if (!s_obj) return RING_HIT_NONE;
    lv_area_t co;
    lv_obj_get_coords(s_obj, &co);
    float dx = (float)(p->x - (co.x1 + lv_area_get_width(&co) / 2));
    float dy = (float)(p->y - (co.y1 + lv_area_get_height(&co) / 2));
    float r = sqrtf(dx * dx + dy * dy);
    if (s_mode == RING_NONE || r < (float)ring_inner()) return RING_HIT_CENTER;
    float a = atan2f(dx, -dy) * 180.0f / (float)M_PI;
    if (a < 0) a += 360.0f;
    for (int i = 0; i < s_n; i++) {
        if (a >= s_a0[i] && a < s_a1[i]) return i;
    }
    /* inside a group gap: the nearest item */
    int best = RING_HIT_NONE;
    float bd = 6.0f;
    for (int i = 0; i < s_n; i++) {
        float d = fminf(fabsf(a - s_a0[i]), fabsf(a - s_a1[i]));
        if (d < bd) bd = d, best = i;
    }
    return best;
}
