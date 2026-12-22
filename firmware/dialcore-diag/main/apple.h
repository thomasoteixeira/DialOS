/* AMS (now playing) and ANCS (notifications) of the paired iPad/iPhone. See apple.c. */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "dialink_node.h"

struct os_mbuf;
void apple_init(dl_node_t *node);
void apple_start(uint16_t conn);     /* hid.c: the link is encrypted */
void apple_stop(void);
void apple_set_notifications(bool on); /* ANCS on/off (DL_BLE_HID_ENABLE flags) */               /* hid.c: disconnected */
bool apple_on_notify(uint16_t attr, struct os_mbuf *om); /* true = handled */
void apple_action(uint32_t uid, bool positive);
