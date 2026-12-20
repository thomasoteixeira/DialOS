#include "dialink_node.h"

#include <stdlib.h>
#include <string.h>

#include "esp_chip_info.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_random.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static const char *TAG = "dl_node";

struct dl_node {
    dl_node_cfg_t cfg;
    dl_link_t link;
    SemaphoreHandle_t lock;
    uint32_t boot_id;

    bool have_peer;
    dl_hello_t peer;
    int64_t last_rx_us;
    bool peer_alive_reported;

    dl_test_counters_t test;
    uint32_t peer_reboots;
    uint32_t last_rtt_us;

    TaskHandle_t hk_task;

    /* stream generator */
    TaskHandle_t stream_task;
    dl_stream_cfg_t stream;
    volatile bool stream_run;
};

static uint32_t now_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

/* Copies into a fixed NUL-padded wire field (not necessarily NUL-terminated). */
static void copy_padded(char *dst, size_t cap, const char *src)
{
    size_t n = strnlen(src, cap);
    memcpy(dst, src, n);
    memset(dst + n, 0, cap - n);
}

static void lock(dl_node_t *n)
{
    xSemaphoreTakeRecursive(n->lock, portMAX_DELAY);
}

static void unlock(dl_node_t *n)
{
    xSemaphoreGiveRecursive(n->lock);
}

static bool link_write(const uint8_t *data, size_t len, void *ctx)
{
    dl_node_t *n = ctx;
    return n->cfg.write(data, len, n->cfg.transport_ctx);
}

void dl_node_fill_hello(dl_node_t *n, dl_hello_t *h)
{
    memset(h, 0, sizeof(*h));
    esp_chip_info_t ci;
    esp_chip_info(&ci);
    h->proto_version = DL_PROTO_VERSION;
    h->role = n->cfg.role;
    h->chip = (uint8_t)ci.model;
    h->chip_rev = (uint8_t)(ci.revision > 255 ? 255 : ci.revision);
    h->boot_id = n->boot_id;
    h->uptime_ms = now_ms();
    esp_read_mac(h->mac, ESP_MAC_BASE);
    h->max_payload = DL_MAX_PAYLOAD;
    copy_padded(h->fw_name, sizeof(h->fw_name), n->cfg.fw_name ? n->cfg.fw_name : "?");
    copy_padded(h->fw_version, sizeof(h->fw_version), n->cfg.fw_version ? n->cfg.fw_version : "0.0.0");
    h->caps_bitmap = (1u << DL_SVC_SYS) | (1u << DL_SVC_TEST);
    for (size_t i = 0; i < n->cfg.n_caps; i++) {
        if (n->cfg.caps[i].service < 32) {
            h->caps_bitmap |= 1u << n->cfg.caps[i].service;
        }
    }
}

dl_err_t dl_node_send(dl_node_t *n, uint16_t type, uint8_t flags, dl_prio_t prio,
                      const void *payload, size_t len, bool reliable, uint16_t *out_seq)
{
    lock(n);
    dl_err_t e = dl_link_send(&n->link, type, flags, prio, payload, len, reliable, out_seq);
    unlock(n);
    return e;
}

dl_err_t dl_node_respond(dl_node_t *n, const dl_frame_t *req, uint16_t type, bool error,
                         const void *payload, size_t len)
{
    lock(n);
    dl_err_t e = dl_link_respond(&n->link, req, type, error, payload, len);
    unlock(n);
    return e;
}

dl_err_t dl_node_result(dl_node_t *n, const dl_frame_t *req, int16_t code, const char *msg)
{
    dl_result_t r = {.code = code};
    if (msg) {
        copy_padded(r.msg, sizeof(r.msg), msg);
    }
    return dl_node_respond(n, req, DL_SYS_RESULT, code != 0, &r, sizeof(r));
}

void dl_node_set_heartbeat(dl_node_t *n, uint32_t ms)
{
    if (!ms || ms == n->cfg.heartbeat_ms) return;
    n->cfg.heartbeat_ms = ms;
    /* beat now on the new rhythm instead of finishing a long wait */
    if (n->hk_task) xTaskAbortDelay(n->hk_task);
}

