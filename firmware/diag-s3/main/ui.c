/*
 * Round-screen UI for the diagnostics: one page per subsystem.
 *   knob / swipe : next / previous page   (on "Entrada" the knob drives the test instead)
 *   tap          : the page's action
 * An OTA in progress takes over the whole screen with a progress ring.
 */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "diag.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "net.h"

typedef enum {
    P_SUMMARY, P_DISPLAY, P_INPUT, P_HAPTIC, P_POWER, P_SD, P_LINK, P_USB, P_NET, P_SYSTEM, P_COUNT
} page_t;

static const char *s_titles[P_COUNT] = {"DIAGNOSTICO", "TELA", "ENTRADA", "HAPTICO", "ENERGIA",
                                        "MICROSD", "DIALCORE", "USB / C6", "WI-FI / OTA", "SISTEMA"};
static const char *s_hint[P_COUNT] = {"toque: salvar no SD", "toque: benchmark", "deslize p/ sair",
                                      "toque: vibrar", "", "", "toque: tom no DAC",
                                      "toque: iniciar/stream", "toque: buscar redes", ""};
static page_t s_page;
static char s_msg[40];
static float s_bench_ms;

static uint16_t state_color(tstate_t s)
{
    switch (s) {
    case T_PASS: return C_PASS;
    case T_WARN: return C_WARN;
    case T_FAIL: return C_FAIL;
    case T_RUNNING: return C_ACCENT;
    default: return C_DIM;
    }
}

static void draw_lines(char l[][40], int n, int y0)
{
    for (int i = 0; i < n; i++) {
        if (l[i][0]) gfx_text_center(y0 + i * 26, l[i], C_FG, C_BG, 1);
    }
}

static void draw_frame(void)
{
    gfx_clear(C_BG);
    gfx_ring(180, 180, 176, 179, RGB(28, 34, 46));
    gfx_text_center(34, s_titles[s_page], C_ACCENT, C_BG, 1);
    /* page indicator along the bottom */
    for (int i = 0; i < P_COUNT; i++) {
        int x = 180 + (i - P_COUNT / 2) * 14 + 7 * !(P_COUNT & 1);
        gfx_dot(x, 336, i == s_page ? 4 : 2, i == s_page ? C_ACCENT : C_DIM);
    }
    if (s_hint[s_page][0]) gfx_text_center(300, s_hint[s_page], C_DIM, C_BG, 1);
}

static void page_summary(void)
{
    for (int i = 0; i < TEST_COUNT; i++) {
        int y = 66 + i * 23;
        char t[24];
        snprintf(t, sizeof(t), "%-9s", results_name(i));
        int w = gfx_text_width(t, 1) + 24;
        int x = 180 - w / 2;
        gfx_dot(x + 6, y + 11, 6, state_color(results_state(i)));
        gfx_text(x + 20, y, t, C_FG, C_BG, 1);
    }
    if (s_msg[0]) gfx_text_center(284 - 8, s_msg, C_WARN, C_BG, 1);
}

static void page_display(void)
{
    static const uint16_t bars[] = {RGB(255, 0, 0), RGB(0, 255, 0), RGB(0, 0, 255),
                                    RGB(255, 255, 255), RGB(255, 255, 0), RGB(0, 255, 255)};
    for (int i = 0; i < 6; i++) gfx_fill_rect(60 + i * 40, 80, 40, 90, bars[i]);
    /* Rotation check: text and this triangle must be upright for the way the
     * Dial sits on the desk. If both are upside down, rebuild with DIAG_ROTATE_180. */
    for (int r = 0; r < 24; r++) gfx_fill_rect(180 - r, 36 + r, 2 * r + 1, 1, C_ACCENT);
    char l[4][40] = {{0}};
    snprintf(l[0], 40, "QSPI %d MHz", CONFIG_DIAG_LCD_PCLK_MHZ);
    if (s_bench_ms > 0) {
        snprintf(l[1], 40, "%.1f ms/frame", s_bench_ms);
        snprintf(l[2], 40, "%.0f FPS full screen", 1000.0f / s_bench_ms);
    }
    snprintf(l[3], 40, "R G B ok? seta p/ cima?");
    draw_lines(l, 4, 186);
}

