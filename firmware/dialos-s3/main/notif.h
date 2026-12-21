/*
 * What the paired iPad/iPhone tells over BLE (DialCore's AMS/ANCS client):
 * now playing and the notifications. link.c feeds it; screens read copies.
 * Thread-safe (link task writes, UI task reads).
 */
#pragma once
#include <stdbool.h>
#include "dialink_msgs.h"

#define NOTIF_MAX 12

void notif_media_in(const dl_media_t *m);   /* link.c */
void notif_in(const dl_notif_t *n);         /* link.c; returns nothing, posts BUS_LINK_NOTIF */
bool notif_media(dl_media_t *out);          /* false: nothing from AMS */
int notif_list(dl_notif_t *out, int max);   /* newest first, the filter applied */
/* accept / decline or clear. The notification hides until the iPhone removes
   it; no removal within 6 s: it comes back (notif_take_failed). false: not sent. */
bool notif_act(uint32_t uid, bool positive);
bool notif_take_failed(void); /* an action the iPhone did not confirm, since the last call */
void notif_clear_all(void);                 /* link down */

/* Filter (Mesa > ajustes > Avisos): 0 todos, 1 mensagens e ligações, 2 desligados. */
int notif_filter(void);
void notif_filter_next(void);
const char *notif_filter_text(void);
bool notif_passes(const dl_notif_t *n);
const char *notif_app_name(const char *bundle); /* "com.apple.MobileSMS" -> "Mensagens" */
uint32_t notif_color(uint8_t category);
