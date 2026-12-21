/* Low power (power.h). */
#include "power.h"

#include "ble.h"
#include "hid.h"
#include "dialink_msgs.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_pm.h"
#include "esp_sleep.h"
#include "esp_timer.h"
#include <stdio.h>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "espnow.h"
#include "ota.h"

static const char *TAG = "power";
static int s_rx = -1;
static volatile bool s_low;
static esp_pm_lock_handle_t s_awake; /* held for a while after RX traffic */
static volatile bool s_held;
static volatile int64_t s_hold_until;
static QueueHandle_t s_q;
static dl_node_t *s_node;
/* What DialOS asked (DL_SYS_POWER {low, s3_sleeps}): low stays wanted while
 * a radio or a tone wakes this chip for a moment; it goes back down by itself. */
static volatile bool s_want_low, s_peer_sleeps;
static volatile bool s_v2; /* the S3 sent {low, s3_sleeps}: it beats slowly too */
static volatile int64_t s_busy_us; /* last radio / audio / OTA frame */

#define HB_SLOW_MS 5000 /* both ends beat this slowly in low power */
#define HB_MS 500
#define BACK_DOWN_US (10LL * 1000000)

static void beat(void)
{
    /* an S3 older than 0.24 (1-byte request) keeps beating fast: so do we */
    bool slow = s_peer_sleeps || (s_want_low && s_v2);
    if (s_node) dl_node_set_heartbeat(s_node, slow ? HB_SLOW_MS : HB_MS);
}

void power_set_node(dl_node_t *node)
{
    s_node = node;
}

bool power_peer_sleeps(void)
{
    return s_peer_sleeps || s_want_low;
}

static void set_low(bool low)
{
    if (low == s_low) return;
    if (low) {
        ble_down();
        esp_pm_config_t c = {.max_freq_mhz = 80, .min_freq_mhz = 80, .light_sleep_enable = true};
        gpio_wakeup_enable(s_rx, GPIO_INTR_LOW_LEVEL); /* a start bit wakes it */
        esp_sleep_enable_gpio_wakeup();
        s_low = true;
        esp_pm_configure(&c);
    } else {
        esp_pm_config_t c = {.max_freq_mhz = 240, .min_freq_mhz = 240, .light_sleep_enable = false};
        esp_pm_configure(&c);
        s_low = false;
        gpio_wakeup_disable(s_rx);
    }
    ESP_LOGI(TAG, "%s", low ? "low (light sleep between heartbeats)" : "normal");
}

static esp_pm_lock_handle_t s_tx;

bool power_tx_begin(void)
{
    if (!s_low || !s_tx) return false;
    esp_pm_lock_acquire(s_tx);
    return true;
}

void power_tx_end(void)
{
    esp_pm_lock_release(s_tx);
}

bool power_quiet(void)
{
    return s_low && !s_held;
}

void power_rx_seen(size_t n)
{
    if (!s_awake) return;
    int64_t now = esp_timer_get_time();
    if (n && s_low) {
        s_hold_until = now + 100000;
        if (!s_held) {
            s_held = true;
            esp_pm_lock_acquire(s_awake);
        }
    } else if (s_held && now > s_hold_until) {
        s_held = false;
        esp_pm_lock_release(s_awake);
    }
}

void power_peer_rebooted(void)
{
    /* a fresh DialOS starts from "normal" and asks again */
    s_want_low = false;
    s_peer_sleeps = false;
    s_v2 = false;
    beat();
    if (s_low) set_low(false);
}

/* HID (a phone connected or waiting) does not keep the chip awake: light sleep
   at 80 MHz keeps the BLE link (modem sleep, main XTAL as its clock), and a
   key or tone from the S3 wakes it for 10 s. Only these need full speed: */
static bool busy(void)
{
    return espnow_active() || ble_busy() || dc_ota_active();
}

bool power_on_frame(dl_node_t *node, const dl_frame_t *f)
{
    s_node = node;
    uint16_t svc = DL_SVC(f->hdr.type);
    /* Anything that needs the radio, the DAC or the flash: back to normal first. */
    if (svc == DL_SVC_ESPNOW || svc == DL_SVC_BLE || svc == DL_SVC_OTA || svc == DL_SVC_AUDIO) {
        s_busy_us = esp_timer_get_time();
        if (s_low) set_low(false); /* fast: no BLE to stop on the way up */
    }
    if (f->hdr.type != DL_SYS_POWER) return false;
    bool low = f->len && f->payload[0] == 1;
    /* Contract (DialOS 0.26+): the reply says what was applied, "pw2 L<0|1>
       S<0|1>". The S3 part (it sleeps: wake bursts towards it, slow beats) is
       always taken; low power is refused while busy, without side effects:
       we stay normal and DialOS asks again later. */
    s_v2 = f->len >= 2;
    s_peer_sleeps = s_v2 && f->payload[1] == 1;
    bool refused = low && busy();
    s_want_low = low && !refused;
    beat();
    char m[16];
    snprintf(m, sizeof(m), "pw2 L%d S%d", s_want_low ? 1 : 0, s_peer_sleeps ? 1 : 0);
    dl_node_result(node, f, refused ? -16 : 0, m);
    if (refused) return true;
    if (low) xQueueOverwrite(s_q, &low);
    else set_low(false);
    return true;
}

/* Going down waits 200 ms (the S3's ACK and its switch to wake bursts) and
   stops BLE: not in the DialLink task. While low is wanted, a radio or tone
   that woke the chip lets it go back down 10 s after its last frame. */
static void task(void *arg)
{
    bool low;
    for (;;) {
        if (xQueueReceive(s_q, &low, pdMS_TO_TICKS(2000)) == pdTRUE) {
            vTaskDelay(pdMS_TO_TICKS(200));
            if (s_want_low && !busy()) set_low(true);
            continue;
        }
        if (s_want_low && !s_low && !busy() && esp_timer_get_time() - s_busy_us > BACK_DOWN_US) set_low(true);
    }
}

void power_init(int rx_pin)
{
    s_rx = rx_pin;
    esp_pm_config_t c = {.max_freq_mhz = 240, .min_freq_mhz = 240, .light_sleep_enable = false};
    esp_pm_configure(&c);
    esp_pm_lock_create(ESP_PM_NO_LIGHT_SLEEP, 0, "rx", &s_awake);
    esp_pm_lock_create(ESP_PM_NO_LIGHT_SLEEP, 0, "tx", &s_tx);
    s_q = xQueueCreate(1, sizeof(bool));
    xTaskCreate(task, "power", 3072, NULL, 4, NULL);
}
