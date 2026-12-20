/*
 * dialink_node — DialLink endpoint for FreeRTOS (ESP-IDF).
 *
 * Owns one dl_link_t, a receive task and a tick task, and answers the
 * mandatory SYS and TEST messages itself (HELLO, GET_INFO, GET_CAPS,
 * GET_STATUS, GET_STATS, REBOOT, PING, ECHO, STREAM, COUNTERS), so every
 * DialOS peer — DialCore, the ZProbe radio, the diagnostics firmware —
 * speaks the same baseline without duplicating code.
 *
 * Everything else is handed to `on_frame`. Callbacks run in the node's
 * receive task with the link lock held; they may call dl_node_send/respond
 * (the lock is recursive) but must not block.
 */
#pragma once

#include "dialink.h"
#include "dialink_msgs.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct dl_node dl_node_t;

typedef struct {
    const char *fw_name;
    const char *fw_version;
    uint8_t role; /* DL_ROLE_* */

    /* Transport. read() blocks up to timeout_ms and returns bytes read (0 on timeout, <0 on error). */
    int (*read)(uint8_t *buf, size_t cap, uint32_t timeout_ms, void *ctx);
    bool (*write)(const uint8_t *data, size_t len, void *ctx);
    void *transport_ctx;

    /* Application hooks (all optional). */
    void (*on_frame)(dl_node_t *node, const dl_frame_t *frame, void *ctx);
    void (*on_peer)(dl_node_t *node, const dl_hello_t *peer, bool rebooted, void *ctx);
    void (*on_peer_lost)(dl_node_t *node, void *ctx);
    void *app_ctx;

    const dl_cap_t *caps; /* services offered beyond SYS/TEST */
    size_t n_caps;

    uint32_t heartbeat_ms;     /* 0 = 1000 */
    uint32_t retry_timeout_ms; /* 0 = 50 */
    uint8_t max_retries;       /* 0 = 5 */
    uint32_t task_stack;       /* 0 = 6144 */
    uint8_t task_prio;         /* 0 = 10 */
    int core;                  /* -1 = no affinity */
} dl_node_cfg_t;

dl_node_t *dl_node_start(const dl_node_cfg_t *cfg);

dl_err_t dl_node_send(dl_node_t *n, uint16_t type, uint8_t flags, dl_prio_t prio,
                      const void *payload, size_t len, bool reliable, uint16_t *out_seq);
dl_err_t dl_node_respond(dl_node_t *n, const dl_frame_t *req, uint16_t type, bool error,
                         const void *payload, size_t len);
dl_err_t dl_node_result(dl_node_t *n, const dl_frame_t *req, int16_t code, const char *msg);

/* Changes the heartbeat (and so the "alive" window, 3 beats) at run time;
 * both ends must move together (low power: both slow down). */
void dl_node_set_heartbeat(dl_node_t *n, uint32_t ms);
/* True if the peer said HELLO and was heard from within 3 heartbeats. */
bool dl_node_peer_alive(dl_node_t *n);
/* Copies the peer's last HELLO. Returns false if none yet. */
bool dl_node_peer_info(dl_node_t *n, dl_hello_t *out);

typedef struct {
    dl_link_stats_t link;
    dl_rx_stats_t rx;
    dl_test_counters_t test;
    uint32_t peer_reboots;
    uint32_t last_rtt_us; /* last PING round trip measured by dl_node_ping */
} dl_node_stats_t;

void dl_node_get_stats(dl_node_t *n, dl_node_stats_t *out);

/* Sends PING; the RTT appears in stats.last_rtt_us when the answer arrives. */
dl_err_t dl_node_ping(dl_node_t *n);

/* Fills a HELLO describing this node (used by GET_INFO and on start). */
void dl_node_fill_hello(dl_node_t *n, dl_hello_t *h);

#ifdef __cplusplus
}
#endif
