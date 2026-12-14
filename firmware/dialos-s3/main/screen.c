#include "screen.h"

#include "dial_bsp.h"
#include "settings.h"
#include "ui.h"

static int s_mode = -1;
static bool s_low; /* low-battery state, with hysteresis */
static lv_obj_t *s_trial, *s_trial_count;
static lv_timer_t *s_trial_timer;
static int s_trial_left, s_trial_prev;

int screen_mode(void)
{
    if (s_mode < 0) {
        uint8_t m = settings_get_u8("lcd", SCREEN_AUTO);
        s_mode = (m == SCREEN_AUTO || m == SCREEN_80) ? m : SCREEN_40;
    }
    return s_mode;
}

const char *screen_mode_name(int mode)
{
    return mode == SCREEN_AUTO ? "Auto" : mode == SCREEN_80 ? "80 MHz" : "40 MHz";
}

int screen_wanted_mhz(void)
{
    int m = screen_mode();
    if (m != SCREEN_AUTO) return m;
    int pct = dial_power_battery_pct(); /* -1 on USB */
    if (pct < 0 || pct >= 30) s_low = false;
    else if (pct <= 20) s_low = true;
    return s_low ? 40 : 80;
}

static void apply(void)
{
    int want = screen_wanted_mhz();
    if (want != dial_ui_lcd_mhz()) dial_ui_set_lcd_mhz(want);
}

static void trial_end(bool keep)
{
    if (s_trial_timer) lv_timer_delete(s_trial_timer);
    s_trial_timer = NULL;
    if (s_trial) lv_obj_delete(s_trial);
    s_trial = NULL;
    if (keep) {
        settings_set_u8("lcd", (uint8_t)s_mode);
        dial_haptic_play(DIAL_HAPTIC_CLICK);
    } else {
        s_mode = s_trial_prev;
        apply();
        ui_toast("Voltei para a velocidade anterior");
    }
}

static void keep_cb(lv_event_t *e)
{
    trial_end(true);
}

static void trial_tick(lv_timer_t *t)
{
    if (--s_trial_left <= 0) {
        trial_end(false);
        return;
    }
    lv_label_set_text_fmt(s_trial_count, "%d", s_trial_left);
}

static void trial_start(int prev)
{
    s_trial_prev = prev;
    s_trial_left = 10;
    s_trial = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(s_trial);
    lv_obj_set_size(s_trial, DIAL_LCD_W, DIAL_LCD_H);
    lv_obj_set_style_bg_color(s_trial, DIAL_COLOR_BG, 0);
    lv_obj_set_style_bg_opa(s_trial, LV_OPA_COVER, 0);
    lv_obj_set_clickable(s_trial, true);
    lv_obj_t *t = ui_label(s_trial, &dial_font_20, DIAL_COLOR_TEXT, "Tela a 80 MHz.\nEstá nítida?");
    lv_obj_align(t, LV_ALIGN_CENTER, 0, -70);
    s_trial_count = ui_label(s_trial, &dial_font_56, DIAL_COLOR_ACCENT, "10");
    lv_obj_align(s_trial_count, LV_ALIGN_CENTER, 0, 0);
    lv_obj_t *b = ui_button(s_trial, LV_SYMBOL_OK "  Manter", DIAL_COLOR_ACCENT, keep_cb);
    lv_obj_align(b, LV_ALIGN_CENTER, 0, 76);
    s_trial_timer = lv_timer_create(trial_tick, 1000, NULL);
}

void screen_set_mode(int mode)
{
    if (s_trial) return;
    int prev = screen_mode();
    int before = dial_ui_lcd_mhz();
    s_mode = mode;
    apply();
    if (screen_wanted_mhz() > before) {
        trial_start(prev); /* saved only after "Manter" */
    } else {
        settings_set_u8("lcd", (uint8_t)mode);
    }
}

static void policy_tick(lv_timer_t *t)
{
    if (!s_trial) apply();
}

void screen_policy_start(void)
{
    lv_timer_create(policy_tick, 5000, NULL);
}
