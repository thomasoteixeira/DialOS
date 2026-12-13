/*
 * DialCore OTA from the S3 (level 3): get the image (GitHub release or web
 * upload) into PSRAM, check it, then stream it over DialLink.
 */
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "net.h" /* ota_phase_t */

#define DCOTA_DEFAULT_URL "https://github.com/thomasoteixeira/dialos/releases/latest/download/dialcore-diag.bin"

esp_err_t dcota_start_url(const char *url); /* NULL = latest release */
/* Takes ownership of `img` (heap_caps_malloc'd, PSRAM). */
esp_err_t dcota_start_buffer(uint8_t *img, size_t len);
ota_phase_t dcota_phase(int *pct, const char **msg, const char **version);
