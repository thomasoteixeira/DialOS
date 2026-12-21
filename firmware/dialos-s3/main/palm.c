#include "palm.h"

#include <stdio.h>
#include <string.h>

#include "dial_bsp.h"
#include "dial_ui.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "idle.h"
#include "palm_learn.h"
#include "settings.h"
#include "ui.h"

_Static_assert(PALM_RAW == DIAL_TOUCH_RAW, "palm samples are the BSP touch samples");

static const char *TAG = "palm";

static palm_sig_t s_sig;
static bool s_on, s_learnt;
static int s_hit;
static char s_ranges[420] = "";
static int s_np, s_no;

static void on_palm(void) /* touch task */
{
    idle_cover();
}

static void apply(void)
{
    dial_palm_sig_t g = {.reg = s_sig.reg, .op = s_on && s_learnt ? s_sig.op : DIAL_PALM_OFF, .val = s_sig.val};
    dial_touch_set_palm(&g, on_palm);
}

void palm_init(void)
{
    s_sig.reg = settings_get_u8("pm_r", 0);
    s_sig.op = settings_get_u8("pm_o", PALM_OFF);
    s_sig.val = settings_get_u8("pm_v", 0);
    s_learnt = s_sig.op != PALM_OFF && s_sig.op <= PALM_EQ && s_sig.reg < PALM_RAW;
    s_on = s_learnt && settings_get_u8("pm_on", 1);
    apply();
}

const char *palm_setting_text(void)
{
    return !s_learnt ? "toque para aprender" : s_on ? "ligado" : "desligado";
}

void palm_setting_tap(void)
{
    if (!s_learnt) {
        palm_calibrate();
        return;
    }
    s_on = !s_on;
    settings_set_u8("pm_on", s_on);
    apply();
}

void palm_report(char *out, size_t n)
{
    char sig[24];
    palm_sig_text(&s_sig, sig, sizeof(sig));
    snprintf(out, n, "{\"on\":%s,\"learnt\":%s,\"sig\":\"%s\",\"hit\":%d,\"samples\":[%d,%d],\"ranges\":\"%s\"}",
             s_on ? "true" : "false", s_learnt ? "true" : "false", s_learnt ? sig : "nenhuma", s_hit, s_no, s_np,
             s_ranges);
}

/* ------------------------------------------------------------ learning */

#define CAP 600 /* samples per side (100 Hz with the screen on) */
enum { P_IDLE, P_PALM_WAIT, P_PALM, P_FINGER, P_DONE };
static const struct {
    int ms;
    const char *title, *sub;
} PH[] = {
    {1500, "Não toque na tela", "aprendendo o toque parado"},
    {2500, "Cubra a tela com a mão", "a palma inteira, até vibrar"},
    {2500, "Segure…", ""},
    {3500, "Agora toque e arraste", "com um dedo, pela tela toda"},
    {0, "", ""},
};

static uint8_t (*s_buf)[PALM_RAW]; /* [0, CAP): others; [CAP, 2 CAP): palm */
static lv_obj_t *s_box, *s_title, *s_sub;
static lv_timer_t *s_t;
static int s_ph;
static int64_t s_t0;

static void close_cb(lv_event_t *e)
{
    if (s_ph != P_DONE) return;
    lv_obj_delete(s_box);
    s_box = NULL;
    heap_caps_free(s_buf);
    s_buf = NULL;
    idle_keep_awake(false);
}

static void capture(void)
{
    if (s_ph == P_IDLE) dial_touch_capture(s_buf, CAP);
    else if (s_ph == P_PALM) dial_touch_capture(s_buf + CAP, CAP);
    else if (s_ph == P_FINGER) dial_touch_capture(s_buf + s_no, CAP - s_no);
}

