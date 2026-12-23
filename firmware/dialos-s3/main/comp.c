/* Desk companion engine (comp.h). */
#include "comp.h"

#include "bus.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "link.h"
#include "dcota.h"
#include "notif.h"
#include "settings.h"

static const char *TAG = "comp";
static TaskHandle_t s_task;
static volatile bool s_on, s_forget, s_active;
static volatile bool s_in_mesa;
/* The Bluetooth is on only while the Mesa app is open (and the setting is
 * on): leaving Mesa disconnects the phone and turns it off, opening it turns
 * it on and the phone reconnects. */

bool comp_enabled(void)
{
    return s_on;
}

bool comp_active(void)
{
    return s_active;
}

void comp_use(bool in_mesa)
{
    s_in_mesa = in_mesa;
    if (s_task) xTaskNotifyGive(s_task);
}

static bool want_active(void)
{
    return s_on && s_in_mesa;
}

void comp_set(bool on)
{
    s_on = on;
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
        /* a DialCore update owns the link: no HID commands in the middle of it */
        if (!link_alive() || dcota_busy()) continue;
        if (s_forget) {
            s_forget = false;
            int r = link_hid_forget();
            ESP_LOGI(TAG, "forget: %d", r);
        }
        dl_hid_state_t st = link_hid_state();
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
    s_active = false; /* off until Mesa opens (the task turns DialCore's off) */
    s_in_mesa = false;
    xTaskCreate(task, "comp", 3072, NULL, 3, &s_task);
    bus_on(BUS_LINK, BUS_LINK_UP, on_link, NULL);
}
