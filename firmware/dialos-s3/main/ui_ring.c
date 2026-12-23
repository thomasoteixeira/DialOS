/*
 * Ring menus: the DialOS pattern for app menus and sub-menus.
 *
 * The choices are square-ended segments around the border (the top stays free
 * for the back button), like the Interferência bars; the knob moves the focus
 * and the focused segment grows inward. The centre shows the focused choice:
 * a launcher-style gradient circle with its icon, the name and one short line.
 * Tap the centre (or a segment) to open it.
 */
#include <math.h>
#include <string.h>

#include "ui.h"


/* ------------------------------------------------------------ segments */

void ui_ring_angles(int i, int n, int *a0, int *a1)
{
    int gap = n > 12 ? 1 : 2;
    *a0 = (UI_RING_START + i * UI_RING_SPAN / n + gap) % 360;
    *a1 = (UI_RING_START + (i + 1) * UI_RING_SPAN / n - gap) % 360;
}

lv_obj_t *ui_ring_seg(lv_obj_t *parent, int i, int n, int width, lv_color_t c, lv_opa_t opa)
{
    lv_obj_t *a = lv_arc_create(parent);
    lv_obj_set_size(a, UI_RING_SIZE, UI_RING_SIZE);
    lv_obj_center(a);
    lv_obj_remove_style(a, NULL, LV_PART_KNOB);
    lv_obj_set_clickable(a, false);
    lv_obj_set_style_arc_opa(a, LV_OPA_TRANSP, LV_PART_INDICATOR);
    lv_obj_set_style_arc_rounded(a, false, LV_PART_MAIN);
    int a0, a1;
    ui_ring_angles(i, n, &a0, &a1);
    lv_arc_set_bg_angles(a, a0, a1);
    ui_ring_seg_style(a, width, c, opa);
    return a;
}

void ui_ring_seg_style(lv_obj_t *seg, int width, lv_color_t c, lv_opa_t opa)
{
    lv_obj_set_style_arc_width(seg, width, LV_PART_MAIN);
    lv_obj_set_style_arc_color(seg, c, LV_PART_MAIN);
    lv_obj_set_style_arc_opa(seg, opa, LV_PART_MAIN);
}

int ui_ring_hit(lv_obj_t *obj, int n)
{
    lv_indev_t *in = lv_indev_active();
    if (!in || n <= 0) return -1;
    lv_point_t p;
    lv_indev_get_point(in, &p);
    lv_area_t a;
    lv_obj_get_coords(obj, &a);
    float dx = p.x - (a.x1 + a.x2) / 2.0f, dy = p.y - (a.y1 + a.y2) / 2.0f;
    if (dx * dx + dy * dy < 120.0f * 120.0f) return -1; /* the centre */
    int deg = (int)lroundf(atan2f(dy, dx) * 180.0f / (float)M_PI); /* 0 = 3 o'clock, clockwise */
    int rel = ((deg - UI_RING_START) % 360 + 360) % 360;
    if (rel >= UI_RING_SPAN) return -1; /* the gap at the top */
    return rel * n / UI_RING_SPAN;
}

/* ------------------------------------------------------------ hero circle */

lv_obj_t *ui_hero(lv_obj_t *parent, int size, uint32_t color, const lv_font_t *font, const char *icon)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_set_size(o, size, size);
    lv_obj_set_style_radius(o, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_grad_dir(o, LV_GRAD_DIR_VER, 0);
    lv_obj_set_style_shadow_width(o, 32, 0);
    lv_obj_set_style_shadow_opa(o, LV_OPA_40, 0);
    lv_obj_set_scrollable(o, false);
    lv_obj_t *l = ui_label(o, font, lv_color_white(), icon);
    lv_obj_center(l);
    ui_hero_set(o, color, NULL);
    return o;
}

void ui_hero_set(lv_obj_t *hero, uint32_t color, const char *icon)
{
    lv_color_t c = lv_color_hex(color);
    lv_obj_set_style_bg_color(hero, c, 0);
    lv_obj_set_style_bg_grad_color(hero, lv_color_darken(c, LV_OPA_40), 0);
    lv_obj_set_style_shadow_color(hero, c, 0);
    if (icon) lv_label_set_text(lv_obj_get_child(hero, 0), icon);
}

