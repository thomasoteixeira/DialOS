/* Desk companion: BLE HID (mouse wheel, keyboard shortcuts, media keys). See hid.c. */
#pragma once
#include <stdbool.h>
#include "dialink_node.h"

void hid_init(dl_node_t *node);
void hid_gatt_register(void); /* ble.c, between nimble_port_init and the host start */
void hid_on_sync(void);       /* ble.c, host synced */
bool hid_enabled(void);
/* host_up: ble.c's lazy NimBLE start. */
bool hid_on_frame(dl_node_t *node, const dl_frame_t *f, int (*host_up)(void));
