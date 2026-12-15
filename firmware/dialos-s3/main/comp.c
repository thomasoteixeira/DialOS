/* Desk companion engine (comp.h). */
#include "comp.h"

#include "bus.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "link.h"
#include "settings.h"

static const char *TAG = "comp";
static TaskHandle_t s_task;
static volatile bool s_on, s_forget;

bool comp_enabled(void)
{
    return s_on;
}

void comp_set(bool on)
{
    s_on = on;
    settings_set_u8("hid", on);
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
        bool on_core = st.state != DL_HID_OFF;
        if (on_core != s_on || s_on) { /* also refresh the state when on */
            int r = link_hid_enable(s_on);
            if (r) ESP_LOGW(TAG, "HID %s: %d", s_on ? "on" : "off", r);
        }
    }
}

void comp_start(void)
{
    s_on = settings_get_u8("hid", 0);
    xTaskCreate(task, "comp", 3072, NULL, 3, &s_task);
    bus_on(BUS_LINK, BUS_LINK_UP, on_link, NULL);
}