bool dl_node_peer_alive(dl_node_t *n)
{
    uint32_t hb = n->cfg.heartbeat_ms;
    return n->have_peer && (esp_timer_get_time() - n->last_rx_us) < (int64_t)hb * 3000;
}

bool dl_node_peer_info(dl_node_t *n, dl_hello_t *out)
{
    lock(n);
    bool ok = n->have_peer;
    if (ok) {
        *out = n->peer;
    }
    unlock(n);
    return ok;
}

void dl_node_get_stats(dl_node_t *n, dl_node_stats_t *out)
{
    lock(n);
    out->link = n->link.stats;
    out->rx = n->link.dec.stats;
    out->test = n->test;
    out->test.rx_frames = n->link.stats.rx_frames;
    out->test.rx_crc_errors = n->link.dec.stats.err_crc;
    out->test.rx_cobs_errors = n->link.dec.stats.err_cobs;
    out->test.rx_overflows = n->link.dec.stats.err_overflow;
    out->test.tx_retransmits = n->link.stats.tx_retransmits;
    out->test.tx_give_ups = n->link.stats.tx_give_ups;
    out->peer_reboots = n->peer_reboots;
    out->last_rtt_us = n->last_rtt_us;
    unlock(n);
}

dl_err_t dl_node_ping(dl_node_t *n)
{
    uint32_t t0 = (uint32_t)esp_timer_get_time();
    return dl_node_send(n, DL_TEST_PING, 0, DL_PRIO_HIGH, &t0, sizeof(t0), true, NULL);
}

/* ------------------------------------------------------------ stream generator */

static void stream_task(void *arg)
{
    dl_node_t *n = arg;
    uint8_t buf[DL_MAX_PAYLOAD];
    uint32_t counter = 0;
    uint16_t len = n->stream.payload_len;
    if (len < 4) {
        len = 4;
    }
    if (len > DL_MAX_PAYLOAD) {
        len = DL_MAX_PAYLOAD;
    }
    TickType_t period = n->stream.rate_hz ? pdMS_TO_TICKS(1000 / n->stream.rate_hz) : 0;
    if (n->stream.rate_hz && period == 0) {
        period = 1;
    }
    TickType_t last = xTaskGetTickCount();
    while (n->stream_run && (n->stream.count == 0 || counter < n->stream.count)) {
        memcpy(buf, &counter, 4);
        /* Deterministic pattern so the receiver can verify every byte. */
        for (uint16_t i = 4; i < len; i++) {
            buf[i] = (uint8_t)(counter * 31u + i);
        }
        dl_err_t e = dl_node_send(n, DL_TEST_STREAM_DATA, DL_F_EVENT, DL_PRIO_BULK, buf, len,
                                  n->stream.reliable, NULL);
        if (e == DL_OK) {
            counter++;
            n->test.stream_sent++;
        } else {
            vTaskDelay(1); /* window full: back off */
            continue;
        }
        if (period) {
            xTaskDelayUntil(&last, period);
        } else if ((counter & 0x0F) == 0) {
            taskYIELD();
        }
    }
    n->stream_run = false;
    n->stream_task = NULL;
    vTaskDelete(NULL);
}

/* ------------------------------------------------------------ receive path */

static void handle_peer_hello(dl_node_t *n, const dl_frame_t *f)
{
    dl_hello_t h = {0};
    memcpy(&h, f->payload, f->len < sizeof(h) ? f->len : sizeof(h));
    bool rebooted = n->have_peer && h.boot_id != n->peer.boot_id;
    bool first = !n->have_peer;
    n->peer = h;
    n->have_peer = true;
    if (rebooted) {
        n->peer_reboots++;
        ESP_LOGW(TAG, "peer rebooted (boot_id %08" PRIx32 ")", h.boot_id);
    }
    if ((first || rebooted) && n->cfg.on_peer) {
        n->cfg.on_peer(n, &h, rebooted, n->cfg.app_ctx);
    }
}

