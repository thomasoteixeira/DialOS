/*
 * Low power, asked by DialOS when its screen is dark and nothing uses this
 * chip's radio (DL_SYS_POWER). CPU at 80 MHz and light sleep between
 * heartbeats; the RX line from the S3 wakes it (the S3 sends two bursts of
 * delimiters first, see link.c on the S3). Any radio, audio or OTA request
 * goes back to normal by itself.
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include "dialink_node.h"

void power_init(int rx_pin);
void power_set_node(dl_node_t *node); /* once DialLink is up */
bool power_on_frame(dl_node_t *node, const dl_frame_t *f);
bool power_tx_begin(void);   /* true: call power_tx_end() once sent */
void power_tx_end(void);
bool power_quiet(void);      /* low power and no recent traffic */
void power_rx_seen(size_t n); /* from the UART read: stay awake for the frame */
/* Frames to the S3 need wake bursts first (it may be in light sleep). */
bool power_peer_sleeps(void);
void power_peer_rebooted(void); /* DialOS restarted: back to normal until it asks */
