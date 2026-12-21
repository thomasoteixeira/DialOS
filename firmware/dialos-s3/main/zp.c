/*
 * ZProbe engine (see zp.h). Ported from the Cardputer app
 * (thomasoteixeira/zigbee-probe, cardputer/src/main.cpp v0.7):
 *
 *   ESP-NOW ZF2   'L' seq16 + lines from the probe, 'C' seq8 + command,
 *                 'A' seq8 confirmation. A command is resent every 70 ms
 *                 until its 'A' (or 4 s); KA every 3 s keeps the probe on the
 *                 work channel (it falls back to 1 after 12 s of silence).
 *                 Probe 0.9.6+: one controller (MAC) owns the probe; others
 *                 get 'Y' seq8 (busy). We lock on one probe MAC and only
 *                 take another after 20 s without ours (v0.25.1).
 *   channels      the probe meets on Wi-Fi 1; we ask WCH <work> (13 for
 *                 Zigbee 25), the channel the Wi-Fi monitor measures.
 *                 Hunting alternates 1 <-> work every 2 s (enowLinkTick).
 *   files         /zigbee on the microSD, the same names and columns.
 *
 * The radio is DialCore's (link.c relay): the S3 never leaves the home
 * Wi-Fi. Everything here runs in one task; the DialLink callbacks only copy
 * bytes into a stream buffer.
 */
#include "zp.h"

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "dial_bsp.h"
#include "dialink_msgs.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_mac.h"
#include "esp_app_desc.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/stream_buffer.h"
#include "freertos/task.h"
#include "dcota.h"
#include "bus.h"
#include "link.h"
#include "net.h"

static const char *TAG = "zprobe";

#define MEET_CH 1
#define POINTS_MAX 80
#define CMDQ 8
#define FILES_URL "https://raw.githubusercontent.com/thomasoteixeira/zigbee-probe/main/sd/zigbee/"

static const uint8_t MAGIC[3] = {'Z', 'F', '2'};

static zp_core_t *z;
static SemaphoreHandle_t s_mx;
static StreamBufferHandle_t s_rx;
static TaskHandle_t s_task;
static volatile bool s_run;

/* written by the DialLink callbacks */
static volatile uint32_t s_pk, s_lost, s_ovf;
static uint32_t s_wk_pk0, s_wk_lost0; /* at the start of the point */
static volatile uint16_t s_last_seq;
static volatile bool s_seq_reset = true;
static volatile int s_ack = -1;
static uint8_t s_c6mac[6];
static volatile bool s_c6mac_ok;
static volatile uint32_t s_c6mac_rx;   /* last packet from the locked probe (ms) */
static volatile int s_ack_busy = -1;   /* 'Y': probe owned by another controller */
static volatile bool s_mon_new;
static dl_wifi_mon_t s_mon;

/* engine state (task + s_mx) */
static zp_link_t s_link;
static int s_enow_ch = MEET_CH, s_work_ch = 13, s_mig_fails;
static uint32_t s_en_t, s_hop_t;
static bool s_mon_on, s_mon_disabled;
static int s_mon_conflicts;
static uint32_t s_mon_t0;
static int s_wifi_pps, s_wifi_max = -127;
static char s_cmdq[CMDQ][40];
static int s_cmdq_n;
static char s_cmd[40];
static bool s_cmd_busy, s_wch_done;
static uint8_t s_cmd_seq;
static uint32_t s_cmd_t0, s_cmd_tx, s_cmd_ok, s_cmd_fail;
static char s_msg[64];
static uint32_t s_msg_gen;

/* files */
static char s_dir[24];
static bool s_sd, s_loaded;
static char (*s_points)[32];
static int s_npoints;
static bool s_baseline = true;
static uint32_t s_session, s_point;
static zp_point_t *s_pt;
static int s_npt;

/* SURVEY (energy 11..26 + Wi-Fi per channel) and SCAN (find the network) */
typedef enum { OP_NONE, OP_SURVEY, OP_SURVEY_WIFI, OP_SURVEY_BLE, OP_SCAN } op_t;
static op_t s_op;
static uint32_t s_op_t0, s_grace_until;
static bool s_survey_req, s_scan_req;

/* Passive BLE scan on DialCore (BLE advertising sits next to Zigbee 11, on 15
   and on 26): after the Interferência survey and after each point, never
   during the 30 s of a measurement. Saved apart in ble.csv, so the summary
   CSV stays the same as the Cardputer's. */
#define BLE_SCAN_MS 3000
enum { BLE_IDLE, BLE_SURVEY, BLE_POINT };
static dl_ble_sum_t s_ble_rx;          /* last summary (bus task writes, under s_mx) */
static uint32_t s_ble_gen, s_ble_wait; /* bumped per summary; gen we wait to pass */
static int s_ble_kind;                 /* BLE_* in progress */
static bool s_ble_req;                 /* start it (outside the lock) */
static uint32_t s_ble_t0;
static int s_ble_point;
static char s_ble_loc[32];
static bool s_ble_have;                /* survey: a BLE result */
static dl_ble_sum_t s_ble;             /* survey: its result */
static bus_sub_t s_ble_sub;
static bool s_ch_auto, s_pan_set, s_scanned;
static int s_wn[27], s_wb[27]; /* Wi-Fi networks reaching each Zigbee channel */
static bool s_wifi_have;

/* point measurement */
static char s_loc[32];
static int s_beacons, s_eds;
static bool s_have_res;
static zp_result_t s_res;
static char s_res_loc[32];

static uint32_t now_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

static void notice(const char *m)
{
    snprintf(s_msg, sizeof(s_msg), "%s", m);
    s_msg_gen++;
    ESP_LOGI(TAG, "%s", m);
    bus_post_text(BUS_ZP, BUS_ZP_NOTICE, 0, m);
}

/* ------------------------------------------------------------ DialLink callbacks */

