#pragma once
#include <stdbool.h>

#include "dialink_node.h"

void dc_ota_init(dl_node_t *node);
/* Takes DL_SVC_OTA requests (except CONFIRM). Returns true if handled. */
bool dc_ota_frame(dl_node_t *node, const dl_frame_t *f);
bool dc_ota_active(void);
