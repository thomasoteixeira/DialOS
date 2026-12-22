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

/* ESP-NOW through DialCore's radio (DialLink service ESPNOW). The callbacks
 * run in the DialLink task: copy what you need and return. */
typedef struct {
    void (*rx)(const uint8_t mac[6], int8_t rssi, uint8_t ch, const uint8_t *data, size_t len);
    void (*mon)(const void *summary /* dl_wifi_mon_t */);
} link_espnow_cb_t;

void link_espnow_set_cb(const link_espnow_cb_t *cb); /* NULL = none */
int link_espnow_start(uint8_t channel, const char *magic, char *msg, size_t msg_len); /* 0 ok, <0 error */
int link_espnow_stop(void);
int link_espnow_channel(uint8_t channel);
bool link_espnow_tx(const uint8_t mac[6], const void *data, size_t len); /* NULL mac = broadcast */
int link_wifi_mon(bool on, const uint8_t ignore_mac[6]);
bool link_alive(void);
/* Passive BLE scan on DialCore (listens only). Returns 0 once it started;
   the result comes later as a bus event BUS_LINK/BUS_LINK_BLE (dl_ble_sum_t). */
int link_ble_scan(uint16_t ms);
/* DialCore low power (screen off, nothing using its radio): it sleeps between
   heartbeats. Returns 0 ok, <0 error (an old DialCore answers -38). */
int link_set_low_power(bool low);
/* DialCore low power and "the S3 sleeps" (light sleep: DialCore wakes it
 * with bursts, both beat every 5 s). -16: DialCore busy, it stays normal (only
 * the S3 part taken); ask again later. Only the state DialCore confirms is kept. */
int link_set_power(bool core_low, bool s3_sleeps);
bool link_s3_sleeps(void);
/* DialCore is up and new enough for the S3 to light-sleep. */
bool link_sleep_ok(void);

/* Desk companion: the Dial as a BLE HID device on DialCore (dialink_msgs.h).
   State changes also come as bus events BUS_LINK/BUS_LINK_HID. */
#include "dialink_msgs.h"
int link_hid_enable(bool on, bool notifications); /* waits for DialCore: not from the UI task */
int link_hid_forget(void);
dl_hid_state_t link_hid_state(void);
void link_hid_mouse(int8_t wheel, int8_t pan);
void link_hid_key(uint8_t mods, uint8_t key, bool hold_mods);
void link_hid_consumer(uint16_t usage);
bool link_notif_act(uint32_t uid, bool positive); /* ANCS action on the iPad/iPhone; false: not sent */
bool link_low_power(void);
/* DialCore confirmed its power state (false after a timeout or losing it:
   wake bursts go out meanwhile, and energy asks again). */
bool link_power_known(void);
uint32_t link_peer_gen(void); /* bumped on every DialCore HELLO (it rebooted: radio state lost) */