static void deliver(const dl_frame_t *f, void *ctx)
{
    dl_node_t *n = ctx;
    bool is_resp = f->hdr.flags & DL_F_RESPONSE;

    switch (f->hdr.type) {
    case DL_SYS_HELLO:
        handle_peer_hello(n, f);
        if (!is_resp) {
            dl_hello_t me;
            dl_node_fill_hello(n, &me);
            dl_link_respond(&n->link, f, DL_SYS_HELLO, false, &me, sizeof(me));
        }
        return;
    case DL_SYS_GET_INFO:
        if (!is_resp) {
            dl_hello_t me;
            dl_node_fill_hello(n, &me);
            dl_link_respond(&n->link, f, DL_SYS_GET_INFO, false, &me, sizeof(me));
            return;
        }
        break;
    case DL_SYS_GET_CAPS:
        if (!is_resp) {
            dl_cap_t caps[32];
            size_t k = 0;
            caps[k++] = (dl_cap_t){.service = DL_SVC_SYS, .version = 1, .state = 1};
            caps[k++] = (dl_cap_t){.service = DL_SVC_TEST, .version = 1, .state = 1};
            for (size_t i = 0; i < n->cfg.n_caps && k < 32; i++) {
                caps[k++] = n->cfg.caps[i];
            }
            dl_link_respond(&n->link, f, DL_SYS_GET_CAPS, false, caps, k * sizeof(dl_cap_t));
            return;
        }
        break;
    case DL_SYS_GET_STATUS:
        if (!is_resp) {
            dl_status_t s = {
                .uptime_ms = now_ms(),
                .free_heap = esp_get_free_heap_size(),
                .min_free_heap = esp_get_minimum_free_heap_size(),
                .cpu_load_pct = 255,
                .reset_reason = (uint8_t)esp_reset_reason(),
            };
            dl_link_respond(&n->link, f, DL_SYS_GET_STATUS, false, &s, sizeof(s));
            return;
        }
        break;
    case DL_SYS_GET_STATS:
        if (!is_resp) {
            dl_node_stats_t st;
            dl_node_get_stats(n, &st);
            dl_link_respond(&n->link, f, DL_SYS_GET_STATS, false, &st.test, sizeof(st.test));
            return;
        }
        break;
    case DL_SYS_HEARTBEAT:
        return; /* liveness is tracked for every frame */
    case DL_SYS_REBOOT:
        if (!is_resp) {
            dl_node_result(n, f, 0, "rebooting");
            dl_link_tick(&n->link, now_ms());
            vTaskDelay(pdMS_TO_TICKS(50));
            esp_restart();
        }
        break;
    case DL_TEST_PING:
        if (!is_resp) {
            n->test.ping_count++;
            dl_link_respond(&n->link, f, DL_TEST_PING, false, f->payload, f->len);
        } else if (f->len >= 4) {
            uint32_t t0;
            memcpy(&t0, f->payload, 4);
            n->last_rtt_us = (uint32_t)esp_timer_get_time() - t0;
        }
        return;
    case DL_TEST_ECHO:
        if (!is_resp) {
            n->test.echo_count++;
            dl_link_respond(&n->link, f, DL_TEST_ECHO, false, f->payload, f->len);
            return;
        }
        break;
    case DL_TEST_STREAM_START:
        if (!is_resp) {
            if (n->stream_task) {
                dl_node_result(n, f, -16, "busy");
                return;
            }
            memset(&n->stream, 0, sizeof(n->stream));
            memcpy(&n->stream, f->payload, f->len < sizeof(n->stream) ? f->len : sizeof(n->stream));
            n->stream_run = true;
            BaseType_t ok = xTaskCreate(stream_task, "dl_stream", 4096 + DL_MAX_PAYLOAD, n,
                                        n->cfg.task_prio > 1 ? n->cfg.task_prio - 1 : 1,
                                        &n->stream_task);
            dl_node_result(n, f, ok == pdPASS ? 0 : -12, ok == pdPASS ? "started" : "no mem");
            return;
        }
        break;
    case DL_TEST_STREAM_STOP:
        if (!is_resp) {
            n->stream_run = false;
            dl_node_result(n, f, 0, "stopping");
            return;
        }
        break;
    case DL_TEST_GET_COUNTERS:
        if (!is_resp) {
            dl_node_stats_t st;
            dl_node_get_stats(n, &st);
            dl_link_respond(&n->link, f, DL_TEST_GET_COUNTERS, false, &st.test, sizeof(st.test));
            return;
        }
        break;
    default:
        break;
    }
    if (n->cfg.on_frame) {
        n->cfg.on_frame(n, f, n->cfg.app_ctx);
    }
}