static void on_rx(const uint8_t mac[6], int8_t rssi, uint8_t ch, const uint8_t *d, size_t n)
{
    if (n < 5 || memcmp(d, MAGIC, 3) != 0) return;
    /* probe 0.9.6: stay with one probe (MAC); another one only after 20 s of silence */
    uint32_t t = now_ms();
    if (s_c6mac_ok && memcmp(mac, s_c6mac, 6)) {
        if (d[3] != 'L' || t - s_c6mac_rx < 20000) return;
        memcpy(s_c6mac, mac, 6);
        s_seq_reset = true;
        if (z) z->ck_seen = false;   /* another probe may be older (no checksum) */
    }
    if (s_c6mac_ok) s_c6mac_rx = t;
    if (d[3] == 'A' || d[3] == 'Y') {
        if (!s_c6mac_ok) return;
        if (d[3] == 'A') s_ack = d[4];
        else s_ack_busy = d[4];
        return;
    }
    if (d[3] != 'L' || n < 7) return;
    if (!s_c6mac_ok) {
        memcpy(s_c6mac, mac, 6);
        s_c6mac_rx = t;
        s_c6mac_ok = true;
    }
    uint16_t seq = d[4] | (d[5] << 8);
    if (s_seq_reset) s_seq_reset = false;
    else {
        uint16_t gap = seq - s_last_seq;
        if (gap >= 1 && gap < 500) s_lost += gap - 1; /* huge gap = the probe rebooted */
    }
    s_last_seq = seq;
    s_pk++;
    if (s_rx && xStreamBufferSend(s_rx, d + 6, n - 6, 0) < n - 6) s_ovf++;
}

static void on_mon(const void *p)
{
    memcpy(&s_mon, p, sizeof(s_mon));
    s_mon_new = true;
}

static const link_espnow_cb_t s_cb = {.rx = on_rx, .mon = on_mon};

/* ------------------------------------------------------------ commands (enowCmdTick) */

static void cmd_send_cur(void)
{
    uint8_t b[64];
    memcpy(b, MAGIC, 3);
    b[3] = 'C';
    b[4] = s_cmd_seq;
    char c[48];
    zp_with_ck(s_cmd, c, sizeof(c));
    size_t n = strlen(c);
    if (n > sizeof(b) - 5) n = sizeof(b) - 5;
    memcpy(b + 5, c, n);
    link_espnow_tx(NULL, b, 5 + n);
}

static void cmd(const char *c)
{
    bool ka = !strcmp(c, "KA");
    if (ka && (s_cmd_busy || s_cmdq_n)) return; /* any command is a keepalive */
    if (s_cmdq_n < CMDQ) snprintf(s_cmdq[s_cmdq_n++], sizeof(s_cmdq[0]), "%s", c);
}

static void cmd_tick(uint32_t now)
{
    if (s_cmd_busy) {
        if (s_ack_busy == s_cmd_seq) {
            s_cmd_busy = false;
            s_cmd_fail++;
            if (!strncmp(s_cmd, "WCH", 3)) s_wch_done = true;
            notice("sonda ocupada por outro controlador");
        } else if (s_ack == s_cmd_seq) {
            s_cmd_busy = false;
            s_cmd_ok++;
            if (!strncmp(s_cmd, "WCH", 3)) s_wch_done = true;
        } else if (now - s_cmd_t0 > 4000) {
            s_cmd_busy = false;
            s_cmd_fail++;
            if (!strncmp(s_cmd, "WCH", 3)) s_wch_done = true;
            if (strcmp(s_cmd, "KA")) {
                char m[64];
                snprintf(m, sizeof(m), "C6 não confirmou: %.30s", s_cmd);
                notice(m);
            }
        } else if (now - s_cmd_tx >= 70) {
            cmd_send_cur();
            s_cmd_tx = now;
        }
    }
    if (!s_cmd_busy && s_cmdq_n) {
        snprintf(s_cmd, sizeof(s_cmd), "%s", s_cmdq[0]);
        memmove(s_cmdq[0], s_cmdq[1], sizeof(s_cmdq[0]) * (CMDQ - 1));
        s_cmdq_n--;
        s_cmd_seq++;
        s_ack_busy = -1;
        cmd_send_cur();
        s_cmd_t0 = s_cmd_tx = now;
        s_cmd_busy = true;
    }
}

/* ------------------------------------------------------------ channels (enowLinkTick) */

static void set_ch(int ch)
{
    s_enow_ch = ch;
    link_espnow_channel((uint8_t)ch);
}

static void mon_start(void)
{
    if (s_mon_on || s_mon_disabled || s_enow_ch != s_work_ch) return;
    if (link_wifi_mon(true, s_c6mac_ok ? s_c6mac : NULL) == 0) {
        s_mon_on = true;
        s_mon_t0 = now_ms();
    }
}

static void mon_stop(void)
{
    if (!s_mon_on) return;
    link_wifi_mon(false, NULL);
    s_mon_on = false;
}

static bool hb_since(uint32_t t)
{
    return (int32_t)(z->last_hb_ms - t) > 0;
}

static void link_tick(uint32_t now)
{
    switch (s_link) {
    case ZP_OK:
    case ZP_STAY1:
        if (s_link == ZP_OK && s_enow_ch != s_work_ch) { /* Zigbee channel changed (SCAN) */
            mon_stop();
            s_mig_fails = 0;
            s_link = ZP_HUNT;
            s_en_t = s_hop_t = z->last_hb_ms - 1;
            break;
        }
        if (now < s_grace_until) break; /* the probe was busy with SURVEY/SCAN */
        if (now - z->last_hb_ms > 6000) {
            /* lost right after the monitor came on: promiscuous x ESP-NOW conflict */
            if (s_mon_on && now - s_mon_t0 < 15000 && ++s_mon_conflicts >= 2) {
                s_mon_disabled = true;
                notice("monitor Wi-Fi desligado (conflito com o ESP-NOW)");
            } else {
                notice("C6 sumiu, procurando...");
            }
            mon_stop();
            s_link = ZP_HUNT;
            s_en_t = s_hop_t = now;
        }
        break;
    case ZP_HUNT:
        if (hb_since(s_en_t)) {
            if (s_enow_ch == s_work_ch) {
                s_link = ZP_OK;
                mon_start();
            } else if (s_mig_fails >= 2) {
                s_link = ZP_STAY1;
            } else {
                s_wch_done = false;
                char c[12];
                snprintf(c, sizeof(c), "WCH %d", s_work_ch);
                cmd(c);
                s_link = ZP_MIG;
                s_en_t = now;
            }
        } else if (now - s_hop_t > 2000) {
            set_ch(s_enow_ch == MEET_CH ? s_work_ch : MEET_CH);
            s_en_t = s_hop_t = now;
        }
        break;
    case ZP_MIG:
        if (s_wch_done || now - s_en_t > 6000) {
            set_ch(s_work_ch);
            s_link = ZP_VERIFY;
            s_en_t = now;
        }
        break;
    case ZP_VERIFY:
        if (hb_since(s_en_t)) {
            s_link = ZP_OK;
            s_mig_fails = 0;
            mon_start();
            char m[40];
            snprintf(m, sizeof(m), "ESP-NOW no canal %d", s_work_ch);
            notice(m);
        } else if (now - s_en_t > 5000) {
            s_mig_fails++;
            set_ch(MEET_CH);
            s_link = ZP_HUNT;
            s_en_t = s_hop_t = now;
            notice("C6 não veio para o canal novo");
        }
        break;
    default:
        break;
    }
}

