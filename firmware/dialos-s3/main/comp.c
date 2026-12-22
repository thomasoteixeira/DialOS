/* Desk companion engine (comp.h). */
#include "comp.h"

#include "bus.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "link.h"
#include "notif.h"
#include "settings.h"
#include "power.h"
#include "esp_timer.h"

static const char *TAG = "comp";
static TaskHandle_t s_task;
static volatile bool s_on, s_forget, s_active;
static volatile int64_t s_used_us;
/* On battery the Bluetooth goes off 10 min after the Mesa app was last used
 * and no phone is connected (the setting stays on); opening Mesa turns it
 * back on. A connected phone keeps it on: notifications and media need it. */
#define IDLE_OFF_US (10LL * 60 * 1000000)

bool comp_enabled(void)
{
    return s_on;
}

bool comp_active(void)
{
    return s_active;
}

void comp_touch(void)
{
    s_used_us = esp_timer_get_time();
    if (s_on && !s_active && s_task) xTaskNotifyGive(s_task);
}

static bool want_active(void)
{
    if (!s_on) return false;
    power_t p;
    power_get(&p);
    return p.usb || esp_timer_get_time() - s_used_us < IDLE_OFF_US;
}

void comp_set(bool on)
{
    s_on = on;
    s_used_us = esp_timer_get_time();
    settings_set_u8("hid", on);
    if (s_task) xTaskNotifyGive(s_task);
}

void comp_refresh(void)
{
    if (s_task) xTaskNotifyGive(s_task);
}

void comp_forget(void)
{
    s_forget = true;
    if (s_task) xTaskNotifyGive(s_task);
}

/* Bus task: DialCore said HELLO (it may have restarted with HID off). */
static void on_link(uint8_t d, uint8_t id, const void *data, size_t len, void *arg)
{
    if (s_task) xTaskNotifyGive(s_task);
}

static void task(void *arg)
{
    for (;;) {
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(30000));
        if (!link_alive()) continue;
        if (s_forget) {
            s_forget = false;
            int r = link_hid_forget();
            ESP_LOGI(TAG, "forget: %d", r);
        }
        dl_hid_state_t st = link_hid_state();
        if (st.state == DL_HID_CONNECTED || st.state == DL_HID_READY) s_used_us = esp_timer_get_time();
        bool on_core = st.state != DL_HID_OFF;
        bool want = want_active();
        if (on_core != want || want) { /* also refresh the state when on */
            int r = link_hid_enable(want, notif_filter() != 2);
            if (r) ESP_LOGW(TAG, "HID %s: %d", want ? "on" : "off", r);
            else s_active = want;
        } else {
            s_active = want;
        }
    }
}

void comp_start(void)
{
    s_on = settings_get_u8("hid", 0);
    s_active = s_on;
    s_used_us = esp_timer_get_time();
    xTaskCreate(task, "comp", 3072, NULL, 3, &s_task);
    bus_on(BUS_LINK, BUS_LINK_UP, on_link, NULL);
}