lv_obj_t *ui_round_button(lv_obj_t *parent, int size, const lv_font_t *font, const char *icon)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_set_size(o, size, size);
    lv_obj_set_style_radius(o, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(o, DIAL_COLOR_SURFACE, 0);
    lv_obj_set_style_bg_color(o, lv_color_hex(0x252C38), LV_STATE_PRESSED);
    lv_obj_set_clickable(o, true);
    lv_obj_set_scrollable(o, false);
    lv_obj_t *l = ui_label(o, font, DIAL_COLOR_MUTED, icon);
    lv_obj_center(l);
    return o;
}

/* ------------------------------------------------------------ the menu */

/* Card geometry (docs/13 §1.4): radii of a card open and collapsed, plain and focused. */
#define C_IN 132
#define C_OUT 172
#define CF_IN 126
#define CF_OUT 178
#define K_IN 170 /* collapsed: a line at the edge */
#define K_OUT 174
#define KF_IN 167
#define ICON_R 152
#define T_FULL 1000
#define OPEN_MS 120
#define CLOSE_MS 250
#define PAD_DEG 1.2f

static int lerp(int a, int b, int t)
{
    return a + (b - a) * t / T_FULL;
}

/* LVGL arc angle of a point at `deg` from 12 o'clock, clockwise. */
static int lv_deg(float deg)
{
    int v = (int)lroundf(deg) + 270;
    return ((v % 360) + 360) % 360;
}

static void card_span(const ui_ring_menu_t *m, int i, float *a0, float *a1)
{
    float u = 300.0f / m->n;
    *a0 = 30.0f + i * u + PAD_DEG;
    *a1 = 30.0f + (i + 1) * u - PAD_DEG;
}

static void draw_cb(lv_event_t *e)
{
    ui_ring_menu_t *m = lv_event_get_user_data(e);
    lv_layer_t *layer = lv_event_get_layer(e);
    lv_area_t co;
    lv_obj_get_coords(m->root, &co);
    for (int i = 0; i < m->n; i++) {
        bool f = i == m->focus;
        int r0 = lerp(f ? KF_IN : K_IN, f ? CF_IN : C_IN, m->t);
        int r1 = lerp(K_OUT, f ? CF_OUT : C_OUT, m->t);
        float a0, a1;
        card_span(m, i, &a0, &a1);
        lv_draw_arc_dsc_t d;
        lv_draw_arc_dsc_init(&d);
        d.center.x = co.x1 + 180;
        d.center.y = co.y1 + 180;
        d.radius = (uint16_t)r1;
        d.width = r1 - r0;
        d.start_angle = lv_deg(a0);
        d.end_angle = lv_deg(a1);
        d.color = lv_color_hex(m->items[i].color);
        /* open: the focused card full, the others a tint; collapsed: lines */
        d.opa = f ? LV_OPA_COVER : (lv_opa_t)lerp(LV_OPA_50, 60, m->t);
        lv_draw_arc(layer, &d);
    }
}

static void place_icons(ui_ring_menu_t *m)
{
    bool show = m->t >= T_FULL;
    for (int i = 0; i < m->n; i++) {
        lv_obj_t *l = m->icon[i];
        lv_obj_set_hidden(l, !show);
        if (!show) continue;
        float a0, a1;
        card_span(m, i, &a0, &a1);
        float t = (a0 + a1) / 2 * (float)M_PI / 180.0f;
        bool f = i == m->focus;
        /* only what changed: a step restyles two icons, not all of them */
        ui_text_color(l, f ? DIAL_COLOR_BG : lv_color_hex(m->items[i].color));
        int32_t x = (int32_t)lroundf(ICON_R * sinf(t)), y = (int32_t)lroundf(-ICON_R * cosf(t));
        if (lv_obj_get_style_x(l, 0) != x || lv_obj_get_style_y(l, 0) != y) lv_obj_align(l, LV_ALIGN_CENTER, x, y);
    }
    /* the band below the centre: only with the ring collapsed */
    lv_obj_set_hidden(m->status_row, m->t > 0 || !m->status_on);
}

static void t_anim(void *var, int32_t v)
{
    ui_ring_menu_t *m = var;
    if (!m->root) return;
    m->t = v;
    lv_obj_invalidate(m->root);
    lv_obj_set_hidden(m->status_row, v > 0 || !m->status_on);
    if (v == T_FULL || v == 0) place_icons(m);
}