/* ------------------------------------------------------------ files */

static void path(char *out, size_t n, const char *name)
{
    snprintf(out, n, "%s/%s", s_dir, name);
}

static bool exists(const char *p)
{
    struct stat st;
    return stat(p, &st) == 0;
}

/* The header grew columns at the end (v0.21: quality,quality_why): copy the
 * file with empty fields added, so the points measured before stay in
 * PONTOS. Through a temporary file; the original is only replaced at the
 * end. Returns false when it is another header. */
static bool upgrade_header(const char *p, const char *old, const char *hdr)
{
    size_t lo = strlen(old);
    if (!lo || strncmp(hdr, old, lo) || hdr[lo] != ',') return false;
    int extra = 0;
    for (const char *c = hdr + lo; *c; c++) extra += *c == ',';
    char tmp[72], bak[72];
    snprintf(tmp, sizeof(tmp), "%.*s.tmp", (int)(strlen(p) - 4), p);
    snprintf(bak, sizeof(bak), "%.*s.bak", (int)(strlen(p) - 4), p);
    FILE *in = fopen(p, "r"), *out = in ? fopen(tmp, "w") : NULL;
    char *line = malloc(512);
    bool ok = in && out && line;
    if (ok) {
        fgets(line, 512, in);
        fprintf(out, "%s\n", hdr);
        while (fgets(line, 512, in)) {
            line[strcspn(line, "\r\n")] = 0;
            if (!line[0]) continue;
            fputs(line, out);
            for (int k = 0; k < extra; k++) fputc(',', out);
            fputc('\n', out);
        }
        ok = !ferror(out);
    }
    free(line);
    if (in) fclose(in);
    if (out && fclose(out) != 0) ok = false;
    if (!ok) {
        remove(tmp);
        return false;
    }
    remove(bak);
    if (rename(p, bak) != 0 || rename(tmp, p) != 0) {
        rename(bak, p);
        remove(tmp);
        return false;
    }
    remove(bak);
    return true;
}

/* An old header: rename to <name>_old<n>.csv, like the Cardputer. */
static void check_header(const char *p, const char *hdr)
{
    FILE *f = fopen(p, "r");
    if (!f) return;
    char h[640] = "";
    if (!fgets(h, sizeof(h), f)) h[0] = 0;
    fclose(f);
    h[strcspn(h, "\r\n")] = 0;
    if (!strcmp(h, hdr)) return;
    if (upgrade_header(p, h, hdr)) return;
    char np[96];
    for (int i = 1; i < 100; i++) {
        snprintf(np, sizeof(np), "%.*s_old%d.csv", (int)(strlen(p) - 4), p, i);
        if (!exists(np)) {
            rename(p, np);
            return;
        }
    }
}

static void append(const char *name, const char *hdr, const char *line)
{
    char p[64];
    path(p, sizeof(p), name);
    if (hdr) check_header(p, hdr);
    bool had = exists(p);
    FILE *f = fopen(p, "a");
    if (!f) return;
    if (!had && hdr) fprintf(f, "%s\n", hdr);
    fprintf(f, "%s\n", line);
    fclose(f);
}

static void detail_row(const char *row, void *ctx)
{
    FILE *f = ctx;
    fprintf(f, "%s\n", row);
}

static void trim(char *s)
{
    s[strcspn(s, "\r\n")] = 0;
    size_t n = strlen(s);
    while (n && (s[n - 1] == ' ' || s[n - 1] == '\t')) s[--n] = 0;
    char *b = s;
    while (*b == ' ' || *b == '\t') b++;
    if (b != s) memmove(s, b, strlen(b) + 1);
}

/* Missing devices.csv / points.txt / config.txt: take the ones in the
 * zigbee-probe repository (the same the Cardputer's SD starts with). */
static void fetch_defaults(void)
{
    static const char *const names[] = {"devices.csv", "points.txt", "config.txt"};
    net_state_t ns;
    net_get_state(&ns);
    if (!ns.connected) return;
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        char p[64], url[160];
        path(p, sizeof(p), names[i]);
        if (exists(p)) continue;
        snprintf(url, sizeof(url), FILES_URL "%s", names[i]);
        esp_http_client_config_t c = {.url = url, .crt_bundle_attach = esp_crt_bundle_attach, .timeout_ms = 10000};
        esp_http_client_handle_t h = esp_http_client_init(&c);
        if (!h) continue;
        if (esp_http_client_open(h, 0) == ESP_OK && esp_http_client_fetch_headers(h) >= 0 &&
            esp_http_client_get_status_code(h) == 200) {
            char tmp[72];
            snprintf(tmp, sizeof(tmp), "%s.tmp", p);
            FILE *f = fopen(tmp, "w");
            char buf[512];
            int n, tot = 0;
            while (f && (n = esp_http_client_read(h, buf, sizeof(buf))) > 0 && tot < 64 * 1024) {
                fwrite(buf, 1, n, f);
                tot += n;
            }
            if (f) {
                fclose(f);
                if (tot > 0 && rename(tmp, p) == 0) ESP_LOGI(TAG, "%s from GitHub (%d B)", names[i], tot);
                else unlink(tmp);
            }
        }
        esp_http_client_close(h);
        esp_http_client_cleanup(h);
    }
}

static void load_pontos(void);

