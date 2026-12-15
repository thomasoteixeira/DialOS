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

#define SEG_BASE 8
#define SEG_FOCUS 30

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

static void width_anim(void *obj, int32_t v)
{
    lv_obj_set_style_arc_width(obj, v, LV_PART_MAIN);
}

static void grow(lv_obj_t *seg, int to)
{
    lv_anim_delete(seg, width_anim);
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, seg);
    lv_anim_set_exec_cb(&a, width_anim);
    lv_anim_set_values(&a, lv_obj_get_style_arc_width(seg, LV_PART_MAIN), to);
    lv_anim_set_duration(&a, 140);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_start(&a);
}

static void paint(ui_ring_menu_t *m, bool animate)
{
    for (int i = 0; i < m->n; i++) {
        bool f = i == m->focus;
        lv_color_t c = lv_color_hex(m->items[i].color);
        lv_obj_set_style_arc_color(m->seg[i], c, LV_PART_MAIN);
        lv_obj_set_style_arc_opa(m->seg[i], f ? LV_OPA_COVER : LV_OPA_50, LV_PART_MAIN);
        if (animate) grow(m->seg[i], f ? SEG_FOCUS : SEG_BASE);
        else lv_obj_set_style_arc_width(m->seg[i], f ? SEG_FOCUS : SEG_BASE, LV_PART_MAIN);
    }
    const ui_ring_item_t *it = &m->items[m->focus];
    ui_hero_set(m->hero, it->color, it->icon);
    lv_label_set_text(m->title, it->name);
    lv_label_set_text(m->sub, "");
    lv_obj_set_style_text_color(m->sub, DIAL_COLOR_MUTED, 0);
}

static void tap_cb(lv_event_t *e)
{
    ui_ring_menu_t *m = lv_event_get_user_data(e);
    int i = ui_ring_hit(m->root, m->n);
    if (i >= 0 && i != m->focus) ui_ring_menu_focus(m, i);
    dial_haptic_play(DIAL_HAPTIC_CLICK);
    if (m->on_open) m->on_open(m->focus);
}

static void gear_cb(lv_event_t *e)
{
    ui_ring_menu_t *m = lv_event_get_user_data(e);
    dial_haptic_play(DIAL_HAPTIC_CLICK);
    if (m->on_gear) m->on_gear();
}

void ui_ring_menu(ui_ring_menu_t *m, lv_obj_t *parent, const ui_ring_item_t *items, int n, int focus,
                  void (*on_open)(int i), void (*on_gear)(void))
{
    memset(m, 0, sizeof(*m));
    if (n > UI_RING_MAX) n = UI_RING_MAX;
    m->items = items;
    m->n = n;
    m->focus = focus < 0 ? 0 : focus >= n ? n - 1 : focus;
    m->on_open = on_open;
    m->on_gear = on_gear;
    lv_obj_t *r = lv_obj_create(parent);
    lv_obj_remove_style_all(r);
    lv_obj_set_size(r, 360, 360);
    lv_obj_center(r);
    lv_obj_set_scrollable(r, false);
    lv_obj_set_clickable(r, true);
    lv_obj_add_event_cb(r, tap_cb, LV_EVENT_SHORT_CLICKED, m);
    m->root = r;
    for (int i = 0; i < n; i++) m->seg[i] = ui_ring_seg(r, i, n, SEG_BASE, lv_color_hex(items[i].color), LV_OPA_50);
    m->hero = ui_hero(r, 116, items[m->focus].color, &dial_icons_56, items[m->focus].icon);
    lv_obj_set_clickable(m->hero, false);
    lv_obj_align(m->hero, LV_ALIGN_CENTER, 0, -36);
    m->title = ui_label(r, &dial_font_28, DIAL_COLOR_TEXT, "");
    lv_obj_set_width(m->title, 240);
    lv_label_set_long_mode(m->title, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_align(m->title, LV_ALIGN_CENTER, 0, 44);
    m->sub = ui_label(r, &dial_font_16, DIAL_COLOR_MUTED, "");
    lv_obj_set_width(m->sub, 230);
    lv_label_set_long_mode(m->sub, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_align(m->sub, LV_ALIGN_CENTER, 0, 74);
    /* status: a dot and a few words, under the line (or in place of the gear) */
    lv_obj_t *st = lv_obj_create(r);
    lv_obj_remove_style_all(st);
    lv_obj_set_size(st, 230, 22);
    lv_obj_align(st, LV_ALIGN_CENTER, 0, on_gear ? 74 : 100);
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
    lv_label_set_long_mode(m->status, LV_LABEL_LONG_MODE_CLIP); /* one line: keep it short */
    m->status_row = st;
    lv_obj_set_hidden(st, true);
    if (on_gear) {
        m->gear = lv_obj_create(r);
        lv_obj_remove_style_all(m->gear);
        lv_obj_set_size(m->gear, 76, 40);
        lv_obj_set_style_radius(m->gear, 20, 0);
        lv_obj_set_style_bg_opa(m->gear, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(m->gear, DIAL_COLOR_SURFACE, 0);
        lv_obj_set_style_bg_color(m->gear, lv_color_hex(0x252C38), LV_STATE_PRESSED);
        lv_obj_set_ext_click_area(m->gear, 10);
        lv_obj_set_clickable(m->gear, true);
        lv_obj_align(m->gear, LV_ALIGN_BOTTOM_MID, 0, -46);
        lv_obj_add_event_cb(m->gear, gear_cb, LV_EVENT_SHORT_CLICKED, m);
        lv_obj_t *g = ui_label(m->gear, &dial_font_20, DIAL_COLOR_MUTED, LV_SYMBOL_SETTINGS);
        lv_obj_center(g);
    }
    paint(m, false);
}

void ui_ring_menu_focus(ui_ring_menu_t *m, int i)
{
    if (!m->root || i < 0 || i >= m->n || i == m->focus) return;
    m->focus = i;
    paint(m, true);
}

bool ui_ring_menu_knob(ui_ring_menu_t *m, int steps)
{
    int f = m->focus + steps;
    if (f < 0) f = 0;
    if (f >= m->n) f = m->n - 1;
    if (f == m->focus) return false;
    ui_ring_menu_focus(m, f);
    dial_haptic_play(DIAL_HAPTIC_TICK);
    return true;
}

void ui_ring_menu_sub(ui_ring_menu_t *m, const char *text, lv_color_t c)
{
    if (!m->root) return;
    if (strcmp(lv_label_get_text(m->sub), text ? text : "")) lv_label_set_text(m->sub, text ? text : "");
    lv_obj_set_style_text_color(m->sub, c, 0);
}

void ui_ring_menu_status(ui_ring_menu_t *m, lv_color_t dot, const char *text)
{
    if (!m->root) return;
    if (!text || !text[0]) {
        lv_obj_set_hidden(m->status_row, true);
        return;
    }
    lv_obj_set_hidden(m->status_row, false);
    lv_obj_set_style_bg_color(m->dot, dot, 0);
    if (strcmp(lv_label_get_text(m->status), text)) lv_label_set_text(m->status, text);
}