static void finish(void)
{
    palm_sig_t g;
    int h = palm_learn((const uint8_t(*)[PALM_RAW])(s_buf + CAP), s_np, (const uint8_t(*)[PALM_RAW])s_buf, s_no, &g);
    palm_ranges((const uint8_t(*)[PALM_RAW])(s_buf + CAP), s_np, (const uint8_t(*)[PALM_RAW])s_buf, s_no, s_ranges,
                sizeof(s_ranges));
    char t[24];
    palm_sig_text(&g, t, sizeof(t));
    ESP_LOGI(TAG, "learnt: %s (%d%%), %d+%d samples; %s", t, h, s_no, s_np, s_ranges);
    if (h) {
        s_sig = g;
        s_hit = h;
        s_learnt = s_on = true;
        settings_set_u8("pm_r", g.reg);
        settings_set_u8("pm_o", g.op);
        settings_set_u8("pm_v", g.val);
        settings_set_u8("pm_on", 1);
        lv_label_set_text(s_title, "Pronto");
        lv_label_set_text(s_sub, "cobrir a tela com a mão apaga\ntoque para sair");
        dial_haptic_play(DIAL_HAPTIC_SOFT);
    } else {
        s_hit = 0;
        lv_label_set_text(s_title, "Não reconheci a mão");
        lv_label_set_text(s_sub, "o toque não diferencia a palma\ntoque para sair");
        dial_haptic_play(DIAL_HAPTIC_BUZZ);
    }
    apply(); /* the old signature (or none) until now */
}

static void step(lv_timer_t *t)
{
    if (esp_timer_get_time() - s_t0 < PH[s_ph].ms * 1000LL) return;
    int n = dial_touch_capture_stop();
    if (s_ph == P_IDLE) s_no = n;
    else if (s_ph == P_PALM) s_np = n;
    else if (s_ph == P_FINGER) s_no += n;
    s_ph++;
    s_t0 = esp_timer_get_time();
    if (s_ph == P_DONE) {
        lv_timer_delete(s_t);
        s_t = NULL;
        finish();
        return;
    }
    lv_label_set_text(s_title, PH[s_ph].title);
    lv_label_set_text(s_sub, PH[s_ph].sub);
    dial_haptic_play(s_ph == P_FINGER ? DIAL_HAPTIC_SOFT : DIAL_HAPTIC_CLICK);
    capture();
}

void palm_calibrate(void)
{
    if (s_box) return;
    s_buf = heap_caps_calloc(2 * CAP, PALM_RAW, MALLOC_CAP_SPIRAM);
    if (!s_buf) {
        ui_toast("Sem memória");
        return;
    }
    dial_touch_set_palm(NULL, NULL); /* the old signature would hide the palm */
    idle_keep_awake(true);
    s_box = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(s_box);
    lv_obj_set_size(s_box, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(s_box, DIAL_COLOR_BG, 0);
    lv_obj_set_style_bg_opa(s_box, LV_OPA_COVER, 0);
    lv_obj_set_clickable(s_box, true); /* nothing under it gets the taps */
    lv_obj_set_scrollable(s_box, false);
    lv_obj_add_event_cb(s_box, close_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *h = ui_hero(s_box, 92, 0xFFB547, &dial_icons_56, DIAL_I56_HAND);
    lv_obj_set_clickable(h, false);
    lv_obj_align(h, LV_ALIGN_CENTER, 0, -92);
    s_title = ui_label(s_box, &dial_font_28, DIAL_COLOR_TEXT, "");
    lv_obj_align(s_title, LV_ALIGN_CENTER, 0, -14);
    s_sub = ui_label(s_box, &dial_font_16, DIAL_COLOR_MUTED, "");
    lv_obj_set_style_text_align(s_sub, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(s_sub, LV_ALIGN_CENTER, 0, 36);
    s_ph = P_IDLE;
    s_no = s_np = 0;
    lv_label_set_text(s_title, PH[0].title);
    lv_label_set_text(s_sub, PH[0].sub);
    s_t0 = esp_timer_get_time();
    capture();
    s_t = lv_timer_create(step, 100, NULL);
}