static void load_files(void)
{
    s_sd = dial_sd_mounted();
    snprintf(s_dir, sizeof(s_dir), "%s/zigbee", s_sd ? DIAL_SD_MOUNT : "/sys");
    mkdir(s_dir, 0775);
    fetch_defaults();

    char p[64], l[160];
    uint16_t pan = 0x238b;
    int ch = 25;
    s_ch_auto = true;
    s_pan_set = false;
    path(p, sizeof(p), "config.txt");
    FILE *f = fopen(p, "r");
    while (f && fgets(l, sizeof(l), f)) {
        trim(l);
        if (l[0] == '#') continue;
        if (!strncmp(l, "channel=", 8) && atoi(l + 8) >= 11 && atoi(l + 8) <= 26) {
            ch = atoi(l + 8);
            s_ch_auto = false;
        } else if (!strncmp(l, "pan=", 4)) {
            pan = (uint16_t)strtoul(l + 4, NULL, 16);
            s_pan_set = true;
        }
    }
    if (f) fclose(f);

    xSemaphoreTake(s_mx, portMAX_DELAY);
    zp_init(z, pan, ch);
    s_work_ch = z->wifi_ch;
    path(p, sizeof(p), "devices.csv");
    f = fopen(p, "r");
    if (f && fgets(l, sizeof(l), f)) { /* header */
        while (fgets(l, sizeof(l), f)) {
            trim(l);
            if (l[0]) zp_reg_add_csv(z, l);
        }
    }
    if (f) fclose(f);
    xSemaphoreGive(s_mx);

    s_npoints = 0;
    path(p, sizeof(p), "points.txt");
    f = fopen(p, "r");
    while (f && s_npoints < POINTS_MAX && fgets(l, sizeof(l), f)) {
        trim(l);
        for (char *c = l; *c; c++)
            if (*c == ',') *c = ' ';
        if (!l[0] || l[0] == '#') continue;
        snprintf(s_points[s_npoints++], 32, "%.30s", l);
    }
    if (f) fclose(f);

    path(p, sizeof(p), "phase.txt");
    f = fopen(p, "r");
    s_baseline = true;
    if (f && fgets(l, sizeof(l), f)) {
        trim(l);
        s_baseline = strcmp(l, "depois") != 0;
    }
    if (f) fclose(f);

    /* session = boot, the next after the largest one seen (loadSession) */
    uint32_t mx = 0;
    path(p, sizeof(p), "walk_summary.csv");
    f = fopen(p, "r");
    while (f && fgets(l, sizeof(l), f)) {
        uint32_t s = strtoul(l, NULL, 10);
        if (s > mx) mx = s;
    }
    if (f) fclose(f);
    path(p, sizeof(p), "last_session.txt");
    f = fopen(p, "r");
    if (f && fgets(l, sizeof(l), f) && strtoul(l, NULL, 10) > mx) mx = strtoul(l, NULL, 10);
    if (f) fclose(f);
    s_session = mx + 1;
    f = fopen(p, "w");
    if (f) {
        fprintf(f, "%u\n", (unsigned)s_session);
        fclose(f);
    }
    load_pontos();
    ESP_LOGI(TAG, "%s: pan %04x ch %d, %d devices, %d points, session %u, %s", s_dir, pan, ch, z->nreg,
             s_npoints, (unsigned)s_session, s_baseline ? "baseline" : "depois");
    s_loaded = true;
}

static int col_of(char *hdr, const char *name)
{
    int i = 0;
    for (char *t = strtok(hdr, ","); t; t = strtok(NULL, ","), i++) {
        trim(t);
        if (!strcmp(t, name)) return i;
    }
    return -1;
}

static zp_point_t *pt_find(const char *loc)
{
    for (int i = 0; i < s_npt; i++)
        if (!strcasecmp(s_pt[i].loc, loc)) return &s_pt[i];
    return NULL;
}

/* Last measurement of each phase per point (loadPontos). */
static void load_pontos(void)
{
    s_npt = 0;
    for (int i = 0; i < s_npoints; i++) {
        zp_point_t *r = &s_pt[s_npt++];
        snprintf(r->loc, sizeof(r->loc), "%s", s_points[i]);
        r->b_score = r->b_interf = r->a_score = r->a_interf = -1;
        r->b_partial = r->a_partial = r->b_cable = r->a_cable = false;
    }
    char p[64];
    path(p, sizeof(p), "walk_summary.csv");
    FILE *f = fopen(p, "r");
    if (!f) return;
    char *buf = malloc(512);
    if (!buf || !fgets(buf, 512, f)) {
        free(buf);
        fclose(f);
        return;
    }
    char h2[512];
    int c_loc, c_ph, c_sc, c_in, c_q, c_tr;
    snprintf(h2, sizeof(h2), "%s", buf); c_q = col_of(h2, "quality");
    snprintf(h2, sizeof(h2), "%s", buf); c_tr = col_of(h2, "transport");
    snprintf(h2, sizeof(h2), "%s", buf); c_loc = col_of(h2, "location");
    snprintf(h2, sizeof(h2), "%s", buf); c_ph = col_of(h2, "phase");
    snprintf(h2, sizeof(h2), "%s", buf); c_sc = col_of(h2, "score");
    snprintf(h2, sizeof(h2), "%s", buf); c_in = col_of(h2, "interf");
    while (c_loc >= 0 && c_sc >= 0 && fgets(buf, 512, f)) {
        trim(buf);
        char *fl[40];
        int nf = 0;
        fl[nf++] = buf;
        for (char *c = buf; *c && nf < 40; c++)
            if (*c == ',') {
                *c = 0;
                fl[nf++] = c + 1;
            }
        if (nf <= c_loc || nf <= c_sc) continue;
        zp_point_t *r = pt_find(fl[c_loc]);
        if (!r && s_npt < POINTS_MAX * 2) {
            r = &s_pt[s_npt++];
            snprintf(r->loc, sizeof(r->loc), "%.31s", fl[c_loc]);
            r->b_score = r->b_interf = r->a_score = r->a_interf = -1;
            r->b_partial = r->a_partial = r->b_cable = r->a_cable = false;
        }
        if (!r) continue;
        bool base = c_ph < 0 || nf <= c_ph || strcmp(fl[c_ph], "depois") != 0;
        int sc = fl[c_sc][0] ? atoi(fl[c_sc]) : -1;
        int in = (c_in >= 0 && nf > c_in) ? atoi(fl[c_in]) : -1;
        const char *q = (c_q >= 0 && nf > c_q) ? fl[c_q] : "";
        /* an invalid capture never replaces a measurement */
        if (sc < 0 || !strcmp(q, "invalida")) continue;
        bool part = !strcmp(q, "parcial");
        bool cable = c_tr >= 0 && nf > c_tr && !strcmp(fl[c_tr], "cabo");
        if (base) {
            r->b_score = sc;
            r->b_interf = in;
            r->b_partial = part;
            r->b_cable = cable;
        } else {
            r->a_score = sc;
            r->a_interf = in;
            r->a_partial = part;
            r->a_cable = cable;
        }
    }
    free(buf);
    fclose(f);
}