static void page_input(void)
{
    touch_state_t t;
    knob_state_t k;
    touch_get(&t);
    knob_get(&k);
    float a = k.position * (float)M_PI * 2 / 40.0f - (float)M_PI / 2; /* ~40 pulses/turn */
    gfx_ring(180, 180, 120, 124, RGB(40, 48, 64));
    gfx_dot(180 + (int)(122 * cosf(a)), 180 + (int)(122 * sinf(a)), 10, C_ACCENT);
    char l[5][40];
    uint32_t p50, p95, n;
    knob_latency_stats(&p50, &p95, &n);
    snprintf(l[0], 40, "knob %ld", (long)k.position);
    snprintf(l[1], 40, "cw %lu ccw %lu", (unsigned long)k.cw, (unsigned long)k.ccw);
    snprintf(l[2], 40, "lat p50 %lu p95 %lu ms", (unsigned long)(p50 / 1000), (unsigned long)(p95 / 1000));
    snprintf(l[3], 40, "taps %lu", (unsigned long)t.tap_count);
    snprintf(l[4], 40, t.touched ? "x%u y%u g%02X" : "-", t.x, t.y, t.gesture);
    draw_lines(l, 5, 112);
    if (t.touched) gfx_dot(t.x, t.y, 8, C_WARN);
    if (k.cw >= 5 && k.ccw >= 5 && results_state(TEST_KNOB) != T_PASS)
        results_set(TEST_KNOB, p95 && p95 < 30000 ? T_PASS : T_WARN, "both ways, p95 %lu ms",
                    (unsigned long)(p95 / 1000));
    if (t.tap_count >= 3 && results_state(TEST_TOUCH) != T_PASS)
        results_set(TEST_TOUCH, T_PASS, "%lu taps", (unsigned long)t.tap_count);
}

static void page_text(void (*fn)(char[][40], int))
{
    char l[9][40];
    fn(l, 9);
    draw_lines(l, 9, 66);
}

static void lines_haptic(char l[][40], int max)
{
    memset(l, 0, max * 40);
    snprintf(l[0], 40, "DRV2605L 0x5A");
    snprintf(l[1], 40, "diag 0x%02X", haptic_diag_status());
    snprintf(l[2], 40, "%s", (haptic_diag_status() & 0x08) ? "motor NAO responde" : "motor OK");
    snprintf(l[3], 40, "EN = GPIO38 %s", link_pin_tx() == 38 ? "(UART!)" : "");
    snprintf(l[4], 40, "%s", results_text(TEST_HAPTIC));
}

static void lines_power(char l[][40], int max)
{
    memset(l, 0, max * 40);
    int mv = battery_rail_mv();
    snprintf(l[0], 40, "trilho 5V: %d mV", mv);
    snprintf(l[1], 40, "%s", mv > 4600 ? "fonte: USB" : "fonte: bateria");
    snprintf(l[2], 40, "%s", mv > 4600 ? "bateria invisivel" : "");
    snprintf(l[3], 40, "%s", mv > 4600 ? "no USB (divisor" : "");
    snprintf(l[4], 40, "%s", mv > 4600 ? "mede o trilho 5V)" : "");
}

static void lines_sd(char l[][40], int max)
{
    memset(l, 0, max * 40);
    snprintf(l[0], 40, "%s", sd_mounted() ? "montado em /sdcard" : "sem cartao");
    snprintf(l[1], 40, "%s", results_text(TEST_SD));
}

static void page_ota_overlay(int pct, ota_phase_t ph, const char *msg, const char *ver)
{
    gfx_clear(C_BG);
    gfx_ring(180, 180, 150, 166, RGB(30, 36, 48));
    /* progress arc drawn as dots for a smooth look without an arc rasteriser */
    for (int i = 0; i <= pct * 3; i++) {
        float a = i / 300.0f * 2 * (float)M_PI - (float)M_PI / 2;
        gfx_dot(180 + (int)(158 * cosf(a)), 180 + (int)(158 * sinf(a)), 8, C_ACCENT);
    }
    char t[16];
    snprintf(t, sizeof(t), "%d%%", pct < 0 ? 0 : pct);
    gfx_text_center(134, t, C_FG, C_BG, 3);
    const char *label = ph == OTA_VERIFYING ? "verificando" : ph == OTA_REBOOTING ? "reiniciando"
                       : ph == OTA_FAILED  ? "falhou"      : "atualizando";
    gfx_text_center(214, label, ph == OTA_FAILED ? C_FAIL : C_DIM, C_BG, 1);
    if (ver && ver[0]) gfx_text_center(240, ver, C_DIM, C_BG, 1);
    if (ph == OTA_FAILED && msg) gfx_text_center(266, msg, C_FAIL, C_BG, 1);
}

