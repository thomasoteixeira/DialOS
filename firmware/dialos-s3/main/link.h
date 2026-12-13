#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    bool alive;
    char peer[40];     /* "dialcore-diag 0.1.0" */
    uint32_t rtt_us;   /* last PING round trip */
    uint32_t knob2;    /* steps seen from DialCore's second knob */
    int32_t knob2_pos;
    uint32_t rx_frames, crc_errors, retries;
} link_state_t;

void link_start(void);
void link_get_state(link_state_t *out);
void link_ping(void);
void link_tone(uint16_t freq_hz, uint16_t ms);

/* Sends a reliable request and waits for its DL_SYS_RESULT. Returns the
 * result code (0 ok, <0 error; -110 timeout, -107 no DialCore). */
int link_request(uint16_t type, const void *payload, size_t len, uint32_t timeout_ms, char *msg, size_t msg_len);
const char *link_peer_version(void);