/* ------------------------------------------------------------ point (walkTick) */

/* Under s_mx. */
static void ble_begin(int kind, uint32_t now)
{
    s_ble_kind = kind;
    s_ble_req = true;
    s_ble_wait = s_ble_gen;
    s_ble_t0 = now;
    s_ble_point = s_point;
    snprintf(s_ble_loc, sizeof(s_ble_loc), "%s", kind == BLE_POINT ? s_loc : "");
}

static void ble_save(const dl_ble_sum_t *b)
{
    char line[128];
    snprintf(line, sizeof(line), "%u,%d,%s,%u,%s,%u,%u,%u,%d,%d,%u", (unsigned)s_session,
             s_ble_kind == BLE_POINT ? s_ble_point : 0, s_ble_loc, (unsigned)now_ms(),
             s_ble_kind == BLE_POINT ? (s_baseline ? "antes" : "depois") : "survey", b->devices, b->near,
             b->adv, b->best, b->median, b->ms);
    append("ble.csv", "session,point,location,ms,kind,devices,near,adv,best,median,scan_ms", line);
}

/* Under s_mx: the summary came, or it never will. */
static void ble_tick(uint32_t now)
{
    if (s_ble_kind == BLE_IDLE || s_ble_req) return;
    bool got = s_ble_gen != s_ble_wait;
    if (!got && now - s_ble_t0 < BLE_SCAN_MS + 4000) return;
    if (got && !s_ble_rx.err) {
        ble_save(&s_ble_rx);
        if (s_ble_kind == BLE_SURVEY) {
            s_ble = s_ble_rx;
            s_ble_have = true;
        }
    } else if (got) {
        ESP_LOGW(TAG, "BLE: DialCore error %d", s_ble_rx.err);
    }
    if (s_ble_kind == BLE_SURVEY && s_op == OP_SURVEY_BLE) {
        s_op = OP_NONE;
        s_grace_until = now + 4000;
    }
    s_ble_kind = BLE_IDLE;
}

/* Outside the lock (link_request waits for DialCore's answer). An old
   DialCore without BLE answers an error: the scan is just skipped. */
static void ble_start(void)
{
    int r = link_ble_scan(BLE_SCAN_MS);
    xSemaphoreTake(s_mx, portMAX_DELAY);
    if (r != 0) {
        ESP_LOGI(TAG, "BLE scan not started (%d)", r);
        s_ble_wait = s_ble_gen - 1; /* ble_tick ends it now */
        s_ble_rx.err = (int16_t)r;
    }
    s_ble_t0 = now_ms();
    xSemaphoreGive(s_mx);
}

/* Bus task: DialCore's BLE summary. */
static void on_ble(uint8_t d, uint8_t id, const void *data, size_t len, void *arg)
{
    if (len < sizeof(dl_ble_sum_t) || !s_mx) return;
    xSemaphoreTake(s_mx, portMAX_DELAY);
    memcpy(&s_ble_rx, data, sizeof(s_ble_rx));
    s_ble_gen++;
    xSemaphoreGive(s_mx);
}

static bool s_wifi_used; /* the DialCore Wi-Fi monitor fed this point */

static void walk_save(void)
{
    s_point++;
    char *row = malloc(512);
    if (!row) return;
    /* CSV schema 2 (core): identity of the capture; transport = how the lines came */
    uint8_t mac[6];
    char host[20], cap[20], probe[8] = "";
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    snprintf(host, sizeof(host), "dial-%02x%02x%02x", mac[3], mac[4], mac[5]);
    snprintf(cap, sizeof(cap), "%08lx%08lx", (unsigned long)esp_random(), (unsigned long)esp_random());
    if (s_c6mac_ok) snprintf(probe, sizeof(probe), "%02x%02x%02x", s_c6mac[3], s_c6mac[4], s_c6mac[5]);
    zp_meta_t m = {s_session, s_point, s_loc, now_ms(), s_baseline, "enow", cap, host,
                   esp_app_get_description()->version, probe, s_wifi_used ? "dialcore" : ""};
    zp_summary_csv(z, &s_res, &m, row, 512);
    append("walk_summary.csv", ZP_SUMMARY_HDR, row);
    free(row);
    char p[64];
    path(p, sizeof(p), "walk_detail.csv");
    check_header(p, ZP_DETAIL_HDR);
    bool had = exists(p);
    FILE *f = fopen(p, "a");
    if (f) {
        if (!had) fprintf(f, "%s\n", ZP_DETAIL_HDR);
        zp_detail_csv(z, &m, detail_row, f);
        fclose(f);
    }
    load_pontos();
}

static void walk_tick(uint32_t now)
{
    if (!z->walking) return;
    uint32_t el = now - z->wk_t0;
    static const uint32_t marks[] = {1000, 8000, 15000, 22000};    /* BEACON: every router answers */
    static const uint32_t ed_marks[] = {4000, 11000, 18000, 25000}; /* energy on the channel */
    if (s_beacons < 4 && el >= marks[s_beacons]) {
        cmd("BEACON");
        s_beacons++;
    }
    if (s_eds < 4 && el >= ed_marks[s_eds]) {
        cmd("ED 40");
        s_eds++;
    }
    /* wait for the last ED answer (over ESP-NOW it can take ~2 s) */
    if (el >= ZP_WALK_MS && (z->wk_ed_n >= 4 || el >= ZP_WALK_MS + 3000)) {
        zp_walk_link(z, ZP_LINK_ESPNOW, s_pk - s_wk_pk0, s_lost - s_wk_lost0);
        s_wifi_used = z->wifi_acc_n > 0;
        zp_walk_finish(z, &s_res);
        snprintf(s_res_loc, sizeof(s_res_loc), "%s", s_loc);
        s_have_res = true;
        walk_save();
        ble_begin(BLE_POINT, now);
    }
}