static void do_action(void)
{
    s_msg[0] = 0;
    switch (s_page) {
    case P_SUMMARY: {
        const char *p = report_save();
        snprintf(s_msg, sizeof(s_msg), "%s", p ? p + 20 : "sem SD");
        break;
    }
    case P_DISPLAY:
        s_bench_ms = lcd_benchmark(40);
        results_set(TEST_DISPLAY, T_PASS, "%.1f ms/frame @%dMHz", s_bench_ms, CONFIG_DIAG_LCD_PCLK_MHZ);
        break;
    case P_HAPTIC: {
        static const uint8_t fx[] = {1, 10, 14, 24, 47, 52, 58, 118};
        static int i;
        haptic_play(fx[i++ % sizeof(fx)]);
        break;
    }
    case P_LINK: link_action_tone(); break;
    case P_USB: usbc6_action(); break;
    case P_NET: wifi_scan_run(); break;
    default: break;
    }
}

static void ui_task(void *arg)
{
    int32_t last_knob = 0;
    int64_t last_draw = 0;
    bool dirty = true;
    int64_t banner_until = 0;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(5));
        int64_t now = esp_timer_get_time();

        const char *msg, *ver;
        ota_phase_t ph = ota_phase(&msg, &ver);
        if (ph != OTA_IDLE && ph != OTA_FAILED) {
            if (now - last_draw > 200000) {
                page_ota_overlay(ota_progress(), ph, msg, ver);
                lcd_present();
                last_draw = now;
            }
            continue;
        }

        knob_state_t k;
        knob_get(&k);
        int32_t dk = k.position - last_knob;
        last_knob = k.position;
        int sw;
        if (touch_take_swipe(&sw)) {
            s_page = (page_t)((s_page + P_COUNT - sw) % P_COUNT);
            haptic_play(1);
            dirty = true;
        } else if (dk && s_page != P_INPUT) {
            s_page = (page_t)((s_page + P_COUNT + (dk > 0 ? 1 : -1)) % P_COUNT);
            haptic_play(1);
            dirty = true;
        } else if (dk) {
            dirty = true;
        }
        if (touch_take_tap(NULL, NULL) && s_page != P_INPUT) {
            haptic_play(10);
            do_action();
            dirty = true;
        }
        if (s_page == P_LINK && now - last_draw > 1000000) link_action_ping();

        net_state_t ns;
        net_get_state(&ns);
        if (ns.just_updated && !banner_until) banner_until = now + 6000000;

        bool live = s_page == P_INPUT || s_page == P_LINK || s_page == P_USB || s_page == P_POWER ||
                    s_page == P_SUMMARY || s_page == P_NET || s_page == P_SYSTEM;
        if (!dirty && !(live && now - last_draw > (s_page == P_INPUT ? 30000 : 500000))) continue;

        draw_frame();
        switch (s_page) {
        case P_SUMMARY: page_summary(); break;
        case P_DISPLAY: page_display(); break;
        case P_INPUT: page_input(); break;
        case P_HAPTIC: page_text(lines_haptic); break;
        case P_POWER: page_text(lines_power); break;
        case P_SD: page_text(lines_sd); break;
        case P_LINK: page_text(link_status_lines); break;
        case P_USB: page_text(usbc6_status_lines); break;
        case P_NET: page_text(wifi_status_lines); break;
        case P_SYSTEM: page_text(system_status_lines); break;
        default: break;
        }
        if (banner_until > now) {
            gfx_fill_rect(70, 250, 220, 30, C_PASS);
            gfx_text_center(254, "atualizado!", C_BG, C_PASS, 1);
        }
        lcd_present();
        int64_t presented = esp_timer_get_time();
        if (dk) knob_latency_sample(presented);
        last_draw = presented;
        dirty = false;
    }
}

void ui_start(void)
{
    xTaskCreatePinnedToCore(ui_task, "ui", 6144, NULL, 8, NULL, 1);
}
