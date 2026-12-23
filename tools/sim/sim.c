/*
 * DialOS host renderer: builds a screen with the real UI code, lets the LVGL
 * timers run for a while and writes the frame as a PPM (the round glass
 * masked). tools/sim/render.sh turns them into PNGs.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "dial_bsp.h"
#include "ui.h"
#include "sheets.h"
#include "alerts.h"

#define W 360
#define H 360
static uint32_t s_fb[W * H];

void dial_haptic_play(uint8_t effect)
{
    (void)effect;
}

void ui_marquee(lv_obj_t *l) { lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_DOTS); }
void ui_text_color(lv_obj_t *o, lv_color_t c) { lv_obj_set_style_text_color(o, c, 0); }
void ui_text_font(lv_obj_t *o, const lv_font_t *f) { lv_obj_set_style_text_font(o, f, 0); }
void ui_width(lv_obj_t *o, int32_t w) { lv_obj_set_width(o, w); }

lv_obj_t *ui_label(lv_obj_t *parent, const lv_font_t *font, lv_color_t color, const char *text)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, color, 0);
    lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_text(l, text ? text : "");
    return l;
}

static void flush(lv_display_t *d, const lv_area_t *a, uint8_t *px)
{
    uint32_t *p = (uint32_t *)px;
    for (int y = a->y1; y <= a->y2; y++)
        for (int x = a->x1; x <= a->x2; x++) s_fb[y * W + x] = *p++;
    lv_display_flush_ready(d);
}

extern int64_t sim_now_us;
static lv_point_t s_pt;
static bool s_down;

static void pointer_read(lv_indev_t *in, lv_indev_data_t *d)
{
    (void)in;
    d->point = s_pt;
    d->state = s_down ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
}

static void run_ms(int ms)
{
    for (int t = 0; t < ms; t += 5) {
        lv_tick_inc(5);
        sim_now_us += 5000;
        lv_timer_handler();
    }
    lv_refr_now(NULL);
}

static void save(const char *name)
{
    char path[256];
    snprintf(path, sizeof(path), "%s/%s.ppm", getenv("SIM_OUT") ? getenv("SIM_OUT") : ".", name);
    FILE *f = fopen(path, "wb");
    if (!f) return;
    fprintf(f, "P6\n%d %d\n255\n", W, H);
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) {
            int dx = x - 180, dy = y - 180;
            uint32_t c = dx * dx + dy * dy <= 180 * 180 ? s_fb[y * W + x] : 0x303030;
            uint8_t rgb[3] = {(uint8_t)(c >> 16), (uint8_t)(c >> 8), (uint8_t)c};
            fwrite(rgb, 1, 3, f);
        }
    fclose(f);
    printf("%s\n", path);
}

static lv_obj_t *new_screen(bool back)
{
    lv_obj_t *s = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(s, DIAL_COLOR_BG, 0);
    lv_obj_set_scrollable(s, false);
    lv_screen_load(s);
    if (back) { /* the shell's back pill */
        lv_obj_t *b = lv_button_create(s);
        lv_obj_set_size(b, 76, 40);
        lv_obj_align(b, LV_ALIGN_TOP_MID, 0, 14);
        lv_obj_set_style_bg_color(b, DIAL_COLOR_SURFACE, 0);
        lv_obj_set_style_radius(b, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_shadow_width(b, 0, 0);
        lv_obj_center(ui_label(b, &dial_font_20, DIAL_COLOR_MUTED, LV_SYMBOL_LEFT));
    }
    return s;
}

static void tap(int x, int y)
{
    s_pt.x = x, s_pt.y = y;
    s_down = true;
    run_ms(80);
    s_down = false;
    run_ms(80);
}

/* ------------------------------------------------------------ scenes */

static ui_ring_menu_t s_menu;

static void scene_ring(void)
{
    static const ui_ring_item_t mesa[] = {
        {DIAL_I56_SCROLL, "Rolar", 0x4AA3FF},  {DIAL_I56_MUSIC, "Mídia", 0xFF7EC2},
        {DIAL_I56_SLIDES, "Slides", 0xFFB547}, {DIAL_I56_APPS, "Apps", 0xB49BFF},
        {DIAL_I56_UNDO, "Desfazer", 0x3DDC97}, {DIAL_I56_BELL, "Avisos", 0xFF5D6C},
    };
    new_screen(true);
    ui_ring_menu(&s_menu, lv_screen_active(), mesa, 6, 1, NULL, (void (*)(void))1);
    ui_ring_menu_sub(&s_menu, "volume e faixa", DIAL_COLOR_MUTED);
    ui_ring_menu_status(&s_menu, DIAL_COLOR_OK, "conectado ao iPhone de Thomas");
    run_ms(200);
    save("ring_open");
    run_ms(3000);
    save("ring_collapsed");
    ui_ring_menu_knob(&s_menu, 1);
    run_ms(60);
    save("ring_opening");
}

/* The launcher's look: the apps as cards, the clock in the top gap. */
static void scene_launcher(void)
{
    static const ui_ring_item_t apps[] = {
        {DIAL_ICON_HOME, "Casa Araruama", 0xF59E0B}, {DIAL_ICON_HOME, "Casa São Paulo", 0x14B8A6},
        {DIAL_ICON_PROBE, "ZProbe", 0x22C55E},       {DIAL_ICON_KEYBOARD, "Mesa", 0x8B5CF6},
        {DIAL_ICON_TIMER, "Timer", 0xFBBF24},        {DIAL_ICON_BULB, "Lanterna", 0xFDE68A},
        {DIAL_ICON_SETTINGS, "Ajustes", 0x3B82F6},
    };
    lv_obj_t *scr = new_screen(false);
    ui_ring_menu(&s_menu, scr, apps, 7, 0, NULL, NULL);
    lv_obj_t *top = ui_label(scr, &dial_font_28, DIAL_COLOR_TEXT, "21:47");
    lv_obj_align(top, LV_ALIGN_TOP_MID, 0, 18);
    ui_ring_menu_sub(&s_menu, "Home Assistant", DIAL_COLOR_MUTED);
    ui_ring_menu_status(&s_menu, DIAL_COLOR_OK, LV_SYMBOL_WIFI " -58 · " LV_SYMBOL_BATTERY_3 " 64%");
    run_ms(200);
    save("launcher_open");
    run_ms(3000);
    save("launcher_band");
    ui_ring_menu_knob(&s_menu, 2);
    run_ms(300);
    save("launcher_probe");
}

