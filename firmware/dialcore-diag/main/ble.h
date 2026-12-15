#pragma once
#include <stdbool.h>

#include "dialink_node.h"

void ble_init(dl_node_t *node);
/* Handles DL_SVC_BLE frames; false = not a BLE frame. */
bool ble_on_frame(dl_node_t *node, const dl_frame_t *f);
bool ble_busy(void);
void ble_down(void); /* stop the controller (low power); no-op while scanning */