static void animate_to(ui_ring_menu_t *m, int to)
{
    lv_anim_delete(m, t_anim);
    if (m->t == to) {
        place_icons(m);
        return;
    }
    if (to < m->t) { /* collapsing: icons go at once (no opacity animation) */
        for (int i = 0; i < m->n; i++) lv_obj_set_hidden(m->icon[i], true);
    } else {
        lv_obj_set_hidden(m->status_row, true);
    }
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, m);
    lv_anim_set_exec_cb(&a, t_anim);
    lv_anim_set_values(&a, m->t, to);
    lv_anim_set_duration(&a, to > m->t ? OPEN_MS : CLOSE_MS);
    lv_anim_set_path_cb(&a, to > m->t ? lv_anim_path_ease_out : lv_anim_path_ease_in_out);
    lv_anim_start(&a);
}

static void collapse_cb(lv_timer_t *tm)
{
    ui_ring_menu_t *m = lv_timer_get_user_data(tm);
    lv_timer_pause(tm);
    if (!m->root) return;
    animate_to(m, 0);
}

/* Any input on the menu: open now, collapse after UI_RING_COLLAPSE_MS. */
static void touch_menu(ui_ring_menu_t *m)
{
    if (!m->root || !m->collapse) return;
    animate_to(m, T_FULL);
    lv_timer_reset(m->collapse);
    lv_timer_resume(m->collapse);
}

