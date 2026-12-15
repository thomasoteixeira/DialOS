#pragma once
#include <stdbool.h>

#include "dialink_node.h"

void espnow_init(dl_node_t *node);
/* Handles DL_SVC_ESPNOW frames; false = not an ESPNOW frame. */
bool espnow_on_frame(dl_node_t *node, const dl_frame_t *f);
void espnow_peer_lost(void);
bool espnow_active(void);