/* ------------------------------------------------------------ SURVEY / SCAN */

static void apply_channel(int ch)
{
    z->channel = ch;
    z->wifi_ch = zp_wifi_ch_for_zigbee(ch);
    s_work_ch = z->wifi_ch;
    char c[12];
    snprintf(c, sizeof(c), "CH %d", ch);
    cmd(c);
    /* link_tick sees the new work channel and moves the probe with WCH */
}

static void survey_save(void)
{
    char line[96];
    for (int ch = 11; ch <= 26; ch++) {
        snprintf(line, sizeof(line), "%u,%u,%d,%d,%d,%d,%d", (unsigned)s_session, (unsigned)now_ms(), ch,
                 z->ed_avg[ch], z->ed[ch], s_wifi_have ? s_wn[ch] : -1, s_wifi_have ? s_wb[ch] : -127);
        append("survey.csv", "session,ms,zb_ch,ed_avg,ed_max,wifi_aps,wifi_best", line);
    }
}

/* Under s_mx. Returns true when the Wi-Fi part must run now (outside the lock). */
static bool op_tick(uint32_t now)
{
    bool linked = s_link == ZP_OK || s_link == ZP_STAY1;
    if (s_op == OP_NONE && linked && !z->walking && s_ble_kind == BLE_IDLE) {
        if (s_scan_req) {
            s_scan_req = false;
            zp_scan_clear(z);
            cmd("SCAN");
            s_op = OP_SCAN;
            s_op_t0 = now;
            notice("procurando a rede Zigbee...");
        } else if (s_survey_req) {
            s_survey_req = false;
            zp_survey_clear(z);
            cmd("SURVEY");
            s_op = OP_SURVEY;
            s_op_t0 = now;
        }
    }
    switch (s_op) {
    case OP_SURVEY: /* over ESP-NOW the command waits for the probe's window */
        if (z->survey_have || now - s_op_t0 > 12000) {
            if (!z->survey_have) notice("C6 não terminou a varredura");
            s_op = OP_SURVEY_WIFI;
            s_grace_until = now + 4000;
            return true;
        }
        break;
    case OP_SCAN:
        if (z->scan_done || now - s_op_t0 > 16000) {
            s_op = OP_NONE;
            s_scanned = true;
            s_grace_until = now + 4000;
            int b = zp_scan_pick(z, s_pan_set);
            char m[64];
            if (b >= 0) {
                z->pan = z->nets[b].pan;
                apply_channel(z->nets[b].ch);
                snprintf(m, sizeof(m), "rede: canal %d PAN %04x (%d beacons)", z->channel, z->pan, z->nets[b].n);
            } else {
                apply_channel(z->channel);
                snprintf(m, sizeof(m), "rede não achada, usando canal %d", z->channel);
            }
            notice(m);
        }
        break;
    default:
        break;
    }
    return false;
}

/* Outside the lock: the S3 scans Wi-Fi (~2 s), then the survey is saved. */
static void survey_wifi(void)
{
    int cnt[15], best[15];
    bool ok = wifi_scan_channels(cnt, best) >= 0;
    xSemaphoreTake(s_mx, portMAX_DELAY);
    s_wifi_have = ok;
    for (int ch = 11; ch <= 26; ch++) {
        if (ok) zp_wifi_overlap(cnt, best, ch, &s_wn[ch], &s_wb[ch]);
        else s_wn[ch] = 0, s_wb[ch] = -127;
    }
    z->survey_have = true;
    survey_save();
    s_ble_have = false;
    s_op = OP_SURVEY_BLE; /* then BLE (ble_tick ends the op) */
    ble_begin(BLE_SURVEY, now_ms());
    xSemaphoreGive(s_mx);
}

/* ------------------------------------------------------------ task */

static void feed(uint32_t now)
{
    static char lb[200];
    static int ln;
    uint8_t tmp[256];
    size_t n;
    int guard = 16;
    while (guard-- && (n = xStreamBufferReceive(s_rx, tmp, sizeof(tmp), 0)) > 0) {
        for (size_t i = 0; i < n; i++) {
            char c = (char)tmp[i];
            if (c == '\n') {
                lb[ln] = 0;
                if (ln) zp_line(z, lb, now);
                ln = 0;
            } else if (c != '\r' && ln < (int)sizeof(lb) - 1) {
                lb[ln++] = c;
            }
        }
    }
}