/* The centres over the launcher. */
static void scene_sheets(void)
{
    new_screen(false);
    alerts_post(DIAL_ICON_TIMER, 0xFBBF24, "Timer", "acabou");
    sheets_open(SHEET_CONTROL);
    run_ms(200);
    save("cc_open");
    run_ms(3000);
    save("cc_band");
    sheets_on_knob(-3);
    run_ms(100);
    save("cc_bright");
    sheets_open(SHEET_NOTICES);
    run_ms(200);
    save("nc_open");
    sheets_on_knob(1);
    run_ms(3000);
    save("nc_band");
}

/* A reading block (Diagnóstico), at the top and scrolled. */
static void scene_reading(void)
{
    lv_obj_t *scr = new_screen(true);
    lv_obj_t *l = ui_reading(scr, 10);
    lv_obj_move_to_index(l, 0);
    ui_label(l, &dial_font_28, DIAL_COLOR_TEXT, "Diagnóstico");
    static const char *const k[] = {"Versão", "Wi-Fi", "Home Assistant", "DialCore", "Memória", "Bateria", "Tela"};
    static const char *const v[] = {"0.33.2 (abc1234)", "Casa Araruama · -58 dBm · 192.168.1.42",
                                    "Araruama: conectado · São Paulo: ocioso", "0.9.12 · link ok · baixo consumo",
                                    "interna 41 KB livres · PSRAM 6,1 MB", "64 % · 3852 mV · 42 mA", "40 MHz · 32 fps"};
    for (int i = 0; i < 7; i++) {
        lv_obj_t *row = lv_obj_create(l);
        lv_obj_remove_style_all(row);
        lv_obj_set_size(row, UI_READ_W, LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(row, LV_FLEX_FLOW_COLUMN);
        ui_label(row, &dial_font_16, DIAL_COLOR_MUTED, k[i]);
        lv_obj_t *x = ui_label(row, &dial_font_20, DIAL_COLOR_TEXT, v[i]);
        lv_obj_set_width(x, UI_READ_W);
        lv_label_set_long_mode(x, LV_LABEL_LONG_MODE_WRAP);
    }
    ui_reading_end(l);
    run_ms(200);
    save("reading_top");
    lv_obj_scroll_by_bounded(l, 0, -200, LV_ANIM_OFF);
    run_ms(200);
    save("reading_scrolled");
}

/* Casa: every category, open and collapsed. */
static void scene_casa(void)
{
    const dial_app_t *a = &app_casa_araruama;
    lv_obj_t *scr = new_screen(false);
    a->open(scr);
    lv_obj_t *b = lv_button_create(scr); /* the shell's back pill, on top */
    lv_obj_set_size(b, 76, 40);
    lv_obj_align(b, LV_ALIGN_TOP_MID, 0, 14);
    lv_obj_set_style_bg_color(b, DIAL_COLOR_SURFACE, 0);
    lv_obj_set_style_radius(b, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_center(ui_label(b, &dial_font_20, DIAL_COLOR_MUTED, LV_SYMBOL_LEFT));
    run_ms(300);
    save("casa_home_open");
    run_ms(3000);
    save("casa_home_band");
    char n[64];
    for (int c = 0; c < 9; c++) {
        a->on_knob(c ? 1 : -20);
        run_ms(300);
        snprintf(n, sizeof(n), "casa_home_%d", c);
        save(n);
        tap(180, 180); /* the centre: into the category */
        run_ms(300);
        snprintf(n, sizeof(n), "casa_cat%d_open", c);
        save(n);
        run_ms(3000);
        snprintf(n, sizeof(n), "casa_cat%d_band", c);
        save(n);
        a->on_knob(1);
        run_ms(300);
        snprintf(n, sizeof(n), "casa_cat%d_next", c);
        save(n);
        for (int k = 2; k < 7 && c == 7; k++) { /* irrigation: its items */
            a->on_knob(k < 6 ? 1 : 3);
            run_ms(300);
            snprintf(n, sizeof(n), "casa_cat%d_item%d", c, k);
            save(n);
        }
        while (a->back && a->back()) run_ms(50);
        run_ms(300);
    }
}

int main(int argc, char **argv)
{
    lv_init();
    lv_display_t *d = lv_display_create(W, H);
    static uint32_t buf[W * H];
    lv_display_set_buffers(d, buf, NULL, sizeof(buf), LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_flush_cb(d, flush);
    lv_indev_t *in = lv_indev_create();
    lv_indev_set_type(in, LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(in, pointer_read);
    const char *scene = argc > 1 ? argv[1] : "ring";
    if (!strcmp(scene, "ring")) scene_ring();
    else if (!strcmp(scene, "casa")) scene_casa();
    else if (!strcmp(scene, "reading")) scene_reading();
    else if (!strcmp(scene, "launcher")) scene_launcher();
    else if (!strcmp(scene, "sheets")) scene_sheets();
    else {
        fprintf(stderr, "unknown scene %s\n", scene);
        return 1;
    }
    return 0;
}
