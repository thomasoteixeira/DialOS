/*
 * Event bus: modules say what happened, whoever cares listens (docs/02).
 *
 * Instead of every screen polling every engine, a producer posts a small
 * event (Wi-Fi up, DialCore back, an OTA phase, a ZProbe notice...) and the
 * subscribers get it:
 *   - bus_on():    in the bus task (engines; must not block for long);
 *   - bus_on_ui(): in the UI task with the LVGL lock held (screens). A
 *                  screen subscribes when it opens and unsubscribes when it
 *                  closes, so an app in the background costs nothing.
 * bus_post() never blocks (full queue: the event is dropped and counted),
 * so it is safe from any task, including the UI one.
 *
 * Not esp_event: unsubscribing from the UI task while the loop waits for
 * the LVGL lock would deadlock. Here UI events are dispatched by the UI
 * task itself, so bus_off() from a screen is always safe.
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    BUS_NET = 1, /* Wi-Fi */
    BUS_LINK,    /* DialCore */
    BUS_OTA,
    BUS_POWER,
    BUS_HA,
    BUS_ZP,      /* ZProbe engine */
} bus_domain_t;

/* ids per domain */
enum { BUS_NET_UP = 1, BUS_NET_DOWN };                  /* no data */
enum { BUS_LINK_UP = 1, BUS_LINK_DOWN, BUS_LINK_BLE, BUS_LINK_HID, BUS_LINK_MEDIA, BUS_LINK_NOTIF };
/* UP: char version[16]; BLE: dl_ble_sum_t; HID: dl_hid_state_t; MEDIA: none (notif_media());
   NOTIF: bus_notif_t (the text: notif_list()) */
enum { BUS_OTA_PHASE = 1 };                             /* bus_ota_t */
enum { BUS_POWER_WARN = 1 };                            /* bus_text_t + haptic */
enum { BUS_HA_CONN = 1 };                               /* bus_ha_t */
enum { BUS_ZP_NOTICE = 1 };                             /* bus_text_t */

#define BUS_DATA_MAX 64

typedef struct {
    uint8_t src;   /* 1 DialOS, 2 DialCore */
    uint8_t phase; /* ota_phase_t */
} bus_ota_t;

typedef struct {
    uint8_t house, conn; /* ha_conn_t */
} bus_ha_t;

typedef struct {
    uint32_t uid;
    uint8_t event, category, flags; /* DL_NOTIF_*, DL_NCAT_*, DL_NOTIF_F_* */
} bus_notif_t;

typedef struct {
    uint8_t haptic; /* DIAL_HAPTIC_*, 0 = none */
    char text[BUS_DATA_MAX - 1];
} bus_text_t;

typedef void (*bus_cb_t)(uint8_t domain, uint8_t id, const void *data, size_t len, void *arg);
typedef int bus_sub_t; /* 0 = none */

void bus_start(void);     /* before the UI and every producer */
void bus_ui_attach(void); /* UI task, lock held: starts delivering bus_on_ui() events */
void bus_post(uint8_t domain, uint8_t id, const void *data, size_t len);
void bus_post_text(uint8_t domain, uint8_t id, uint8_t haptic, const char *text);
/* id 0 = every event of the domain. Returns 0 when the table is full. */
bus_sub_t bus_on(uint8_t domain, uint8_t id, bus_cb_t cb, void *arg);
bus_sub_t bus_on_ui(uint8_t domain, uint8_t id, bus_cb_t cb, void *arg);
void bus_off(bus_sub_t *s); /* sets *s to 0 */
uint32_t bus_dropped(void);
