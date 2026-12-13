#pragma once
#include <stdbool.h>

#include "esp_err.h"

typedef struct {
    bool connected;
    bool ap_mode;
    bool http_up;
    bool just_updated;
    char ssid[33];
    char ip[16];
    char ap_ssid[33];
    char ap_pass[12];
    int rssi;
} net_state_t;

/* OTA_UPTODATE: the source already has the version that is running (nothing done). */
typedef enum { OTA_IDLE = 0, OTA_RECEIVING, OTA_VERIFYING, OTA_REBOOTING, OTA_FAILED, OTA_UPTODATE } ota_phase_t;

void net_start(void);
void net_get_state(net_state_t *out);
int ota_progress(void);
ota_phase_t ota_phase(const char **msg, const char **version);
void ota_confirm_if_healthy(void);
/* Starts a download-and-install from `url` (NULL = the GitHub release). */
esp_err_t ota_start_url(const char *url);
void wifi_scan_run(void);
