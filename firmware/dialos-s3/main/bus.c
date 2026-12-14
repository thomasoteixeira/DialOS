/* Event bus (bus.h). */
#include "bus.h"

#include <stdio.h>
#include <string.h>

#include "dial_ui.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lvgl.h"

static const char *TAG = "bus";

#define SUBS 32

typedef struct {
    uint8_t domain, id, len;
    uint8_t data[BUS_DATA_MAX];
} ev_t;

typedef struct {
    bool used, ui;
    uint8_t domain, id;
    bus_cb_t cb;
    void *arg;
} sub_t;

static sub_t s_sub[SUBS];
static SemaphoreHandle_t s_mx;
static QueueHandle_t s_q, s_uiq;
static volatile uint32_t s_drop;

static bool match(const sub_t *s, const ev_t *e)
{
    return s->used && s->domain == e->domain && (!s->id || s->id == e->id);
}

static void task(void *arg)
{
    static ev_t e;
    for (;;) {
        if (xQueueReceive(s_q, &e, portMAX_DELAY) != pdTRUE) continue;
        bool to_ui = false;
        for (int i = 0; i < SUBS; i++) {
            xSemaphoreTake(s_mx, portMAX_DELAY);
            sub_t s = s_sub[i];
            xSemaphoreGive(s_mx);
            if (!match(&s, &e)) continue;
            if (s.ui) to_ui = true;
            else s.cb(e.domain, e.id, e.data, e.len, s.arg);
        }
        if (to_ui && xQueueSend(s_uiq, &e, 0) != pdTRUE) s_drop++;
    }
}

/* UI task, lock held (lv_timer): screens get their events here, so a screen
   that unsubscribes in its close() never gets a late call. */
static void ui_drain(lv_timer_t *t)
{
    static ev_t e;
    for (int n = 0; n < 8 && xQueueReceive(s_uiq, &e, 0) == pdTRUE; n++) {
        for (int i = 0; i < SUBS; i++) {
            xSemaphoreTake(s_mx, portMAX_DELAY);
            sub_t s = s_sub[i];
            xSemaphoreGive(s_mx);
            if (s.ui && match(&s, &e)) s.cb(e.domain, e.id, e.data, e.len, s.arg);
        }
    }
}

void bus_start(void)
{
    if (s_q) return;
    s_mx = xSemaphoreCreateMutex();
    s_q = xQueueCreate(24, sizeof(ev_t));
    s_uiq = xQueueCreate(16, sizeof(ev_t));
    xTaskCreatePinnedToCore(task, "bus", 4096, NULL, 6, NULL, 0);
}

void bus_ui_attach(void)
{
    static bool done;
    if (done || !s_q) return;
    done = true;
    lv_timer_create(ui_drain, 20, NULL);
}

void bus_post(uint8_t domain, uint8_t id, const void *data, size_t len)
{
    if (!s_q) return;
    ev_t e = {.domain = domain, .id = id, .len = (uint8_t)(len > BUS_DATA_MAX ? BUS_DATA_MAX : len)};
    if (data && e.len) memcpy(e.data, data, e.len);
    if (xQueueSend(s_q, &e, 0) != pdTRUE) {
        if (!(s_drop++ % 16)) ESP_LOGW(TAG, "queue full, dropped %u", (unsigned)s_drop);
    }
}

void bus_post_text(uint8_t domain, uint8_t id, uint8_t haptic, const char *text)
{
    bus_text_t t = {.haptic = haptic};
    snprintf(t.text, sizeof(t.text), "%s", text ? text : "");
    bus_post(domain, id, &t, sizeof(t));
}

static bus_sub_t add(uint8_t domain, uint8_t id, bus_cb_t cb, void *arg, bool ui)
{
    if (!s_mx || !cb) return 0;
    xSemaphoreTake(s_mx, portMAX_DELAY);
    int k = -1;
    for (int i = 0; i < SUBS && k < 0; i++)
        if (!s_sub[i].used) k = i;
    if (k >= 0) s_sub[k] = (sub_t){.used = true, .ui = ui, .domain = domain, .id = id, .cb = cb, .arg = arg};
    xSemaphoreGive(s_mx);
    if (k < 0) ESP_LOGE(TAG, "no free subscription");
    return k + 1;
}

bus_sub_t bus_on(uint8_t domain, uint8_t id, bus_cb_t cb, void *arg)
{
    return add(domain, id, cb, arg, false);
}

bus_sub_t bus_on_ui(uint8_t domain, uint8_t id, bus_cb_t cb, void *arg)
{
    return add(domain, id, cb, arg, true);
}

void bus_off(bus_sub_t *s)
{
    if (!s || *s <= 0 || *s > SUBS || !s_mx) return;
    xSemaphoreTake(s_mx, portMAX_DELAY);
    s_sub[*s - 1].used = false;
    xSemaphoreGive(s_mx);
    *s = 0;
}

uint32_t bus_dropped(void)
{
    return s_drop;
}