static void paint(ui_ring_menu_t *m)
{
    lv_obj_invalidate(m->root);
    place_icons(m);
    const ui_ring_item_t *it = &m->items[m->focus];
    ui_hero_set(m->hero, it->color, it->icon);
    /* a long name steps down to the body font before it gets "…" */
    lv_point_t sz;
    lv_text_get_size(&sz, it->name, &dial_font_28, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    ui_text_font(m->title, sz.x > 212 ? &dial_font_20 : &dial_font_28);
    if (strcmp(lv_label_get_text(m->title), it->name)) lv_label_set_text(m->title, it->name);
    if (lv_label_get_text(m->sub)[0]) lv_label_set_text(m->sub, "");
    ui_text_color(m->sub, DIAL_COLOR_MUTED);
}

static void open_focused(ui_ring_menu_t *m)
{
    dial_haptic_play(DIAL_HAPTIC_CLICK);
    if (m->gear_at >= 0 && m->focus == m->gear_at) {
        if (m->on_gear) m->on_gear();
    } else if (m->on_open) {
        m->on_open(m->focus);
    }
}

static void tap_cb(lv_event_t *e)
{
    ui_ring_menu_t *m = lv_event_get_user_data(e);
    int i = ui_ring_hit(m->root, m->n);
    bool collapsed = m->t < T_FULL;
    touch_menu(m);
    if (i >= 0 && collapsed) {
        /* a card of a collapsed ring: open the ring on it, do not act (docs/13 §1.3) */
        if (i != m->focus) ui_ring_menu_focus(m, i);
        dial_haptic_play(DIAL_HAPTIC_TICK);
        return;
    }
    if (i >= 0 && i != m->focus) ui_ring_menu_focus(m, i);
    open_focused(m);
}

/* The apps may clear their ui_ring_menu_t before the view is deleted: the
   timer goes with the root object whatever the struct holds by then. */
static void delete_cb(lv_event_t *e)
{
    ui_ring_menu_t *m = lv_event_get_user_data(e);
    lv_anim_delete(m, t_anim);
    if (m->root == lv_event_get_target(e)) {
        m->collapse = NULL;
        m->root = NULL;
    }
}

static void delete_timer_cb(lv_event_t *e)
{
    lv_timer_delete(lv_event_get_user_data(e));
}

void ui_ring_menu(ui_ring_menu_t *m, lv_obj_t *parent, const ui_ring_item_t *items, int n, int focus,
                  void (*on_open)(int i), void (*on_gear)(void))
{
    memset(m, 0, sizeof(*m));
    if (n > UI_RING_MAX - 1) n = UI_RING_MAX - 1;
    memcpy(m->items, items, n * sizeof(*items));
    m->gear_at = -1;
    if (on_gear) { /* the options are the last card */
        m->items[n] = (ui_ring_item_t){DIAL_ICON_SETTINGS, "Opções", 0x8A94A6};
        m->gear_at = n++;
    }
    m->n = n;
    m->focus = focus < 0 ? 0 : focus >= n ? n - 1 : focus;
    m->on_open = on_open;
    m->on_gear = on_gear;
    m->t = T_FULL; /* opens open: shows where the choices are, then gets out of the way */
    lv_obj_t *r = lv_obj_create(parent);
    lv_obj_remove_style_all(r);
    lv_obj_set_size(r, 360, 360);
    lv_obj_center(r);
    lv_obj_set_scrollable(r, false);
    lv_obj_set_clickable(r, true);
    lv_obj_add_event_cb(r, tap_cb, LV_EVENT_SHORT_CLICKED, m);
    lv_obj_add_event_cb(r, draw_cb, LV_EVENT_DRAW_MAIN, m);
    lv_obj_add_event_cb(r, delete_cb, LV_EVENT_DELETE, m);
    m->root = r;
    for (int i = 0; i < n; i++) {
        m->icon[i] = ui_label(r, &dial_icons_22, DIAL_COLOR_BG, m->items[i].icon);
        lv_obj_set_clickable(m->icon[i], false);
    }
    /* the centre (docs/13 §1.5): hero, title and one line inside r 124 */
    m->hero = ui_hero(r, 116, m->items[m->focus].color, &dial_icons_56, m->items[m->focus].icon);
    lv_obj_set_clickable(m->hero, false);
    lv_obj_align(m->hero, LV_ALIGN_CENTER, 0, -40);
    m->title = ui_label(r, &dial_font_28, DIAL_COLOR_TEXT, "");
    lv_obj_set_size(m->title, 216, 34);
    ui_marquee(m->title); /* "..." past the width, then it scrolls */
    lv_obj_align(m->title, LV_ALIGN_CENTER, 0, 40);
    m->sub = ui_label(r, &dial_font_16, DIAL_COLOR_MUTED, "");
    lv_obj_set_size(m->sub, 184, 20); /* one line, "…" past it, then it scrolls */
    ui_marquee(m->sub);
    lv_obj_align(m->sub, LV_ALIGN_CENTER, 0, 72);
    /* status: a dot and a few words in the band, shown with the ring collapsed */
    lv_obj_t *st = lv_obj_create(r);
    lv_obj_remove_style_all(st);
    lv_obj_set_size(st, UI_BAND_W, 22);
    lv_obj_align(st, LV_ALIGN_CENTER, 0, UI_BAND_Y);
    lv_obj_set_flex_flow(st, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(st, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(st, 8, 0);
    lv_obj_set_clickable(st, false);
    m->dot = lv_obj_create(st);
    lv_obj_remove_style_all(m->dot);
    lv_obj_set_size(m->dot, 10, 10);
    lv_obj_set_style_radius(m->dot, 5, 0);
    lv_obj_set_style_bg_opa(m->dot, LV_OPA_COVER, 0);
    m->status = ui_label(st, &dial_font_16, DIAL_COLOR_MUTED, "");
    lv_label_set_long_mode(m->status, LV_LABEL_LONG_MODE_DOTS);
    m->status_row = st;
    lv_obj_set_hidden(st, true);
    m->collapse = lv_timer_create(collapse_cb, UI_RING_COLLAPSE_MS, m);
    lv_obj_add_event_cb(r, delete_timer_cb, LV_EVENT_DELETE, m->collapse);
    paint(m);
}

void ui_ring_menu_focus(ui_ring_menu_t *m, int i)
{
    if (!m->root || i < 0 || i >= m->n || i == m->focus) return;
    m->focus = i;
    paint(m);
}

bool ui_ring_menu_knob(ui_ring_menu_t *m, int steps)
{
    if (!m->root) return false;
    touch_menu(m); /* a step on a collapsed ring opens it and still moves */
    int f = m->focus + steps;
    if (f < 0) f = 0;
    if (f >= m->n) f = m->n - 1;
    if (f == m->focus) return false;
    ui_ring_menu_focus(m, f);
    dial_haptic_play(DIAL_HAPTIC_TICK);
    return true;
}

void ui_ring_menu_set_color(ui_ring_menu_t *m, int i, uint32_t color)
{
    if (!m->root || i < 0 || i >= m->n || m->items[i].color == color) return;
    m->items[i].color = color;
    lv_obj_invalidate(m->root);
    if (m->t >= T_FULL) place_icons(m);
    if (i == m->focus) ui_hero_set(m->hero, color, NULL);
}

bool ui_ring_menu_on_gear(const ui_ring_menu_t *m)
{
    return m->root && m->gear_at >= 0 && m->focus == m->gear_at;
}

void ui_ring_menu_sub(ui_ring_menu_t *m, const char *text, lv_color_t c)
{
    if (!m->root) return;
    if (strcmp(lv_label_get_text(m->sub), text ? text : "")) lv_label_set_text(m->sub, text ? text : "");
    ui_text_color(m->sub, c);
}

static void status_set(ui_ring_menu_t *m, const lv_color_t *dot, const char *text)
{
    if (!m->root) return;
    m->status_on = text && text[0];
    lv_obj_set_hidden(m->status_row, m->t > 0 || !m->status_on);
    if (!m->status_on) return;
    lv_obj_set_hidden(m->dot, !dot);
    if (dot) lv_obj_set_style_bg_color(m->dot, *dot, 0);
    int room = dot ? UI_BAND_W - 18 : UI_BAND_W;
    if (!strcmp(lv_label_get_text(m->status), text) && lv_obj_get_width(m->status) <= room) return;
    /* one line: as wide as the text, at most the band (minus the dot); "…" past it */
    lv_point_t sz;
    lv_text_get_size(&sz, text, &dial_font_16, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    lv_obj_set_size(m->status, sz.x < room ? sz.x + 1 : room, sz.y); /* fixed height: "…" */
    lv_label_set_text(m->status, text);
}

void ui_ring_menu_status(ui_ring_menu_t *m, lv_color_t dot, const char *text)
{
    status_set(m, &dot, text);
}

void ui_ring_menu_status_text(ui_ring_menu_t *m, const char *text)
{
    status_set(m, NULL, text);
}

/* ------------------------------------------------------------ reading block */

static lv_obj_t *fade(lv_obj_t *parent, int y, bool top)
{
    lv_obj_t *f = lv_obj_create(parent);
    lv_obj_remove_style_all(f);
    lv_obj_set_size(f, UI_READ_W + 20, 24);
    lv_obj_align(f, LV_ALIGN_CENTER, 0, y);
    lv_obj_set_style_bg_opa(f, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(f, DIAL_COLOR_BG, 0);
    lv_obj_set_style_bg_grad_color(f, DIAL_COLOR_BG, 0);
    lv_obj_set_style_bg_main_opa(f, top ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
    lv_obj_set_style_bg_grad_opa(f, top ? LV_OPA_TRANSP : LV_OPA_COVER, 0);
    lv_obj_set_style_bg_grad_dir(f, LV_GRAD_DIR_VER, 0);
    lv_obj_set_clickable(f, false);
    return f;
}

lv_obj_t *ui_reading(lv_obj_t *parent, int pad_row)
{
    /* from under the back button (y -112) to near the bottom (y +132): the
       circle is at least 214 px wide there; the text fades at both ends */
    lv_obj_t *l = lv_obj_create(parent);
    lv_obj_remove_style_all(l);
    lv_obj_set_size(l, UI_READ_W, 244);
    lv_obj_align(l, LV_ALIGN_CENTER, 0, 10);
    lv_obj_set_flex_flow(l, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(l, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(l, pad_row, 0);
    lv_obj_set_style_pad_ver(l, 16, 0);
    lv_obj_set_scrollbar_mode(l, LV_SCROLLBAR_MODE_OFF);
    lv_obj_set_scroll_dir(l, LV_DIR_VER);
    fade(parent, 10 - 122 + 12, true);
    fade(parent, 10 + 122 - 12, false);
    return l;
}

void ui_reading_end(lv_obj_t *l)
{
    lv_obj_t *pad = lv_obj_create(l); /* the last line can scroll up past the bottom fade */
    lv_obj_remove_style_all(pad);
    lv_obj_set_size(pad, 10, 60);
}
