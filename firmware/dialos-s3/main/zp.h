/*
 * ZProbe engine on the S3: talks ZF2 with the c6-probe through DialCore's
 * radio (ESP-NOW relay, link.c), feeds the lines to the shared core
 * (components/zprobe) and keeps the /zigbee files, like the Cardputer.
 * Runs while the ZProbe app is open (zp_start / zp_stop).
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>

#include "zp_core.h"

typedef enum {
    ZP_OFF = 0,
    ZP_NO_CORE,  /* DialCore does not answer, or its firmware has no ESP-NOW yet */
    ZP_HUNT,     /* listening on 1 and the work channel, waiting for the probe */
    ZP_MIG,      /* asked the probe to move to the work channel */
    ZP_VERIFY,   /* moved, waiting to hear it there */
    ZP_OK,
    ZP_STAY1,    /* the probe did not move: working on channel 1, no Wi-Fi monitor */
} zp_link_t;

typedef struct {
    zp_link_t link;
    int enow_ch, work_ch, zb_ch;
    int zb_ch_c6;       /* the channel the C6 says it is on, last heartbeat (0 = unknown or stale) */
    char probe_ver[16], c6_app[32];
    uint32_t fps;
    float air_pct;
    int live_n, routers;
    bool mon_on, mon_disabled;
    int wifi_pps, wifi_max;
    uint32_t enow_pk, enow_lost, cmd_ok, cmd_fail, ck_bad;
    uint32_t hb_age_ms; /* since the last heartbeat (H) */
    bool walking;
    int walk_pct;       /* 0..100 */
    bool baseline;
    bool sd;            /* files on the microSD (else internal memory) */
    int n_points, n_reg;
    uint32_t session;
    int op;             /* 0 idle, 1 survey, 2 scan */
    uint16_t pan;
    bool ch_auto, scanned; /* no channel= in config.txt; SCAN done */
    char msg[64];       /* last notice ("C6 sumiu, procurando...") */
    uint32_t msg_gen;
} zp_status_t;

typedef struct {
    char label[24];
    char type;
    int median, age_s;
    bool mmw;
} zp_live_row_t;

typedef struct {
    char loc[32];
    int b_score, b_interf, a_score, a_interf; /* -1 = not measured */
    bool b_partial, a_partial; /* the capture was partial (scored, flagged) */
    bool b_cable, a_cable;     /* measured by the Cardputer over the cable (per frame, not 1 s summaries) */
} zp_point_t;

void zp_start(void);
void zp_stop(void);
bool zp_busy(void); /* measuring a point: keep the screen on */
bool zp_active(void); /* the app is open: DialCore's radio is in use */
void zp_status(zp_status_t *out);
int zp_live_rows(zp_live_row_t *rows, int max);

int zp_points(zp_point_t *out, int max);
bool zp_walk_begin(const char *loc);
void zp_walk_cancel(void);
/* The last result (true once a measurement finished since zp_start). */
bool zp_last_result(zp_result_t *r, char loc[32], zp_live_row_t talk[8]);
void zp_set_phase(bool baseline);
void zp_beacon(void); /* BEACON now (Ao vivo: everyone in range answers) */

/* Interferência: energy on Zigbee 11..26 (C6 SURVEY) + Wi-Fi per channel (S3). */
typedef struct {
    bool busy, have, wifi;
    int channel;                  /* the network's channel */
    int ed[16], ed_avg[16];       /* dBm, -128 = no reading; index = channel - 11 */
    int wifi_n[16], wifi_best[16];
    int cleanest;                 /* channel, -1 = unknown */
    bool ble, ble_busy;           /* passive BLE scan (DialCore), after the rest */
    int ble_devices, ble_near, ble_best;
} zp_survey_t;

void zp_survey(void);             /* start (ignored while one runs) */
bool zp_survey_get(zp_survey_t *out);
void zp_scan(void);               /* find the network again (SCAN) and follow it */
