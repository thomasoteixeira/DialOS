#pragma once
#include <stdint.h>

/* Small persistent preferences (NVS namespace "dialos"). */
uint8_t settings_get_u8(const char *key, uint8_t def);
void settings_set_u8(const char *key, uint8_t v);

/* An option list's index under `key`; on first use taken from an older list
   under `old_key` (same value if the new list has it, else `def`). */
int settings_opt(const char *key, const char *old_key, const int *old, int n_old, int old_def, const int *opts, int n,
                 int def);
