/*
 * The Dial's own alerts for the notification centre (sheets.c): timer done,
 * battery, later the house. The iPhone's notifications stay in notif.c and
 * the centre shows both. UI task only.
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <time.h>

#define ALERTS_MAX 12

typedef struct {
    uint32_t id;
    const char *icon; /* a dial_icons_56 / 22 glyph */
    uint32_t color;
    char title[40];
    char msg[96];
    time_t at;
} alert_t;

void alerts_post(const char *icon, uint32_t color, const char *title, const char *msg);
int alerts_list(alert_t *out, int max); /* newest first */
void alerts_clear(uint32_t id);
void alerts_clear_all(void);
int alerts_unseen(void);  /* posted since the centre was last opened */
void alerts_seen(void);
void alerts_bump(void);   /* an iPhone notice came: counts as unseen */

/* Não perturbe (Central de controle): no toast or buzz for the iPhone's notifications. */
bool alerts_dnd(void);
void alerts_set_dnd(bool on);