static void rx_task(void *arg)
{
    dl_node_t *n = arg;
    uint8_t buf[256];
    for (;;) {
        int r = n->cfg.read(buf, sizeof(buf), 5, n->cfg.transport_ctx);
        lock(n);
        if (r > 0) {
            uint32_t before = n->link.dec.stats.frames_ok;
            dl_link_rx(&n->link, buf, (size_t)r);
            if (n->link.dec.stats.frames_ok != before) {
                n->last_rx_us = esp_timer_get_time();
            }
        }
        dl_link_tick(&n->link, now_ms());
        unlock(n);
        if (r < 0) {
            vTaskDelay(pdMS_TO_TICKS(10));
        }
    }
}

static void housekeeping_task(void *arg)
{
    dl_node_t *n = arg;
    TickType_t last = xTaskGetTickCount();
    for (;;) {
        xTaskDelayUntil(&last, pdMS_TO_TICKS(n->cfg.heartbeat_ms));
        TickType_t t = xTaskGetTickCount();
        if ((int32_t)(last - t) > 0) last = t; /* woken early (dl_node_set_heartbeat): count from now */
        bool alive = dl_node_peer_alive(n);
        if (!n->have_peer || !alive) {
            /* Keep introducing ourselves until the peer answers. */
            dl_hello_t me;
            dl_node_fill_hello(n, &me);
            dl_node_send(n, DL_SYS_HELLO, 0, DL_PRIO_CONTROL, &me, sizeof(me), false, NULL);
        } else {
            dl_status_t s = {.uptime_ms = now_ms(), .free_heap = esp_get_free_heap_size(),
                             .min_free_heap = esp_get_minimum_free_heap_size(),
                             .cpu_load_pct = 255};
            dl_node_send(n, DL_SYS_HEARTBEAT, DL_F_EVENT, DL_PRIO_CONTROL, &s, sizeof(s), false,
                         NULL);
        }
        if (n->peer_alive_reported && !alive) {
            ESP_LOGW(TAG, "peer lost");
            lock(n);
            dl_link_reset(&n->link);
            unlock(n);
            if (n->cfg.on_peer_lost) {
                n->cfg.on_peer_lost(n, n->cfg.app_ctx);
            }
        }
        n->peer_alive_reported = alive;
    }
}

dl_node_t *dl_node_start(const dl_node_cfg_t *cfg)
{
    dl_node_t *n = calloc(1, sizeof(*n));
    if (!n) {
        return NULL;
    }
    n->cfg = *cfg;
    if (!n->cfg.heartbeat_ms) {
        n->cfg.heartbeat_ms = 1000;
    }
    if (!n->cfg.task_stack) {
        n->cfg.task_stack = 6144;
    }
    if (!n->cfg.task_prio) {
        n->cfg.task_prio = 10;
    }
    n->boot_id = esp_random();
    n->lock = xSemaphoreCreateRecursiveMutex();
    dl_link_cfg_t lc = {
        .write = link_write,
        .deliver = deliver,
        .ctx = n,
        .retry_timeout_ms = cfg->retry_timeout_ms,
        .max_retries = cfg->max_retries,
    };
    dl_link_init(&n->link, &lc);

    BaseType_t core = cfg->core < 0 ? tskNO_AFFINITY : cfg->core;
    xTaskCreatePinnedToCore(rx_task, "dl_rx", n->cfg.task_stack, n, n->cfg.task_prio, NULL, core);
    xTaskCreatePinnedToCore(housekeeping_task, "dl_hk", 4096, n, n->cfg.task_prio - 1, &n->hk_task, core);
    return n;
}
