/*
 * Dial PIN for secure actions (disarm, unlock, open the gate).
 *
 * 4-6 digits, set from the web UI. Stored as SHA-256(salt || PIN) in NVS
 * namespace "sec". A 4-6 digit PIN cannot resist an offline search of a
 * flash dump: what protects it is the attempt limit here (3 wrong in a row
 * = 5 min lock, the count survives a reboot) and, later, encrypted NVS.
 */
#pragma once
#include <stdbool.h>

typedef enum { PIN_OK, PIN_WRONG, PIN_LOCKED, PIN_NOT_SET } pin_result_t;

bool pin_is_set(void);
int pin_length(void); /* 0 when not set */
pin_result_t pin_check(const char *pin);
int pin_locked_seconds(void); /* 0 = not locked */
/* Web UI: `old` must match when a PIN is already set. */
pin_result_t pin_change(const char *old, const char *pin);