static void task(void *arg)
{
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        if (!s_run) continue;
        if (!s_loaded) load_files();

        uint32_t t_start = 0, gen = 0, last_try = 0;
        bool greeted = false;
        uint32_t last_ka = 0;
        s_link = ZP_NO_CORE;
        bool paused = false, need_wifi = false;
        s_op = OP_NONE;
        s_ble_kind = BLE_IDLE;
        s_ble_req = false;
        while (s_run) {
            uint32_t now = now_ms();
            /* An update owns DialCore (and its radio) until it is done. */
            ota_phase_t op = ota_phase(NULL, NULL);
            if (dcota_busy() || op == OTA_RECEIVING || op == OTA_VERIFYING || op == OTA_REBOOTING) {
                if (!paused) {
                    paused = true;
                    bool on = s_link != ZP_NO_CORE;
                    xSemaphoreTake(s_mx, portMAX_DELAY);
                    z->walking = false;
                    s_op = OP_NONE;
                    s_ble_kind = BLE_IDLE;
                    s_ble_req = false;
                    s_link = ZP_NO_CORE;
                    s_mon_on = false;
                    notice("atualização em andamento: ZProbe em pausa");
                    xSemaphoreGive(s_mx);
                    if (on) link_espnow_stop();
                }
                last_try = now ? now : 1; /* back 4 s after the update ends */
                vTaskDelay(pdMS_TO_TICKS(500));
                continue;
            }
            paused = false;
            /* (re)start DialCore's radio: first time, after it rebooted, or
               if it was not answering (outside the lock: this waits) */
            if (link_peer_gen() != gen && s_link != ZP_NO_CORE) {
                xSemaphoreTake(s_mx, portMAX_DELAY);
                s_link = ZP_NO_CORE;
                s_mon_on = false;
                xSemaphoreGive(s_mx);
                last_try = 0;
            }
            if (s_link == ZP_NO_CORE && (!last_try || now - last_try > 4000)) {
                last_try = now ? now : 1;
                uint32_t g = link_peer_gen();
                link_espnow_set_cb(&s_cb);
                char rm[33] = "";
                int r = link_alive() ? link_espnow_start(MEET_CH, "ZF2", rm, sizeof(rm)) : -107;
                xSemaphoreTake(s_mx, portMAX_DELAY);
                if (r == 0) {
                    gen = g;
                    xStreamBufferReset(s_rx);
                    s_enow_ch = MEET_CH;
                    s_seq_reset = true;
                    s_c6mac_ok = false;
                    s_mon_on = false;
                    s_mig_fails = 0;
                    s_cmdq_n = 0;
                    s_cmd_busy = false;
                    s_cmd_seq = (uint8_t)esp_random(); /* the probe drops a repeated seq */
                    s_link = ZP_HUNT;
                    t_start = now_ms();
                    s_en_t = s_hop_t = t_start;
                    z->last_hb_ms = t_start - 100000;
                    greeted = false;
                    notice("procurando o C6...");
                } else {
                    char m[64];
                    if (r == -38) snprintf(m, sizeof(m), "DialCore sem ESP-NOW: atualize o DialCore");
                    else if (r == -107) snprintf(m, sizeof(m), "DialCore não responde");
                    else if (r == -110) snprintf(m, sizeof(m), "DialCore não ligou o rádio (sem resposta)");
                    else snprintf(m, sizeof(m), "DialCore: rádio não ligou (%d %.30s)", r, rm);
                    notice(m);
                }
                xSemaphoreGive(s_mx);
            }
            xSemaphoreTake(s_mx, portMAX_DELAY);
            if (s_link != ZP_NO_CORE) {
                feed(now);
                if (s_mon_new) {
                    s_mon_new = false;
                    if (s_mon.mon && s_mon_on) {
                        s_wifi_pps = s_mon.pps;
                        s_wifi_max = s_mon.rssi_max;
                        zp_walk_wifi(z, s_wifi_pps, s_wifi_max);
                    }
                }
                if (s_op == OP_NONE) link_tick(now);
                /* first contact: the Cardputer's setup() after findProbe() */
                if (!greeted && hb_since(t_start)) {
                    greeted = true;
                    char c[12];
                    snprintf(c, sizeof(c), "CH %d", z->channel);
                    cmd(c);
                    cmd("ENOW WIN 2000 150");
                    cmd("APP");
                    /* no channel= in config.txt: find the network (SCAN), once per session */
                    if (s_ch_auto && !s_scanned) s_scan_req = true;
                }
                need_wifi = op_tick(now);
                walk_tick(now);
                ble_tick(now);
                if (now - last_ka > 3000) {
                    last_ka = now;
                    cmd("KA");
                }
                cmd_tick(now);
            }
            xSemaphoreGive(s_mx);
            if (need_wifi) {
                need_wifi = false;
                survey_wifi();
            }
            if (s_ble_req) {
                s_ble_req = false;
                ble_start();
            }
            vTaskDelay(pdMS_TO_TICKS(20));
        }
        /* stop: radio off */
        xSemaphoreTake(s_mx, portMAX_DELAY);
        if (z->walking) z->walking = false;
        s_link = ZP_OFF;
        s_mon_on = false;
        xSemaphoreGive(s_mx);
        link_espnow_stop();
        link_espnow_set_cb(NULL);
    }
}

/* ------------------------------------------------------------ API */

void zp_start(void)
{
    if (!z) {
        z = heap_caps_calloc(1, sizeof(*z), MALLOC_CAP_SPIRAM);
        s_points = heap_caps_calloc(POINTS_MAX, 32, MALLOC_CAP_SPIRAM);
        s_pt = heap_caps_calloc(POINTS_MAX * 2, sizeof(zp_point_t), MALLOC_CAP_SPIRAM);
        s_mx = xSemaphoreCreateMutex();
        /* PSRAM: internal RAM is what TLS (OTA, Home Assistant) runs short of */
        s_rx = xStreamBufferCreateWithCaps(8192, 1, MALLOC_CAP_SPIRAM);
        if (!z || !s_points || !s_pt || !s_mx || !s_rx) return;
        zp_init(z, 0x238b, 25);
        xTaskCreatePinnedToCore(task, "zprobe", 6144, NULL, 5, &s_task, 0);
        s_ble_sub = bus_on(BUS_LINK, BUS_LINK_BLE, on_ble, NULL);
    }
    if (s_run) return;
    s_run = true;
    xTaskNotifyGive(s_task);
}

void zp_stop(void)
{
    s_run = false;
}

bool zp_active(void)
{
    return s_run;
}

bool zp_busy(void)
{
    return z && s_run && z->walking;
}

