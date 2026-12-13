#pragma once
#include <stdint.h>

/* Small persistent preferences (NVS namespace "dialos"). */
uint8_t settings_get_u8(const char *key, uint8_t def);
void settings_set_u8(const char *key, uint8_t v);
