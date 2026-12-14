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

/* Keeps DialCore on the same version as DialOS: once Wi-Fi and DialCore are
 * up, if the versions differ, installs dialcore-diag.bin from the release
 * tagged with DialOS's own version. Quiet when DialCore cannot take OTA. */
void dcota_autosync_start(void);
/* One line for Ajustes: "dialcore-diag 0.4.0", "atualizando 42%", ... */
const char *dcota_status_line(void);

/* True while DialCore is updated as step 2 of a DialOS update (overlay "2 de 2"). */
bool dcota_chained(void);
/* DialOS is already current: bring DialCore to the same version now (same overlay). */
void dcota_sync_now(void);
bool dcota_busy(void); /* downloading, sending or waiting for DialCore's reboot */
