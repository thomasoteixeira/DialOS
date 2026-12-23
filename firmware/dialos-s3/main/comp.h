/*
 * Desk companion engine (docs/09, Fase 5): keeps DialCore's BLE HID on when
 * the user turned it on (setting "hid"), also after DialCore restarts. The
 * app "Mesa" (app_mesa.c) sends the input.
 */
#pragma once
#include <stdbool.h>

void comp_start(void);      /* after link_start */
bool comp_enabled(void);  /* the setting */
bool comp_active(void);   /* on right now: only while Mesa is open */
void comp_use(bool in_mesa); /* Mesa opened / closed: Bluetooth on / off */
void comp_set(bool on);     /* any task: saved, applied in the background */
void comp_refresh(void);    /* settings changed (notifications): sent to DialCore */
void comp_forget(void);     /* forget every paired iPad/iPhone */
