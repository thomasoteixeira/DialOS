#pragma once
#include <stdbool.h>
#include <stdint.h>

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
    bool ap_manual;     /* setup opened from Ajustes (not for lack of a network) */
    int ap_clients;     /* phones on the setup network */
    int saved_n;        /* saved networks */
    uint32_t join_gen;  /* bumped when a network chosen on the setup page connected */
    char wifi_msg[64];  /* last connection news, PT-BR ("senha errada para X") */
} net_state_t;

/* OTA_UPTODATE: the source already has the version that is running (nothing done). */
typedef enum { OTA_IDLE = 0, OTA_RECEIVING, OTA_VERIFYING, OTA_REBOOTING, OTA_FAILED, OTA_UPTODATE } ota_phase_t;

void net_start(void);
/* Wi-Fi radio on/off (energy.c: off with the screen dark on battery). */
void net_radio(bool on);
bool net_radio_off(void);
void net_get_state(net_state_t *out);
int ota_progress(void);
ota_phase_t ota_phase(const char **msg, const char **version);
void ota_confirm_if_healthy(void);
/* Starts a download-and-install from `url` (NULL = the GitHub release). */
esp_err_t ota_start_url(const char *url);
void wifi_scan_run(void);
/* Survey: networks per Wi-Fi channel 1..14 (passive). Returns how many, -1 = failed. */
int wifi_scan_channels(int cnt[15], int best[15]);
/* Open (true) or close the Wi-Fi setup network with its QR code and page. */
void net_wifi_setup(bool open);