void zp_status(zp_status_t *o)
{
    memset(o, 0, sizeof(*o));
    if (!z) return;
    xSemaphoreTake(s_mx, portMAX_DELAY);
    uint32_t now = now_ms();
    o->link = s_link;
    o->op = s_op == OP_SCAN || s_scan_req ? 2 : s_op != OP_NONE || s_survey_req ? 1 : 0;
    o->pan = z->pan;
    o->ch_auto = s_ch_auto;
    o->scanned = s_scanned;
    o->enow_ch = s_enow_ch;
    o->work_ch = s_work_ch;
    o->zb_ch = z->channel;
    snprintf(o->probe_ver, sizeof(o->probe_ver), "%s", z->probe_ver);
    snprintf(o->c6_app, sizeof(o->c6_app), "%s", z->c6_app);
    o->fps = z->fps;
    o->air_pct = z->air_us / 10000.0f;
    int idx[ZP_MAXH];
    o->live_n = zp_live(z, now, idx, ZP_MAXH, &o->routers);
    o->mon_on = s_mon_on;
    o->mon_disabled = s_mon_disabled;
    o->wifi_pps = s_wifi_pps;
    o->wifi_max = s_wifi_max;
    o->enow_pk = s_pk;
    o->enow_lost = s_lost;
    o->cmd_ok = s_cmd_ok;
    o->cmd_fail = s_cmd_fail;
    o->ck_bad = z->ck_bad;
    o->hb_age_ms = now - z->last_hb_ms;
    o->zb_ch_c6 = o->hb_age_ms < 3000 ? z->hb_ch : 0;
    o->walking = z->walking;
    if (z->walking) {
        uint32_t el = now - z->wk_t0;
        o->walk_pct = el >= ZP_WALK_MS ? 100 : (int)(el * 100 / ZP_WALK_MS);
    }
    o->baseline = s_baseline;
    o->sd = s_sd;
    o->n_points = s_npoints;
    o->n_reg = z->nreg;
    o->session = s_session;
    snprintf(o->msg, sizeof(o->msg), "%s", s_msg);
    o->msg_gen = s_msg_gen;
    xSemaphoreGive(s_mx);
}

static void fill_row(zp_live_row_t *r, const zp_heard_t *h, uint32_t now)
{
    char buf[24];
    snprintf(r->label, sizeof(r->label), "%s", zp_label(z, h, buf));
    r->type = zp_type(z, h);
    r->median = zp_heard_median(h);
    r->age_s = (int)((now - h->last_ms) / 1000);
    r->mmw = zp_is_mmw(z, h);
}

int zp_live_rows(zp_live_row_t *rows, int max)
{
    if (!z) return 0;
    static int idx[ZP_MAXH];
    xSemaphoreTake(s_mx, portMAX_DELAY);
    uint32_t now = now_ms();
    int n = zp_live(z, now, idx, max < ZP_MAXH ? max : ZP_MAXH, NULL);
    for (int i = 0; i < n; i++) fill_row(&rows[i], &z->h[idx[i]], now);
    xSemaphoreGive(s_mx);
    return n;
}

int zp_points(zp_point_t *out, int max)
{
    if (!z) return 0;
    xSemaphoreTake(s_mx, portMAX_DELAY);
    int n = s_npt < max ? s_npt : max;
    memcpy(out, s_pt, n * sizeof(*out));
    xSemaphoreGive(s_mx);
    return n;
}

bool zp_walk_begin(const char *loc)
{
    if (!z) return false;
    xSemaphoreTake(s_mx, portMAX_DELAY);
    bool ok = !z->walking && s_op == OP_NONE && s_ble_kind == BLE_IDLE && (s_link == ZP_OK || s_link == ZP_STAY1);
    if (ok) {
        snprintf(s_loc, sizeof(s_loc), "%s", loc);
        s_beacons = s_eds = 0;
        zp_walk_start(z, now_ms());
        s_wk_pk0 = s_pk;
        s_wk_lost0 = s_lost;
    }
    xSemaphoreGive(s_mx);
    return ok;
}

void zp_walk_cancel(void)
{
    if (!z) return;
    xSemaphoreTake(s_mx, portMAX_DELAY);
    z->walking = false;
    xSemaphoreGive(s_mx);
}

bool zp_last_result(zp_result_t *r, char loc[32], zp_live_row_t talk[8])
{
    if (!z) return false;
    xSemaphoreTake(s_mx, portMAX_DELAY);
    bool have = s_have_res;
    if (have) {
        *r = s_res;
        snprintf(loc, 32, "%s", s_res_loc);
        uint32_t now = now_ms();
        for (int k = 0; k < s_res.talk_n && talk; k++) fill_row(&talk[k], &z->h[s_res.talk_idx[k]], now);
    }
    xSemaphoreGive(s_mx);
    return have;
}

void zp_set_phase(bool baseline)
{
    if (!z) return;
    xSemaphoreTake(s_mx, portMAX_DELAY);
    s_baseline = baseline;
    char p[64];
    path(p, sizeof(p), "phase.txt");
    FILE *f = fopen(p, "w");
    if (f) {
        fprintf(f, "%s\n", baseline ? "baseline" : "depois");
        fclose(f);
    }
    xSemaphoreGive(s_mx);
}

void zp_beacon(void)
{
    if (!z) return;
    xSemaphoreTake(s_mx, portMAX_DELAY);
    cmd("BEACON");
    xSemaphoreGive(s_mx);
}

void zp_survey(void)
{
    if (!z) return;
    xSemaphoreTake(s_mx, portMAX_DELAY);
    if (s_op == OP_NONE) s_survey_req = true;
    xSemaphoreGive(s_mx);
}

void zp_scan(void)
{
    if (!z) return;
    xSemaphoreTake(s_mx, portMAX_DELAY);
    if (s_op == OP_NONE) s_scan_req = true;
    xSemaphoreGive(s_mx);
}

bool zp_survey_get(zp_survey_t *o)
{
    memset(o, 0, sizeof(*o));
    if (!z) return false;
    xSemaphoreTake(s_mx, portMAX_DELAY);
    o->busy = s_op == OP_SURVEY || s_op == OP_SURVEY_WIFI || s_survey_req;
    o->have = z->survey_have && (s_op == OP_NONE || s_op == OP_SURVEY_BLE);
    o->wifi = s_wifi_have;
    o->ble_busy = s_op == OP_SURVEY_BLE;
    o->ble = s_ble_have && !o->ble_busy;
    if (o->ble) {
        o->ble_devices = s_ble.devices;
        o->ble_near = s_ble.near;
        o->ble_best = s_ble.best;
    }
    o->channel = z->channel;
    for (int ch = 11; ch <= 26; ch++) {
        o->ed[ch - 11] = z->ed[ch];
        o->ed_avg[ch - 11] = z->ed_avg[ch];
        o->wifi_n[ch - 11] = s_wifi_have ? s_wn[ch] : 0;
        o->wifi_best[ch - 11] = s_wifi_have ? s_wb[ch] : -127;
    }
    o->cleanest = o->have ? zp_cleanest(z, s_wifi_have ? s_wn : NULL) : -1;
    xSemaphoreGive(s_mx);
    return o->have;
}
