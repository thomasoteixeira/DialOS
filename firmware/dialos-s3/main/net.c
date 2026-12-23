/*
 * Network, web UI and OTA — present from the very first firmware.
 *
 *  Wi-Fi: up to 8 saved networks (NVS), joined by signal; bootstrap also from
 *  /sdcard/dialos/wifi.txt (line 1 SSID, line 2 password, deleted after import)
 *  or the menuconfig default. No saved network in range -> setup access point
 *  "DialOS-XXXX" (WPA2, random password, QR code on the round screen) with a
 *  captive portal at /wifi, so an iPhone camera is all it takes. The same
 *  setup opens on purpose from Ajustes > Wi-Fi.
 *
 *  Web UI on http://dialos.local (mDNS) or the IP shown on screen:
 *    GET  /                 single-page app (embedded, works offline)
 *    GET  /api/info         device, firmware, partitions, test results (JSON)
 *    POST /api/ota          raw .bin upload, streamed into the inactive slot
 *    POST /api/ota/url      {"url": "..."} download over HTTPS (GitHub release)
 *    GET  /api/ota/status   progress for the UI
 *    POST /api/ota/rollback go back to the previous firmware
 *    GET  /api/wifi/scan    networks around (JSON)
 *    GET  /wifi             Wi-Fi page (captive portal of the setup network)
 *    GET  /api/wifi         state, message, saved networks (names only)
 *    POST /api/wifi         {"ssid":"..","pass":".."} try it; saved if it connects
 *    POST /api/wifi/forget  {"ssid":".."}
 *    GET  /api/dialcore     DialCore link state + its OTA progress
 *    POST /api/dialcore/ota      raw DialCore .bin upload (relayed over DialLink)
 *    POST /api/dialcore/ota/url  {"url": "..."} or {} for the latest release
 *    GET  /api/ha           both houses: url, entity list, token set?, status
 *    POST /api/ha           {"house":0,"url":"..","token":"..","entities":".."}
 *                           (token omitted or "" keeps the saved one; never sent back)
 *    POST /api/ha/clear     {"house":0} forget that house
 *    GET  /api/pin          {"set":bool,"length":n,"locked_s":n}
 *    POST /api/pin          {"old":"1234","pin":"5678"} (old required once set)
 *    GET  /api/metrics      exit measurements: boot, knob/HA -> pixel, heap trend (24 h)
 *    POST /api/reboot
 *
 *  Safety: an uploaded image must be an ESP32-S3 app whose project name starts
 *  with "dialos"; the new slot boots in PENDING_VERIFY and is confirmed only
 *  after the health check in ota_confirm_if_healthy() (UI drew a frame, web
 *  server up, network reachable), otherwise it rolls back.
 */
#include "esp_attr.h"
#include "esp_core_dump.h" /* EXT_RAM_BSS_ATTR: big tables in PSRAM, internal RAM is for TLS */
#include "bus.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "dcota.h"
#include "apps.h"
#include "metrics.h"
#include "power.h"
#include "comp.h"
#include "energy.h"
#include "ha.h"
#include "casa_cam.h"
#include "esp_system.h"
#include "pin.h"
#include "link.h"
#include "dial_bsp.h"
#include "dial_ui.h"
#include "esp_netif_sntp.h"
#include "esp_app_desc.h"
#include "esp_app_format.h"
#include "esp_crt_bundle.h"
#include "esp_event.h"
#include "esp_http_server.h"
#include "esp_https_ota.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_ota_ops.h"
#include "esp_tls.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/task.h"
#include "lwip/sockets.h"
#include "mdns.h"
#include "freertos/semphr.h"
#include "net.h"
#include "palm.h"
#include "webauth.h"
#include "settings.h"
#include "nvs.h"

static const char *TAG = "net";
#define report_line(fmt, ...) ESP_LOGI(TAG, fmt, ##__VA_ARGS__)

extern const char index_html_start[] asm("_binary_index_html_start");
extern const char index_html_end[] asm("_binary_index_html_end");
extern const char wifi_html_start[] asm("_binary_wifi_html_start");
extern const char wifi_html_end[] asm("_binary_wifi_html_end");

static EventGroupHandle_t s_ev;
#define EV_GOT_IP BIT0
static net_state_t s_state = {0};
static httpd_handle_t s_http;
static wifi_ap_record_t s_scan[12];
static uint16_t s_scan_n;

#define WIFI_SAVED_MAX 8
#define EV_DISC BIT1
#define EV_REQ BIT2

typedef struct {
    char ssid[33];
    char pass[65];
} wifi_cred_t;

static wifi_cred_t s_saved[WIFI_SAVED_MAX];
static int s_saved_n;
static SemaphoreHandle_t s_wifi_mtx; /* s_saved, s_try, scans */
static wifi_cred_t s_try;
static bool s_try_pending;
static volatile int s_setup_req; /* 1 open, -1 close */
static bool s_ap_manual;
static int64_t s_ap_manual_until, s_ap_stop_at;
static volatile uint8_t s_disc_reason;

static void wifi_lock(void)
{
    xSemaphoreTake(s_wifi_mtx, portMAX_DELAY);
}

static void wifi_unlock(void)
{
    xSemaphoreGive(s_wifi_mtx);
}

static void saved_store(void);


/* ------------------------------------------------------------ OTA state */
static volatile int s_ota_pct = -1; /* -1 idle, 0..100 running */
static volatile ota_phase_t s_ota_phase = OTA_IDLE;
static char s_ota_msg[128];
static char s_ota_version[32];

void net_get_state(net_state_t *out)
{
    /* Called from the UI task: only copies. The signal is polled by net_task,
     * because esp_wifi_sta_get_ap_info can block on the Wi-Fi task. */
    *out = s_state;
}

int ota_progress(void)
{
    return s_ota_pct;
}

ota_phase_t ota_phase(const char **msg, const char **version)
{
    if (msg) *msg = s_ota_msg;
    if (version) *version = s_ota_version;
    return s_ota_phase;
}

static void ota_set(ota_phase_t p, int pct, const char *msg)
{
    if (p != s_ota_phase) bus_post(BUS_OTA, BUS_OTA_PHASE, &(bus_ota_t){.src = 1, .phase = (uint8_t)p}, sizeof(bus_ota_t));
    s_ota_phase = p;
    s_ota_pct = pct;
    if (msg) snprintf(s_ota_msg, sizeof(s_ota_msg), "%s", msg);
    if (p == OTA_FAILED) ESP_LOGE(TAG, "ota: FAILED %s", s_ota_msg);
    /* DialOS installed: after the reboot DialCore follows at once, as step 2
       of the same update (dcota.c), not minutes later on its own. */
    if (p == OTA_REBOOTING) settings_set_u8("upd2", 1);
}

#define OTA_HEAD_LEN \
    (sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t) + sizeof(esp_app_desc_t))

/* Checks the first bytes of an image before anything is erased. */
static esp_err_t check_image_head(const uint8_t *buf, size_t len, char *ver, size_t vlen)
{
    if (len < OTA_HEAD_LEN) {
        snprintf(s_ota_msg, sizeof(s_ota_msg), "arquivo pequeno demais");
        return ESP_ERR_INVALID_SIZE;
    }
    const esp_image_header_t *h = (const esp_image_header_t *)buf;
    if (h->magic != ESP_IMAGE_HEADER_MAGIC) {
        snprintf(s_ota_msg, sizeof(s_ota_msg), "não é uma imagem ESP");
        return ESP_ERR_INVALID_ARG;
    }
    if (h->chip_id != ESP_CHIP_ID_ESP32S3) {
        snprintf(s_ota_msg, sizeof(s_ota_msg), "imagem de outro chip (%d)", h->chip_id);
        return ESP_ERR_INVALID_ARG;
    }
    const esp_app_desc_t *d = (const esp_app_desc_t *)(buf + sizeof(esp_image_header_t) +
                                                       sizeof(esp_image_segment_header_t));
    if (d->magic_word != ESP_APP_DESC_MAGIC_WORD || strncmp(d->project_name, "dialos", 6) != 0) {
        snprintf(s_ota_msg, sizeof(s_ota_msg), "não é uma imagem DialOS");
        return ESP_ERR_INVALID_ARG;
    }
    snprintf(ver, vlen, "%.31s", d->version);
    return ESP_OK;
}

static void reboot_later_task(void *arg)
{
    vTaskDelay(pdMS_TO_TICKS(1200));
    esp_restart();
}

/* ------------------------------------------------------------ HTTP helpers */

static esp_err_t send_json(httpd_req_t *req, cJSON *root)
{
    char *s = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    esp_err_t e = httpd_resp_sendstr(req, s ? s : "{}");
    cJSON_free(s);
    return e;
}

static cJSON *read_json_body(httpd_req_t *req)
{
    if (req->content_len <= 0 || req->content_len > 4096) return NULL;
    char *buf = malloc(req->content_len + 1);
    if (!buf) return NULL;
    int got = 0;
    while (got < req->content_len) {
        int r = httpd_req_recv(req, buf + got, req->content_len - got);
        if (r <= 0) {
            free(buf);
            return NULL;
        }
        got += r;
    }
    buf[got] = 0;
    cJSON *j = cJSON_Parse(buf);
    memset(buf, 0, got); /* may hold a token */
    free(buf);
    return j;
}

static esp_err_t h_index(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    return httpd_resp_send(req, index_html_start, index_html_end - index_html_start);
}

/* Why the Dial restarted last time (web UI, "Sistema"): a crash shows as
 * "erro (panic)" or "travou (watchdog)". */
static const char *reset_text(esp_reset_reason_t r)
{
    switch (r) {
    case ESP_RST_POWERON: return "ligado";
    case ESP_RST_SW: return "reinício pedido";
    case ESP_RST_PANIC: return "erro (panic)";
    case ESP_RST_INT_WDT:
    case ESP_RST_TASK_WDT:
    case ESP_RST_WDT: return "travou (watchdog)";
    case ESP_RST_BROWNOUT: return "queda de tensão";
    case ESP_RST_DEEPSLEEP: return "acordou";
    case ESP_RST_USB: return "USB";
    default: return "outro";
    }
}

static esp_err_t h_info(httpd_req_t *req)
{
    const esp_app_desc_t *app = esp_app_get_description();
    const esp_partition_t *run = esp_ota_get_running_partition();
    const esp_partition_t *next = esp_ota_get_next_update_partition(NULL);
    esp_ota_img_states_t st = ESP_OTA_IMG_UNDEFINED;
    esp_ota_get_state_partition(run, &st);
    cJSON *r = cJSON_CreateObject();
    cJSON_AddStringToObject(r, "project", app->project_name);
    cJSON_AddStringToObject(r, "version", app->version);
    cJSON_AddStringToObject(r, "idf", app->idf_ver);
    cJSON_AddStringToObject(r, "built", app->date);
    cJSON_AddStringToObject(r, "running", run->label);
    cJSON_AddStringToObject(r, "next", next ? next->label : "");
    cJSON_AddNumberToObject(r, "next_size", next ? next->size : 0);
    cJSON_AddBoolToObject(r, "pending_verify", st == ESP_OTA_IMG_PENDING_VERIFY);
    cJSON_AddBoolToObject(r, "can_rollback", esp_ota_check_rollback_is_possible());
    cJSON_AddNumberToObject(r, "uptime_s", (double)(esp_timer_get_time() / 1000000));
    cJSON_AddStringToObject(r, "reset", reset_text(esp_reset_reason()));
    cJSON_AddNumberToObject(r, "ha_stack_free", ha_stack_free(0)); /* bytes never used by the Araruama engine */
    cJSON_AddStringToObject(r, "ip", s_state.ip);
    cJSON_AddStringToObject(r, "ssid", s_state.ssid);
    cJSON_AddBoolToObject(r, "ap_mode", s_state.ap_mode);
    cJSON_AddNumberToObject(r, "battery_mv", dial_power_rail_mv());
    power_t pw;
    power_get(&pw);
    cJSON_AddBoolToObject(r, "usb", pw.usb);
    cJSON_AddNumberToObject(r, "battery_pct", pw.pct);
    cJSON_AddNumberToObject(r, "battery_minutes_left", pw.minutes_left);
    cJSON_AddNumberToObject(r, "battery_ma", pw.ma);
    cJSON_AddStringToObject(r, "ota_default_url", CONFIG_DIALOS_OTA_DEFAULT_URL);
    cJSON_AddNumberToObject(r, "heap_internal", heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    cJSON_AddNumberToObject(r, "heap_psram", heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    uint32_t fps, fms;
    dial_ui_perf(&fps, &fms);
    cJSON_AddNumberToObject(r, "ui_fps", fps);
    cJSON_AddNumberToObject(r, "ui_frame_ms", fms);
    cJSON_AddArrayToObject(r, "tests");
    return send_json(req, r);
}

static esp_err_t h_ota_status(httpd_req_t *req)
{
    static const char *pn[] = {"idle", "receiving", "verifying", "rebooting", "failed", "uptodate"};
    cJSON *r = cJSON_CreateObject();
    cJSON_AddStringToObject(r, "phase", pn[s_ota_phase]);
    cJSON_AddNumberToObject(r, "progress", s_ota_pct);
    cJSON_AddStringToObject(r, "message", s_ota_msg);
    cJSON_AddStringToObject(r, "version", s_ota_version);
    return send_json(req, r);
}

static esp_err_t h_ota_upload(httpd_req_t *req)
{
    if (s_ota_phase == OTA_RECEIVING || s_ota_phase == OTA_VERIFYING) {
        httpd_resp_set_status(req, "409 Conflict");
        return httpd_resp_sendstr(req, "{\"ok\":false,\"error\":\"update already running\"}");
    }
    const esp_partition_t *part = esp_ota_get_next_update_partition(NULL);
    int total = req->content_len;
    if (!part || total <= 0 || (size_t)total > part->size) {
        httpd_resp_set_status(req, "400 Bad Request");
        return httpd_resp_sendstr(req, "{\"ok\":false,\"error\":\"bad size or no OTA slot\"}");
    }
    ota_set(OTA_RECEIVING, 0, "receiving");
    report_line("ota: upload %d bytes -> %s", total, part->label);
    static uint8_t buf[4096];
    esp_ota_handle_t h = 0;
    bool begun = false;
    int got = 0;
    int64_t t0 = esp_timer_get_time();
    int timeouts = 0;
    while (got < total) {
        /* The first chunk must hold the image header and app descriptor, so
         * keep reading until it does: TCP may deliver less in one recv. */
        size_t want = sizeof(buf) < (size_t)(total - got) ? sizeof(buf) : (size_t)(total - got);
        size_t need = begun ? 1 : (want < OTA_HEAD_LEN ? want : OTA_HEAD_LEN);
        size_t have = 0;
        while (have < need) {
            int n = httpd_req_recv(req, (char *)buf + have, want - have);
            if (n == HTTPD_SOCK_ERR_TIMEOUT && ++timeouts < 10) continue;
            if (n <= 0) {
                ota_set(OTA_FAILED, -1, "conexão perdida");
                goto fail;
            }
            timeouts = 0;
            have += (size_t)n;
        }
        int r = (int)have;
        if (!begun) {
            if (check_image_head(buf, r, s_ota_version, sizeof(s_ota_version)) != ESP_OK) {
                ota_set(OTA_FAILED, -1, NULL);
                goto fail;
            }
            /* Sequential erase while writing keeps the UI responsive. */
            if (esp_ota_begin(part, OTA_WITH_SEQUENTIAL_WRITES, &h) != ESP_OK) {
                ota_set(OTA_FAILED, -1, "não abriu a partição");
                goto fail;
            }
            begun = true;
        }
        if (esp_ota_write(h, buf, r) != ESP_OK) {
            ota_set(OTA_FAILED, -1, "erro ao gravar a flash");
            goto fail;
        }
        got += r;
        s_ota_pct = (int)((int64_t)got * 100 / total);
    }
    ota_set(OTA_VERIFYING, 100, "verifying");
    if (esp_ota_end(h) != ESP_OK) {
        begun = false;
        ota_set(OTA_FAILED, -1, "imagem inválida");
        goto fail;
    }
    if (esp_ota_set_boot_partition(part) != ESP_OK) {
        ota_set(OTA_FAILED, -1, "não selecionou a partição");
        goto fail_nobegin;
    }
    report_line("ota: %s written in %.1f s, rebooting", s_ota_version,
                (esp_timer_get_time() - t0) / 1e6);
    ota_set(OTA_REBOOTING, 100, "rebooting");
    httpd_resp_set_type(req, "application/json");
    char ok[96];
    snprintf(ok, sizeof(ok), "{\"ok\":true,\"version\":\"%s\"}", s_ota_version);
    httpd_resp_sendstr(req, ok);
    xTaskCreate(reboot_later_task, "reboot", 2048, NULL, 5, NULL);
    return ESP_OK;
fail:
    if (begun) esp_ota_abort(h);
fail_nobegin:
    httpd_resp_set_status(req, "400 Bad Request");
    char err[176];
    snprintf(err, sizeof(err), "{\"ok\":false,\"error\":\"%s\"}", s_ota_msg);
    return httpd_resp_sendstr(req, err);
}

/* Why a download did not start: the last HTTP status and TLS error seen, and
 * the host (GitHub redirects to its CDN). Shown on the screen, since the Dial
 * has no log to read. */
static struct {
    int status, tls;
    char host[40];
} s_dg;

static esp_err_t ota_http_ev(esp_http_client_event_t *e)
{
    switch (e->event_id) {
    case HTTP_EVENT_ON_CONNECTED: {
        char u[96] = "";
        esp_http_client_get_url(e->client, u, sizeof(u));
        const char *h = strstr(u, "://");
        h = h ? h + 3 : u;
        snprintf(s_dg.host, sizeof(s_dg.host), "%.*s", (int)strcspn(h, "/:?"), h);
        break;
    }
    case HTTP_EVENT_ON_HEADER: s_dg.status = esp_http_client_get_status_code(e->client); break;
    case HTTP_EVENT_DISCONNECTED: {
        int tls = 0;
        if (e->data && esp_tls_get_and_clear_last_error((esp_tls_error_handle_t)e->data, &tls, NULL) != ESP_OK && tls)
            s_dg.tls = tls;
        break;
    }
    default: break;
    }
    return ESP_OK;
}

static void ota_diag_msg(char *m, size_t n, esp_err_t e)
{
    unsigned ram = (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) / 1024);
    if (s_dg.status >= 400)
        snprintf(m, n, "GitHub respondeu HTTP %d (%.39s)", s_dg.status, s_dg.host);
    else if (s_dg.tls)
        snprintf(m, n, "conexão segura falhou: -0x%04x em %.39s · RAM %u KB", (unsigned)-s_dg.tls, s_dg.host, ram);
    else
        snprintf(m, n, "não conectou: %.24s%s%.39s · RAM %u KB", esp_err_to_name(e), s_dg.host[0] ? " em " : "",
                 s_dg.host, ram);
}

static void url_ota_task(void *arg)
{
    char *url = arg;
    esp_http_client_config_t http = {
        .url = url,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .timeout_ms = 15000,
        .keep_alive_enable = true,
        .buffer_size = 4096,
        .buffer_size_tx = 2048,
        .event_handler = ota_http_ev,
    };
    esp_https_ota_config_t cfg = {.http_config = &http};
    esp_https_ota_handle_t h = NULL;
    ota_set(OTA_RECEIVING, 0, "connecting");
    report_line("ota: downloading %s", url);
    /* Wait for a DialCore update in flight: never both at once. */
    for (int i = 0; i < 600 && dcota_busy(); i++) vTaskDelay(pdMS_TO_TICKS(500));
    esp_err_t be = ESP_FAIL;
    for (int i = 0; i < 3; i++) { /* TLS/DNS hiccups (often HA connecting at the same time) */
        memset(&s_dg, 0, sizeof(s_dg));
        be = esp_https_ota_begin(&cfg, &h);
        if (be == ESP_OK) break;
        h = NULL;
        vTaskDelay(pdMS_TO_TICKS(2000));
    }
    if (be != ESP_OK) {
        char m[128];
        ota_diag_msg(m, sizeof(m), be);
        report_line("ota: %s", m);
        ota_set(OTA_FAILED, -1, m);
        goto out;
    }
    esp_app_desc_t d;
    if (esp_https_ota_get_img_desc(h, &d) != ESP_OK || strncmp(d.project_name, "dialos", 6) != 0) {
        ota_set(OTA_FAILED, -1, "não é uma imagem DialOS");
        esp_https_ota_abort(h);
        goto out;
    }
    snprintf(s_ota_version, sizeof(s_ota_version), "%.31s", d.version);
    if (strcmp(d.version, esp_app_get_description()->version) == 0) {
        esp_https_ota_abort(h);
        ota_set(OTA_UPTODATE, -1, "já está na versão mais recente");
        dcota_sync_now(); /* "Atualizar" also brings a stale DialCore along */
        goto out;
    }
    int total = esp_https_ota_get_image_size(h);
    esp_err_t e;
    /* A frozen connection keeps answering "in progress" with no data: the
       watchdog turns that into a failure instead of a ring stuck forever. */
    int last = -1;
    int64_t moved = esp_timer_get_time();
    bool stalled = false;
    while ((e = esp_https_ota_perform(h)) == ESP_ERR_HTTPS_OTA_IN_PROGRESS) {
        int rd = esp_https_ota_get_image_len_read(h);
        if (total > 0) s_ota_pct = (int)((int64_t)rd * 100 / total);
        int64_t t = esp_timer_get_time();
        if (rd != last) {
            last = rd;
            moved = t;
        } else if (t - moved > 30000000) {
            stalled = true;
            break;
        } else {
            vTaskDelay(pdMS_TO_TICKS(10));
        }
    }
    if (stalled || e != ESP_OK || !esp_https_ota_is_complete_data_received(h)) {
        ota_set(OTA_FAILED, -1, stalled ? "download parado há 30 s" : "download interrompido");
        esp_https_ota_abort(h);
        goto out;
    }
    ota_set(OTA_VERIFYING, 100, "verifying");
    if (esp_https_ota_finish(h) != ESP_OK) {
        ota_set(OTA_FAILED, -1, "imagem inválida");
        goto out;
    }
    ota_set(OTA_REBOOTING, 100, "rebooting");
    report_line("ota: %s downloaded, rebooting", s_ota_version);
    vTaskDelay(pdMS_TO_TICKS(1200));
    esp_restart();
out:
    free(url);
    vTaskDelete(NULL);
}

esp_err_t ota_start_url(const char *u)
{
    if (s_ota_phase == OTA_RECEIVING || s_ota_phase == OTA_VERIFYING || s_ota_phase == OTA_REBOOTING) {
        return ESP_ERR_INVALID_STATE;
    }
    if (!s_state.connected) return ESP_ERR_WIFI_NOT_CONNECT;
    char *url = strdup(u ? u : CONFIG_DIALOS_OTA_DEFAULT_URL);
    s_ota_version[0] = 0;
    ota_set(OTA_RECEIVING, 0, "connecting");
    if (!url || xTaskCreate(url_ota_task, "ota_url", 8192, url, 5, NULL) != pdPASS) {
        free(url);
        ota_set(OTA_FAILED, -1, "sem memória");
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

static esp_err_t h_ota_url(httpd_req_t *req)
{
    cJSON *j = read_json_body(req);
    const cJSON *u = j ? cJSON_GetObjectItem(j, "url") : NULL;
    if (s_ota_phase == OTA_RECEIVING || s_ota_phase == OTA_VERIFYING) {
        cJSON_Delete(j);
        httpd_resp_set_status(req, "409 Conflict");
        return httpd_resp_sendstr(req, "{\"ok\":false,\"error\":\"update already running\"}");
    }
    if (!cJSON_IsString(u) || strncmp(u->valuestring, "https://", 8) != 0) {
        cJSON_Delete(j);
        httpd_resp_set_status(req, "400 Bad Request");
        return httpd_resp_sendstr(req, "{\"ok\":false,\"error\":\"need an https:// url\"}");
    }
    char *url = strdup(u->valuestring);
    cJSON_Delete(j);
    s_ota_version[0] = 0;
    /* Claim the OTA state here (httpd handlers run one at a time), so a
     * second tap cannot start a parallel download. */
    ota_set(OTA_RECEIVING, 0, "connecting");
    if (!url || xTaskCreate(url_ota_task, "ota_url", 8192, url, 5, NULL) != pdPASS) {
        free(url);
        ota_set(OTA_FAILED, -1, "sem memória");
        httpd_resp_set_status(req, "500 Internal Server Error");
        return httpd_resp_sendstr(req, "{\"ok\":false,\"error\":\"no memory\"}");
    }
    return httpd_resp_sendstr(req, "{\"ok\":true}");
}

static esp_err_t h_rollback(httpd_req_t *req)
{
    if (!esp_ota_check_rollback_is_possible()) {
        httpd_resp_set_status(req, "409 Conflict");
        return httpd_resp_sendstr(req, "{\"ok\":false,\"error\":\"no previous firmware\"}");
    }
    httpd_resp_sendstr(req, "{\"ok\":true}");
    vTaskDelay(pdMS_TO_TICKS(300));
    esp_ota_mark_app_invalid_rollback_and_reboot();
    return ESP_OK;
}

static esp_err_t h_reboot(httpd_req_t *req)
{
    httpd_resp_sendstr(req, "{\"ok\":true}");
    xTaskCreate(reboot_later_task, "reboot", 2048, NULL, 5, NULL);
    return ESP_OK;
}

static esp_err_t h_scan(httpd_req_t *req)
{
    wifi_lock();
    wifi_scan_run();
    cJSON *a = cJSON_CreateArray();
    for (int i = 0; i < s_scan_n; i++) {
        bool dup = !s_scan[i].ssid[0];
        for (int k = 0; k < i && !dup; k++) dup = !strcmp((char *)s_scan[k].ssid, (char *)s_scan[i].ssid);
        if (dup) continue; /* one line per network (mesh APs repeat the name) */
        cJSON *o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "ssid", (const char *)s_scan[i].ssid);
        cJSON_AddNumberToObject(o, "rssi", s_scan[i].rssi);
        cJSON_AddNumberToObject(o, "ch", s_scan[i].primary);
        cJSON_AddBoolToObject(o, "open", s_scan[i].authmode == WIFI_AUTH_OPEN);
        bool saved = false;
        for (int k = 0; k < s_saved_n && !saved; k++) saved = !strcmp(s_saved[k].ssid, (char *)s_scan[i].ssid);
        cJSON_AddBoolToObject(o, "saved", saved);
        cJSON_AddItemToArray(a, o);
    }
    wifi_unlock();
    return send_json(req, a);
}

/* ------------------------------------------------------------ DialCore */

static esp_err_t h_dc_info(httpd_req_t *req)
{
    static const char *pn[] = {"idle", "receiving", "verifying", "rebooting", "failed", "uptodate"};
    link_state_t l;
    link_get_state(&l);
    int pct;
    const char *msg, *ver;
    ota_phase_t p = dcota_phase(&pct, &msg, &ver);
    cJSON *r = cJSON_CreateObject();
    cJSON_AddBoolToObject(r, "alive", l.alive);
    cJSON_AddStringToObject(r, "peer", l.peer);
    cJSON_AddStringToObject(r, "version", link_peer_version());
    cJSON_AddNumberToObject(r, "rtt_us", l.rtt_us);
    cJSON_AddStringToObject(r, "phase", pn[p]);
    cJSON_AddNumberToObject(r, "progress", pct);
    cJSON_AddStringToObject(r, "message", msg);
    cJSON_AddStringToObject(r, "target", ver);
    cJSON_AddStringToObject(r, "default_url", DCOTA_DEFAULT_URL);
    return send_json(req, r);
}

static esp_err_t h_dc_upload(httpd_req_t *req)
{
    int total = req->content_len;
    if (total <= 0 || total > 0x1C0000) {
        httpd_resp_set_status(req, "400 Bad Request");
        return httpd_resp_sendstr(req, "{\"ok\":false,\"error\":\"tamanho inválido\"}");
    }
    uint8_t *img = heap_caps_malloc(total, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!img) {
        httpd_resp_set_status(req, "500 Internal Server Error");
        return httpd_resp_sendstr(req, "{\"ok\":false,\"error\":\"sem memória\"}");
    }
    int got = 0, timeouts = 0;
    while (got < total) {
        int n = httpd_req_recv(req, (char *)img + got, total - got);
        if (n == HTTPD_SOCK_ERR_TIMEOUT && ++timeouts < 10) continue;
        if (n <= 0) {
            free(img);
            httpd_resp_set_status(req, "400 Bad Request");
            return httpd_resp_sendstr(req, "{\"ok\":false,\"error\":\"conexão perdida\"}");
        }
        timeouts = 0;
        got += n;
    }
    esp_err_t e = dcota_start_buffer(img, total);
    if (e != ESP_OK) {
        httpd_resp_set_status(req, "409 Conflict");
        return httpd_resp_sendstr(req, "{\"ok\":false,\"error\":\"atualização em andamento\"}");
    }
    return httpd_resp_sendstr(req, "{\"ok\":true}");
}

static esp_err_t h_dc_url(httpd_req_t *req)
{
    cJSON *j = req->content_len > 0 ? read_json_body(req) : NULL;
    const cJSON *u = j ? cJSON_GetObjectItem(j, "url") : NULL;
    const char *url = cJSON_IsString(u) && strncmp(u->valuestring, "https://", 8) == 0 ? u->valuestring : NULL;
    esp_err_t e = s_state.connected ? dcota_start_url(url) : ESP_ERR_WIFI_NOT_CONNECT;
    cJSON_Delete(j);
    if (e != ESP_OK) {
        httpd_resp_set_status(req, "409 Conflict");
        return httpd_resp_sendstr(req, e == ESP_ERR_WIFI_NOT_CONNECT ? "{\"ok\":false,\"error\":\"sem internet\"}"
                                                                    : "{\"ok\":false,\"error\":\"atualização em andamento\"}");
    }
    return httpd_resp_sendstr(req, "{\"ok\":true}");
}

static void connect_sta(const char *ssid, const char *pass)
{
    wifi_config_t wc = {0};
    /* 32-byte SSID / 64-char key fill the fields with no terminator, as the driver expects */
    memcpy(wc.sta.ssid, ssid, strnlen(ssid, sizeof(wc.sta.ssid)));
    memcpy(wc.sta.password, pass, strnlen(pass, sizeof(wc.sta.password)));
    wc.sta.threshold.authmode = pass[0] ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
    wc.sta.pmf_cfg.capable = true;
    snprintf(s_state.ssid, sizeof(s_state.ssid), "%s", ssid);
    esp_wifi_disconnect();
    esp_wifi_set_config(WIFI_IF_STA, &wc);
    esp_wifi_connect();
}

static esp_err_t h_wifi(httpd_req_t *req)
{
    cJSON *j = read_json_body(req);
    const cJSON *sj = j ? cJSON_GetObjectItem(j, "ssid") : NULL;
    const cJSON *pj = j ? cJSON_GetObjectItem(j, "pass") : NULL;
    const char *pass = cJSON_IsString(pj) ? pj->valuestring : "";
    bool ok = cJSON_IsString(sj) && sj->valuestring[0] && strlen(sj->valuestring) < 33 && strlen(pass) < 65 &&
              (!pass[0] || strlen(pass) >= 8);
    if (ok) {
        wifi_lock();
        snprintf(s_try.ssid, sizeof(s_try.ssid), "%s", sj->valuestring);
        snprintf(s_try.pass, sizeof(s_try.pass), "%s", pass);
        s_try_pending = true;
        wifi_unlock();
        xEventGroupSetBits(s_ev, EV_REQ);
        report_line("wifi: trying \"%s\" (saved if it connects)", sj->valuestring);
    }
    if (cJSON_IsString(pj)) memset(pj->valuestring, 0, strlen(pj->valuestring));
    cJSON_Delete(j);
    if (!ok) {
        httpd_resp_set_status(req, "400 Bad Request");
        return httpd_resp_sendstr(req, "{\"ok\":false,\"error\":\"nome da rede e senha (8 a 64 caracteres, ou vazia)\"}");
    }
    return httpd_resp_sendstr(req, "{\"ok\":true}");
}

static esp_err_t h_wifi_get(httpd_req_t *req)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "connected", s_state.connected);
    cJSON_AddStringToObject(o, "ssid", s_state.connected ? s_state.ssid : "");
    cJSON_AddNumberToObject(o, "rssi", s_state.rssi);
    cJSON_AddBoolToObject(o, "setup", s_state.ap_mode);
    cJSON_AddStringToObject(o, "msg", s_state.wifi_msg);
    cJSON *a = cJSON_AddArrayToObject(o, "saved");
    wifi_lock();
    for (int i = 0; i < s_saved_n; i++) cJSON_AddItemToArray(a, cJSON_CreateString(s_saved[i].ssid));
    wifi_unlock();
    return send_json(req, o);
}

static esp_err_t h_wifi_forget(httpd_req_t *req)
{
    cJSON *j = read_json_body(req);
    const cJSON *sj = j ? cJSON_GetObjectItem(j, "ssid") : NULL;
    bool found = false;
    if (cJSON_IsString(sj)) {
        wifi_lock();
        for (int i = 0; i < s_saved_n; i++) {
            if (strcmp(s_saved[i].ssid, sj->valuestring)) continue;
            memmove(&s_saved[i], &s_saved[i + 1], (s_saved_n - i - 1) * sizeof(s_saved[0]));
            memset(&s_saved[--s_saved_n], 0, sizeof(s_saved[0]));
            saved_store();
            found = true;
            break;
        }
        wifi_unlock();
    }
    cJSON_Delete(j);
    return httpd_resp_sendstr(req, found ? "{\"ok\":true}" : "{\"ok\":false}");
}

static esp_err_t h_wifi_page(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, wifi_html_start, wifi_html_end - wifi_html_start);
}

/* Captive portal: on the setup network every unknown address (iOS asks for
 * captive.apple.com/hotspot-detect.html) lands on the Wi-Fi page. */
static esp_err_t h_404(httpd_req_t *req, httpd_err_code_t err)
{
    if (s_state.ap_mode) {
        httpd_resp_set_status(req, "302 Found");
        httpd_resp_set_hdr(req, "Location", "http://192.168.4.1/wifi");
        httpd_resp_set_hdr(req, "Cache-Control", "no-store");
        return httpd_resp_send(req, "", 0);
    }
    httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "not found");
    return ESP_FAIL;
}

/* ------------------------------------------------------------ Home Assistant */

static esp_err_t h_ha_get(httpd_req_t *req)
{
    /* every ha_conn_t, in order (HA_IDLE was missing: an idle house read past the
       end and crashed the web server, 0.32.2) */
    static const char *const conn[] = {"unconfigured", "wait_wifi", "connecting", "online",
                                       "auth_failed", "offline",      "idle"};
    _Static_assert(sizeof(conn) / sizeof(conn[0]) == HA_IDLE + 1, "a name for every ha_conn_t");
    cJSON *arr = cJSON_CreateArray();
    for (int i = 0; i < HA_HOUSES; i++) {
        char url[128], msg[64];
        char *ents = malloc(1024);
        bool tok;
        ha_config_get(i, url, sizeof(url), ents, ents ? 1024 : 0, &tok);
        ha_conn_t c = ha_status(i, msg, sizeof(msg));
        cJSON *o = cJSON_CreateObject();
        cJSON_AddNumberToObject(o, "house", i);
        cJSON_AddStringToObject(o, "name", ha_house_name(i));
        cJSON_AddStringToObject(o, "url", url);
        cJSON_AddStringToObject(o, "entities", ents ? ents : "");
        cJSON_AddBoolToObject(o, "has_token", tok);
        cJSON_AddStringToObject(o, "status", (unsigned)c <= HA_IDLE ? conn[c] : "unknown");
        cJSON_AddStringToObject(o, "message", msg);
        EXT_RAM_BSS_ATTR static ha_entity_t e[HA_MAX_ENT]; /* httpd task only */
        int n = ha_entities(i, e, HA_MAX_ENT);
        cJSON_AddNumberToObject(o, "count", n);
        cJSON *list = cJSON_AddArrayToObject(o, "items");
        for (int k = 0; k < n; k++) {
            cJSON *it = cJSON_CreateObject();
            cJSON_AddStringToObject(it, "id", e[k].id);
            cJSON_AddStringToObject(it, "name", e[k].name);
            cJSON_AddStringToObject(it, "state", e[k].state);
            cJSON_AddItemToArray(list, it);
        }
        cJSON_AddItemToArray(arr, o);
        free(ents);
    }
    return send_json(req, arr);
}

static esp_err_t h_ha_set(httpd_req_t *req)
{
    cJSON *j = read_json_body(req);
    const cJSON *h = j ? cJSON_GetObjectItem(j, "house") : NULL;
    const cJSON *u = j ? cJSON_GetObjectItem(j, "url") : NULL;
    const cJSON *t = j ? cJSON_GetObjectItem(j, "token") : NULL;
    const cJSON *e = j ? cJSON_GetObjectItem(j, "entities") : NULL;
    esp_err_t r = ESP_ERR_INVALID_ARG;
    int house = cJSON_IsNumber(h) ? h->valueint : -1; /* h dies with j */
    if (cJSON_IsNumber(h) && cJSON_IsString(u) && u->valuestring[0]) {
        r = ha_config_set(h->valueint, u->valuestring, cJSON_IsString(t) ? t->valuestring : NULL,
                          cJSON_IsString(e) ? e->valuestring : NULL);
    }
    if (cJSON_IsString(t)) memset(t->valuestring, 0, strlen(t->valuestring));
    cJSON_Delete(j);
    if (r != ESP_OK) {
        httpd_resp_set_status(req, "400 Bad Request");
        return httpd_resp_sendstr(req, r == ESP_ERR_INVALID_SIZE    ? "{\"ok\":false,\"error\":\"texto longo demais\"}"
                                       : r == ESP_ERR_INVALID_STATE ? "{\"ok\":false,\"error\":\"o endereço mudou: cole o token de novo\"}"
                                                                    : "{\"ok\":false,\"error\":\"endereço ou token inválido\"}");
    }
    report_line("ha: house %d saved", house);
    return httpd_resp_sendstr(req, "{\"ok\":true}");
}

static esp_err_t h_ha_clear(httpd_req_t *req)
{
    cJSON *j = read_json_body(req);
    const cJSON *h = j ? cJSON_GetObjectItem(j, "house") : NULL;
    esp_err_t r = cJSON_IsNumber(h) ? ha_config_clear(h->valueint) : ESP_ERR_INVALID_ARG;
    cJSON_Delete(j);
    return httpd_resp_sendstr(req, r == ESP_OK ? "{\"ok\":true}" : "{\"ok\":false}");
}

static esp_err_t h_pin_get(httpd_req_t *req)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "set", pin_is_set());
    cJSON_AddNumberToObject(o, "length", pin_length());
    cJSON_AddNumberToObject(o, "locked_s", pin_locked_seconds());
    return send_json(req, o);
}

static esp_err_t h_pin_set(httpd_req_t *req)
{
    cJSON *j = read_json_body(req);
    const cJSON *o = j ? cJSON_GetObjectItem(j, "old") : NULL;
    const cJSON *p = j ? cJSON_GetObjectItem(j, "pin") : NULL;
    pin_result_t r = cJSON_IsString(p) ? pin_change(cJSON_IsString(o) ? o->valuestring : "", p->valuestring) : PIN_WRONG;
    if (cJSON_IsString(o)) memset(o->valuestring, 0, strlen(o->valuestring));
    if (cJSON_IsString(p)) memset(p->valuestring, 0, strlen(p->valuestring));
    cJSON_Delete(j);
    if (r == PIN_OK) return httpd_resp_sendstr(req, "{\"ok\":true}");
    httpd_resp_set_status(req, "403 Forbidden");
    return httpd_resp_sendstr(req, r == PIN_LOCKED ? "{\"ok\":false,\"error\":\"bloqueado: espere 5 min\"}"
                                                   : "{\"ok\":false,\"error\":\"PIN atual errado ou PIN novo inválido (4 a 6 dígitos)\"}");
}

static esp_err_t h_metrics(httpd_req_t *req)
{
    metrics_t m;
    metrics_get(&m);
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "version", esp_app_get_description()->version);
    cJSON_AddNumberToObject(o, "uptime_s", (double)(esp_timer_get_time() / 1000000));
    cJSON_AddNumberToObject(o, "boot_ms", m.boot_ms);
    cJSON_AddBoolToObject(o, "boot_from_power", m.boot_from_power);
    uint32_t p50, p95, n;
    if (dial_ui_knob_latency(&p50, &p95)) {
        cJSON_AddNumberToObject(o, "knob_p50_ms", p50 / 1000.0);
        cJSON_AddNumberToObject(o, "knob_p95_ms", p95 / 1000.0);
    }
    if (dial_ui_event_latency(&p50, &p95, &n)) {
        cJSON_AddNumberToObject(o, "ha_p50_ms", p50 / 1000.0);
        cJSON_AddNumberToObject(o, "ha_p95_ms", p95 / 1000.0);
    }
    cJSON_AddNumberToObject(o, "ha_samples", n);
    cJSON_AddNumberToObject(o, "trend_hours", m.hours);
    cJSON_AddNumberToObject(o, "internal_slope_bph", m.internal_slope);
    cJSON_AddNumberToObject(o, "psram_slope_bph", m.psram_slope);
    cJSON_AddNumberToObject(o, "internal_min", m.internal_min);
    cJSON_AddNumberToObject(o, "internal_largest", heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
    cJSON_AddNumberToObject(o, "psram_free", heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    cJSON_AddNumberToObject(o, "psram_min", heap_caps_get_minimum_free_size(MALLOC_CAP_SPIRAM));
    cJSON_AddNumberToObject(o, "psram_largest", heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM));
    cJSON *hs = cJSON_AddArrayToObject(o, "houses");
    for (int i = 0; i < HA_HOUSES; i++) {
        ha_stats_t st;
        ha_stats(i, &st);
        cJSON *x = cJSON_CreateObject();
        cJSON_AddNumberToObject(x, "conn", st.conn);
        cJSON_AddBoolToObject(x, "synced", st.synced);
        cJSON_AddNumberToObject(x, "online_s", st.online_s);
        cJSON_AddNumberToObject(x, "connects", st.connects);
        cJSON_AddNumberToObject(x, "drops", st.drops);
        cJSON_AddNumberToObject(x, "msgs", st.msgs);
        cJSON_AddNumberToObject(x, "calls", st.calls);
        cJSON_AddNumberToObject(x, "call_err", st.call_err);
        cJSON_AddNumberToObject(x, "call_lost", st.call_lost);
        cJSON_AddNumberToObject(x, "reply_ms_avg", st.reply_ms_avg);
        cJSON_AddNumberToObject(x, "reply_ms_max", st.reply_ms_max);
        cJSON_AddNumberToObject(x, "stack_free", st.stack_free);
        ha_energy_t en;
        bool en_ok = ha_energy(i, &en);
        cJSON *ex = cJSON_AddObjectToObject(x, "energy");
        cJSON_AddBoolToObject(ex, "ok", en_ok);
        cJSON_AddNumberToObject(ex, "pv", en.n_src[0]);
        cJSON_AddNumberToObject(ex, "grid", en.n_src[1]);
        cJSON_AddNumberToObject(ex, "bat", en.n_src[2]);
        cJSON_AddNumberToObject(ex, "age_s", en.at_us ? (double)((esp_timer_get_time() - en.at_us) / 1000000) : -1);
        cJSON_AddItemToArray(hs, x);
    }
    cam_stats_t cs;
    cam_stats(&cs);
    cJSON *c = cJSON_AddObjectToObject(o, "cam");
    cJSON_AddNumberToObject(c, "frames", cs.frames);
    cJSON_AddNumberToObject(c, "fetch_err", cs.fetch_err);
    cJSON_AddNumberToObject(c, "decode_err", cs.decode_err);
    cJSON_AddNumberToObject(c, "mem_skip", cs.mem_skip);
    cJSON_AddNumberToObject(c, "fetch_ms_avg", cs.fetch_ms_avg);
    cJSON_AddNumberToObject(c, "fetch_ms_max", cs.fetch_ms_max);
    cJSON_AddNumberToObject(c, "stack_free", cs.stack_free);
    EXT_RAM_BSS_ATTR static metrics_sample_t v[METRICS_SAMPLES];
    int k = metrics_samples(v, METRICS_SAMPLES);
    cJSON *a = cJSON_AddArrayToObject(o, "samples"); /* [min, internal, psram, largest] */
    for (int i = 0; i < k; i++) {
        const double row[4] = {v[i].t_min, v[i].internal, v[i].psram, v[i].largest};
        cJSON_AddItemToArray(a, cJSON_CreateDoubleArray(row, 4));
    }
    return send_json(req, o);
}

/* The last crash (coredump partition): task, PC, cause and backtrace, to map
 * with the release's dialos-s3.elf (addr2line). */
static esp_err_t h_crash(httpd_req_t *req)
{
    cJSON *o = cJSON_CreateObject();
    esp_core_dump_summary_t *sm = malloc(sizeof(*sm));
    if (sm && esp_core_dump_image_check() == ESP_OK && esp_core_dump_get_summary(sm) == ESP_OK) {
        char hex[12];
        cJSON_AddStringToObject(o, "task", sm->exc_task);
        snprintf(hex, sizeof(hex), "0x%08lx", (unsigned long)sm->exc_pc);
        cJSON_AddStringToObject(o, "pc", hex);
        cJSON_AddNumberToObject(o, "cause", sm->ex_info.exc_cause);
        snprintf(hex, sizeof(hex), "0x%08lx", (unsigned long)sm->ex_info.exc_vaddr);
        cJSON_AddStringToObject(o, "vaddr", hex);
        cJSON *bt = cJSON_AddArrayToObject(o, "bt");
        for (uint32_t i = 0; i < sm->exc_bt_info.depth && i < 16; i++) {
            snprintf(hex, sizeof(hex), "0x%08lx", (unsigned long)sm->exc_bt_info.bt[i]);
            cJSON_AddItemToArray(bt, cJSON_CreateString(hex));
        }
        cJSON_AddBoolToObject(o, "bt_corrupted", sm->exc_bt_info.corrupted);
        cJSON_AddStringToObject(o, "elf_sha", (const char *)sm->app_elf_sha256);
        /* a dump left by an older firmware: not about the one running */
        cJSON_AddBoolToObject(o, "old", strncmp((const char *)sm->app_elf_sha256, esp_app_get_elf_sha256_str(), 9) != 0);
    } else {
        cJSON_AddBoolToObject(o, "none", true);
    }
    free(sm);
    cJSON_AddStringToObject(o, "running_elf_sha", esp_app_get_elf_sha256_str());
    cJSON_AddStringToObject(o, "reset", reset_text(esp_reset_reason()));
    return send_json(req, o);
}

static esp_err_t h_palm(httpd_req_t *req)
{
    char b[640];
    palm_report(b, sizeof(b));
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, b);
}

/* The battery log (power.h): [min, mV, %x10, dark %, saving %] every 5 min. */
static esp_err_t h_power(httpd_req_t *req)
{
    power_log_t *l = malloc(POWER_LOG_N * sizeof(*l));
    if (!l) return httpd_resp_send_500(req);
    int n = power_log(l, POWER_LOG_N);
    cJSON *o = cJSON_CreateObject();
    cJSON *a = cJSON_AddArrayToObject(o, "log");
    for (int i = 0; i < n; i++) {
        /* flags: POWER_F_* (power.h); a boot has flags 128 and its reset reason in [3] */
        /* [6]: a boot from hibernation, what woke it (1 timer, 2 knob, 3 touch, 4 other) */
        int v[7] = {(int)l[i].min, l[i].mv, l[i].pct10, l[i].dark, l[i].sleep, l[i].flags, l[i].wake};
        cJSON_AddItemToArray(a, cJSON_CreateIntArray(v, 7));
    }
    free(l);
    cJSON_AddNumberToObject(o, "now", power_now_min()); /* the log's time base, for the chart */
    /* right now: what the saving is doing */
    power_t p;
    power_get(&p);
    cJSON *st = cJSON_AddObjectToObject(o, "state");
    cJSON_AddBoolToObject(st, "usb", p.usb);
    cJSON_AddNumberToObject(st, "mv", p.mv);
    cJSON_AddNumberToObject(st, "pct", p.pct);
    cJSON_AddNumberToObject(st, "ma", p.ma);
    cJSON_AddBoolToObject(st, "saving", energy_saving());
    cJSON_AddBoolToObject(st, "sleeping", energy_sleeping());
    cJSON_AddBoolToObject(st, "radio_off", energy_radio_off());
    cJSON_AddBoolToObject(st, "core_low", link_low_power());
    cJSON_AddBoolToObject(st, "ble", comp_active());
    cJSON_AddStringToObject(st, "reset", reset_text(esp_reset_reason()));
    cJSON_AddNumberToObject(st, "uptime_s", (double)(esp_timer_get_time() / 1000000));
    return send_json(req, o);
}

/* Every POST: only from this page. A page on another site can make the
 * browser POST here, but it cannot add a custom header without a CORS
 * preflight, which this server never answers; and its Origin is not ours. */
static esp_err_t h_guard(httpd_req_t *req)
{
    char v[96];
    bool ok = httpd_req_get_hdr_value_str(req, "X-Dial", v, sizeof(v)) == ESP_OK && !strcmp(v, "1");
    if (ok && httpd_req_get_hdr_value_str(req, "Origin", v, sizeof(v)) == ESP_OK) {
        char host[64] = "";
        httpd_req_get_hdr_value_str(req, "Host", host, sizeof(host));
        const char *o = strstr(v, "://");
        ok = o && host[0] && !strcmp(o + 3, host);
    }
    if (!ok) {
        ESP_LOGW(TAG, "refused a POST to %s from another site", req->uri);
        httpd_resp_set_status(req, "403 Forbidden");
        return httpd_resp_sendstr(req, "{\"ok\":false,\"error\":\"só pela página do Dial\"}");
    }
    if (!webauth_allowed(req)) { /* the web UI asks the Dial, then repeats the request */
        httpd_resp_set_status(req, "401 Unauthorized");
        return httpd_resp_sendstr(req, "{\"ok\":false,\"auth\":true,\"error\":\"confirme no Dial\"}");
    }
    esp_err_t (*h)(httpd_req_t *) = (esp_err_t (*)(httpd_req_t *))req->user_ctx;
    return h(req);
}

static esp_err_t h_apps_get(httpd_req_t *req)
{
    cJSON *o = cJSON_CreateObject();
    cJSON *a = cJSON_AddArrayToObject(o, "apps");
    dial_ui_lock();
    for (int i = 0; i < apps_count(); i++) {
        const dpk_t *p = apps_get(i);
        cJSON *x = cJSON_CreateObject();
        cJSON_AddStringToObject(x, "id", p->id);
        cJSON_AddStringToObject(x, "name", p->name);
        cJSON_AddStringToObject(x, "version", p->version);
        cJSON_AddStringToObject(x, "house", ha_house_name(p->house));
        cJSON_AddStringToObject(x, "source", p->uploaded ? "upload" : "github");
        cJSON_AddItemToArray(a, x);
    }
    dial_ui_unlock();
    cJSON_AddStringToObject(o, "sync", apps_sync_status());
    return send_json(req, o);
}

/* Body: the package JSON itself. */
static esp_err_t h_apps_install(httpd_req_t *req)
{
    char err[96] = "";
    esp_err_t r = ESP_ERR_INVALID_SIZE;
    if (req->content_len > 0 && req->content_len <= 64 * 1024) {
        char *buf = heap_caps_malloc(req->content_len + 1, MALLOC_CAP_SPIRAM);
        int got = 0;
        while (buf && got < req->content_len) {
            int n = httpd_req_recv(req, buf + got, req->content_len - got);
            if (n <= 0) break;
            got += n;
        }
        if (buf && got == req->content_len) {
            buf[got] = 0;
            r = apps_install(buf, got, true, err, sizeof(err));
        }
        free(buf);
    }
    if (r == ESP_ERR_INVALID_SIZE && !err[0]) snprintf(err, sizeof(err), "pacote vazio ou maior que 64 KB");
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", r == ESP_OK);
    if (r != ESP_OK) {
        cJSON_AddStringToObject(o, "error", err[0] ? err : esp_err_to_name(r));
        httpd_resp_set_status(req, "400 Bad Request");
    } else {
        report_line("apps: package uploaded");
    }
    return send_json(req, o);
}

static esp_err_t h_apps_remove(httpd_req_t *req)
{
    cJSON *j = read_json_body(req);
    const cJSON *id = j ? cJSON_GetObjectItem(j, "id") : NULL;
    esp_err_t r = cJSON_IsString(id) ? apps_remove(id->valuestring) : ESP_ERR_INVALID_ARG;
    cJSON_Delete(j);
    return httpd_resp_sendstr(req, r == ESP_OK ? "{\"ok\":true}" : "{\"ok\":false}");
}

static esp_err_t h_apps_sync(httpd_req_t *req)
{
    esp_err_t r = apps_sync_start();
    if (r == ESP_OK) return httpd_resp_sendstr(req, "{\"ok\":true}");
    return httpd_resp_sendstr(req, "{\"ok\":false,\"error\":\"sem Wi-Fi ou já procurando\"}");
}

static void http_start(void)
{
    httpd_config_t c = HTTPD_DEFAULT_CONFIG();
    c.max_uri_handlers = 36;
    c.stack_size = 8192;
    c.recv_wait_timeout = 10;
    c.lru_purge_enable = true;
    if (httpd_start(&s_http, &c) != ESP_OK) {
        ESP_LOGE(TAG, "http server failed");
        return;
    }
    const httpd_uri_t uris[] = {
        {.uri = "/", .method = HTTP_GET, .handler = h_index},
        {.uri = "/api/info", .method = HTTP_GET, .handler = h_info},
        {.uri = "/api/power", .method = HTTP_GET, .handler = h_power},
        {.uri = "/api/palm", .method = HTTP_GET, .handler = h_palm},
        {.uri = "/api/crash", .method = HTTP_GET, .handler = h_crash},
        {.uri = "/api/ota", .method = HTTP_POST, .handler = h_ota_upload},
        {.uri = "/api/ota/url", .method = HTTP_POST, .handler = h_ota_url},
        {.uri = "/api/ota/status", .method = HTTP_GET, .handler = h_ota_status},
        {.uri = "/api/ota/rollback", .method = HTTP_POST, .handler = h_rollback},
        {.uri = "/api/reboot", .method = HTTP_POST, .handler = h_reboot},
        {.uri = "/api/wifi/scan", .method = HTTP_GET, .handler = h_scan},
        {.uri = "/api/wifi", .method = HTTP_POST, .handler = h_wifi},
        {.uri = "/api/wifi", .method = HTTP_GET, .handler = h_wifi_get},
        {.uri = "/api/wifi/forget", .method = HTTP_POST, .handler = h_wifi_forget},
        {.uri = "/wifi", .method = HTTP_GET, .handler = h_wifi_page},
        {.uri = "/api/dialcore", .method = HTTP_GET, .handler = h_dc_info},
        {.uri = "/api/dialcore/ota", .method = HTTP_POST, .handler = h_dc_upload},
        {.uri = "/api/dialcore/ota/url", .method = HTTP_POST, .handler = h_dc_url},
        {.uri = "/api/ha", .method = HTTP_GET, .handler = h_ha_get},
        {.uri = "/api/ha", .method = HTTP_POST, .handler = h_ha_set},
        {.uri = "/api/ha/clear", .method = HTTP_POST, .handler = h_ha_clear},
        {.uri = "/api/pin", .method = HTTP_GET, .handler = h_pin_get},
        {.uri = "/api/pin", .method = HTTP_POST, .handler = h_pin_set},
        {.uri = "/api/apps", .method = HTTP_GET, .handler = h_apps_get},
        {.uri = "/api/metrics", .method = HTTP_GET, .handler = h_metrics},
        {.uri = "/api/apps", .method = HTTP_POST, .handler = h_apps_install},
        {.uri = "/api/apps/remove", .method = HTTP_POST, .handler = h_apps_remove},
        {.uri = "/api/apps/sync", .method = HTTP_POST, .handler = h_apps_sync},
        {.uri = "/api/auth/request", .method = HTTP_POST, .handler = webauth_h_request},
        {.uri = "/api/auth/status", .method = HTTP_GET, .handler = webauth_h_status},
    };
    for (size_t i = 0; i < sizeof(uris) / sizeof(uris[0]); i++) {
        httpd_uri_t u = uris[i];
        if (u.method == HTTP_POST) { /* every change goes through the same-site check */
            u.user_ctx = (void *)u.handler;
            u.handler = h_guard;
        }
        httpd_register_uri_handler(s_http, &u);
    }
    httpd_register_err_handler(s_http, HTTPD_404_NOT_FOUND, h_404);
    s_state.http_up = true;
}

/* ------------------------------------------------------------ Wi-Fi */

/*
 * Saved networks: up to WIFI_SAVED_MAX in NVS "net"/"saved", most recently
 * used first. A network is saved only after it connected (a wrong password is
 * never kept). When not connected: scan, join the strongest saved network in
 * range. None (or none works) -> setup access point "DialOS-XXXX" with a
 * captive portal: the round screen shows a QR code, the iPhone camera joins
 * it and iOS opens the network page by itself. The same setup can be opened
 * on purpose from Ajustes (a new place), while still connected.
 */
static void set_msg(const char *fmt, const char *arg)
{
    snprintf(s_state.wifi_msg, sizeof(s_state.wifi_msg), fmt, arg ? arg : "");
}

static void saved_store(void)
{
    nvs_handle_t n;
    if (nvs_open("net", NVS_READWRITE, &n) != ESP_OK) return;
    nvs_set_blob(n, "saved", s_saved, sizeof(s_saved[0]) * s_saved_n);
    nvs_erase_key(n, "ssid"); /* the single network of earlier versions */
    nvs_erase_key(n, "pass");
    nvs_commit(n);
    nvs_close(n);
    s_state.saved_n = s_saved_n;
}

/* Put (or move) a network first. Caller holds the wifi lock. */
static void saved_put_front(const wifi_cred_t *c)
{
    int k = 0;
    wifi_cred_t keep[WIFI_SAVED_MAX];
    for (int i = 0; i < s_saved_n; i++) {
        if (strcmp(s_saved[i].ssid, c->ssid) && k < WIFI_SAVED_MAX - 1) keep[k++] = s_saved[i];
    }
    s_saved[0] = *c;
    memcpy(&s_saved[1], keep, k * sizeof(keep[0]));
    s_saved_n = k + 1;
    memset(keep, 0, sizeof(keep));
    saved_store();
}

static void saved_load(void)
{
    nvs_handle_t n;
    s_saved_n = 0;
    if (nvs_open("net", NVS_READONLY, &n) == ESP_OK) {
        size_t l = sizeof(s_saved);
        if (nvs_get_blob(n, "saved", s_saved, &l) == ESP_OK) s_saved_n = l / sizeof(s_saved[0]);
        wifi_cred_t c = {0};
        size_t sl = sizeof(c.ssid), pl = sizeof(c.pass);
        bool old = !s_saved_n && nvs_get_str(n, "ssid", c.ssid, &sl) == ESP_OK && c.ssid[0];
        if (old && nvs_get_str(n, "pass", c.pass, &pl) != ESP_OK) c.pass[0] = 0;
        nvs_close(n);
        if (old) saved_put_front(&c); /* migrate */
    }
    if (dial_sd_mounted()) {
        /* One-shot bootstrap: line 1 SSID, line 2 password; kept in NVS, removed from the card. */
        static const char *path = DIAL_SD_MOUNT "/dialos/wifi.txt";
        FILE *f = fopen(path, "r");
        if (f) {
            wifi_cred_t c = {0};
            bool ok = fgets(c.ssid, sizeof(c.ssid), f) != NULL;
            if (!fgets(c.pass, sizeof(c.pass), f)) c.pass[0] = 0;
            fclose(f);
            c.ssid[strcspn(c.ssid, "\r\n")] = 0;
            c.pass[strcspn(c.pass, "\r\n")] = 0;
            if (ok && c.ssid[0]) {
                saved_put_front(&c);
                if (remove(path) == 0) report_line("wifi: wifi.txt imported and deleted from the SD");
            }
            memset(&c, 0, sizeof(c));
        }
    }
    if (!s_saved_n && CONFIG_DIALOS_WIFI_SSID[0]) {
        snprintf(s_saved[0].ssid, sizeof(s_saved[0].ssid), "%s", CONFIG_DIALOS_WIFI_SSID);
        snprintf(s_saved[0].pass, sizeof(s_saved[0].pass), "%s", CONFIG_DIALOS_WIFI_PASSWORD);
        s_saved_n = 1; /* build default: not written to NVS */
    }
    s_state.saved_n = s_saved_n;
}

static void dns_task(void *arg);

static void start_ap(bool manual)
{
    int64_t now = esp_timer_get_time();
    s_ap_stop_at = 0;
    if (manual) {
        s_ap_manual = true;
        s_ap_manual_until = now + 10LL * 60 * 1000000; /* closes itself after 10 min unused */
    }
    s_state.ap_manual = s_ap_manual;
    if (s_state.ap_mode) return;
    uint8_t mac[6];
    esp_read_mac(mac, ESP_MAC_WIFI_SOFTAP);
    wifi_config_t ap = {0};
    snprintf((char *)ap.ap.ssid, sizeof(ap.ap.ssid), "DialOS-%02X%02X", mac[4], mac[5]);
    ap.ap.ssid_len = strlen((char *)ap.ap.ssid);
    /* 8 random digits, new each time (the QR code carries them): no default password in the air. */
    snprintf(s_state.ap_pass, sizeof(s_state.ap_pass), "%08lu", (unsigned long)(esp_random() % 100000000UL));
    snprintf((char *)ap.ap.password, sizeof(ap.ap.password), "%s", s_state.ap_pass);
    ap.ap.authmode = WIFI_AUTH_WPA2_PSK;
    ap.ap.max_connection = 2;
    ap.ap.channel = 6;
    esp_wifi_set_mode(WIFI_MODE_APSTA);
    esp_wifi_set_config(WIFI_IF_AP, &ap);
    snprintf(s_state.ap_ssid, sizeof(s_state.ap_ssid), "%s", (char *)ap.ap.ssid);
    ESP_LOGW(TAG, "setup AP %s password %s -> http://192.168.4.1", s_state.ap_ssid, s_state.ap_pass);
    if (!s_state.connected) snprintf(s_state.ip, sizeof(s_state.ip), "192.168.4.1");
    static bool dns_up;
    if (!dns_up) dns_up = xTaskCreate(dns_task, "dns", 3072, NULL, 3, NULL) == pdPASS;
    s_state.ap_mode = true;
    report_line("wifi: setup access point %s up (%s)", s_state.ap_ssid, manual ? "asked" : "no network");
}

static void stop_ap(void)
{
    s_ap_stop_at = 0;
    s_ap_manual = false;
    s_state.ap_manual = false;
    if (!s_state.ap_mode) return;
    esp_wifi_set_mode(WIFI_MODE_STA);
    s_state.ap_mode = false;
    s_state.ap_clients = 0;
    report_line("wifi: setup access point closed");
}

static int ap_clients(void)
{
    wifi_sta_list_t l;
    if (!s_state.ap_mode || esp_wifi_ap_get_sta_list(&l) != ESP_OK) return 0;
    return l.num;
}

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        wifi_event_sta_disconnected_t *d = data;
        s_disc_reason = d ? d->reason : 0;
        s_state.connected = false;
        xEventGroupClearBits(s_ev, EV_GOT_IP);
        xEventGroupSetBits(s_ev, EV_DISC); /* net_task reconnects (to the best saved network) */
        bus_post(BUS_NET, BUS_NET_DOWN, NULL, 0);
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *e = data;
        snprintf(s_state.ip, sizeof(s_state.ip), IPSTR, IP2STR(&e->ip_info.ip));
        s_state.connected = true;
        xEventGroupSetBits(s_ev, EV_GOT_IP);
        report_line("wifi: connected to \"%s\", ip %s", s_state.ssid, s_state.ip);
        esp_netif_sntp_start();
        bus_post(BUS_NET, BUS_NET_UP, NULL, 0);
    }
}

static const char *reason_text(uint8_t r)
{
    switch (r) {
    case WIFI_REASON_AUTH_FAIL:
    case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_AUTH_EXPIRE:
        return "senha errada: %s";
    case WIFI_REASON_NO_AP_FOUND:
        return "%s fora de alcance (só 2,4 GHz)";
    default:
        return "%s não respondeu";
    }
}

/* One connection attempt; true once there is an IP. */
static bool wifi_attempt(const wifi_cred_t *c, int timeout_ms)
{
    esp_wifi_disconnect();
    vTaskDelay(pdMS_TO_TICKS(250)); /* let the old link's disconnect event go by */
    xEventGroupClearBits(s_ev, EV_GOT_IP | EV_DISC);
    s_disc_reason = 0;
    connect_sta(c->ssid, c->pass);
    EventBits_t b = xEventGroupWaitBits(s_ev, EV_GOT_IP | EV_DISC, false, false, pdMS_TO_TICKS(timeout_ms));
    if (b & EV_GOT_IP) return true;
    esp_wifi_disconnect();
    report_line("wifi: \"%s\" failed (reason %u)", c->ssid, s_disc_reason);
    set_msg(reason_text(s_disc_reason), c->ssid);
    return false;
}

/* Strongest saved network in range. */
static bool pick_best(wifi_cred_t *out)
{
    wifi_lock();
    wifi_scan_run();
    int best = -1, best_rssi = -1000;
    for (int i = 0; i < s_scan_n; i++) {
        for (int k = 0; k < s_saved_n; k++) {
            if (!strcmp((const char *)s_scan[i].ssid, s_saved[k].ssid) && s_scan[i].rssi > best_rssi) {
                best = k;
                best_rssi = s_scan[i].rssi;
            }
        }
    }
    if (best >= 0) *out = s_saved[best];
    wifi_unlock();
    return best >= 0;
}

void net_wifi_setup(bool open)
{
    s_setup_req = open ? 1 : -1;
    if (s_ev) xEventGroupSetBits(s_ev, EV_REQ);
}

/* Captive portal DNS: every name is 192.168.4.1 for phones on the setup network. */
static void dns_task(void *arg)
{
    int s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons(53), .sin_addr.s_addr = htonl(INADDR_ANY)};
    if (s < 0 || bind(s, (struct sockaddr *)&a, sizeof(a)) < 0) {
        ESP_LOGE(TAG, "dns: bind failed");
        if (s >= 0) close(s);
        vTaskDelete(NULL);
    }
    uint8_t b[512];
    for (;;) {
        struct sockaddr_in from;
        socklen_t fl = sizeof(from);
        int n = recvfrom(s, b, sizeof(b), 0, (struct sockaddr *)&from, &fl);
        if (n < 17 || !s_state.ap_mode) continue;
        if ((ntohl(from.sin_addr.s_addr) & 0xFFFFFF00) != 0xC0A80400) continue; /* 192.168.4.x only */
        if (b[2] & 0x80) continue;                                           /* not a query */
        int p = 12;
        while (p < n && b[p]) p += b[p] + 1;
        p += 5; /* zero length, qtype, qclass */
        if (p > n) continue;
        bool a_rec = b[p - 4] == 0 && b[p - 3] == 1;
        b[2] = 0x81;
        b[3] = 0x80;
        b[4] = 0, b[5] = 1;           /* one question */
        b[6] = 0, b[7] = a_rec;       /* answer only for A */
        b[8] = b[9] = b[10] = b[11] = 0;
        n = p;
        if (a_rec) {
            static const uint8_t ans[] = {0xC0, 0x0C, 0, 1, 0, 1, 0, 0, 0, 30, 0, 4, 192, 168, 4, 1};
            memcpy(b + n, ans, sizeof(ans));
            n += sizeof(ans);
        }
        sendto(s, b, n, 0, (struct sockaddr *)&from, fl);
    }
}

/* Radio off with the screen dark on battery (energy.c). */
static volatile int s_radio_want = 1;
static volatile bool s_radio_off;

void net_radio(bool on)
{
    if (s_radio_want == on) return;
    s_radio_want = on;
    if (s_ev) xEventGroupSetBits(s_ev, EV_REQ);
}

bool net_radio_off(void)
{
    return s_radio_off;
}

static void net_task(void *arg)
{
    saved_load();
    bool confirmed = false;
    int fails = 0;
    for (;;) {
        int64_t now = esp_timer_get_time();
        if (!s_radio_want && !s_radio_off && !s_state.ap_mode) {
            report_line("wifi: radio off (screen dark on battery)");
            esp_wifi_disconnect();
            vTaskDelay(pdMS_TO_TICKS(100));
            esp_wifi_stop();
            s_radio_off = true;
            s_state.connected = false;
            xEventGroupClearBits(s_ev, EV_GOT_IP);
        }
        if (s_radio_want && s_radio_off) {
            esp_wifi_start();
            esp_wifi_set_max_tx_power(68);
            s_radio_off = false;
            fails = 0;
            /* straight to the last network: no scan, back in ~1-2 s */
            wifi_cred_t last;
            bool have_last = false;
            wifi_lock();
            if (s_saved_n) last = s_saved[0], have_last = true;
            wifi_unlock();
            if (have_last && wifi_attempt(&last, 6000)) set_msg("conectado a %s", last.ssid);
            memset(&last, 0, sizeof(last));
        }
        if (s_radio_off) {
            xEventGroupWaitBits(s_ev, EV_REQ, true, false, portMAX_DELAY);
            continue;
        }
        if (s_setup_req > 0) {
            s_setup_req = 0;
            start_ap(true);
        } else if (s_setup_req < 0) {
            s_setup_req = 0;
            if (s_state.connected || !s_saved_n) stop_ap();
            else s_ap_manual = s_state.ap_manual = false; /* still no network: the AP stays */
        }

        /* A network chosen on the setup page. */
        wifi_cred_t c;
        bool have = false;
        wifi_lock();
        if (s_try_pending) {
            c = s_try;
            memset(&s_try, 0, sizeof(s_try));
            s_try_pending = false;
            have = true;
        }
        wifi_unlock();
        if (have) {
            set_msg("conectando a %s…", c.ssid);
            if (wifi_attempt(&c, 15000)) {
                wifi_lock();
                saved_put_front(&c);
                wifi_unlock();
                set_msg("conectado a %s", c.ssid);
                s_state.join_gen++;
                if (s_state.ap_mode) s_ap_stop_at = now + 8000000; /* time for the ✓ on the screen */
                fails = 0;
            }
            memset(&c, 0, sizeof(c));
        }

        if (!s_state.connected) {
            /* Someone on the setup network: do not disturb it with scans. */
            if (!ap_clients()) {
                if (pick_best(&c)) {
                    set_msg("conectando a %s…", c.ssid);
                    if (wifi_attempt(&c, 15000)) {
                        wifi_lock();
                        saved_put_front(&c); /* most recently used first */
                        wifi_unlock();
                        s_state.wifi_msg[0] = 0;
                        fails = 0;
                    } else {
                        fails++;
                    }
                    memset(&c, 0, sizeof(c));
                } else {
                    fails++;
                    if (s_saved_n) set_msg("nenhuma rede salva por perto", NULL);
                }
            }
            if (!s_state.connected && !s_state.ap_mode && (!s_saved_n || fails >= 2)) start_ap(false);
        }

        if (s_state.ap_mode) {
            s_state.ap_clients = ap_clients();
            if (s_state.connected && !s_ap_manual && !s_ap_stop_at) s_ap_stop_at = now + 8000000;
            if (s_ap_manual && now > s_ap_manual_until && !s_state.ap_clients) stop_ap();
            if (s_ap_stop_at && now > s_ap_stop_at) stop_ap();
        }
        if (!confirmed && (s_state.connected || s_state.ap_mode)) {
            confirmed = true;
            ota_confirm_if_healthy();
            vTaskPrioritySet(NULL, 1);
        }
        wifi_ap_record_t ap;
        if (s_state.connected && esp_wifi_sta_get_ap_info(&ap) == ESP_OK) s_state.rssi = ap.rssi;
        int wait = s_state.connected ? 5000 : s_state.ap_mode ? 15000 : 2000;
        if (s_state.ap_mode && s_state.connected) wait = 1000; /* the AP closes on time */
        xEventGroupWaitBits(s_ev, EV_DISC | EV_REQ, true, false, pdMS_TO_TICKS(wait));
    }
}

void net_start(void)
{
    s_ev = xEventGroupCreate();
    s_wifi_mtx = xSemaphoreCreateMutex();
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();
    esp_netif_create_default_wifi_ap();
    wifi_init_config_t wc = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&wc));
    esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_event, NULL, NULL);
    esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_event, NULL, NULL);
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_ps(WIFI_PS_MIN_MODEM));
    ESP_ERROR_CHECK(esp_wifi_start());
    /* 17 dBm instead of 20: a desk device near its access point; lower peaks */
    esp_wifi_set_max_tx_power(68);

    /* Clock for the status bar: Brazil (UTC-3, no DST). */
    setenv("TZ", "<-03>3", 1);
    tzset();
    esp_sntp_config_t sntp = ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
    sntp.start = false;
    esp_netif_sntp_init(&sntp);

    if (mdns_init() == ESP_OK) {
        mdns_hostname_set("dialos");
        mdns_instance_name_set("DialOS");
        mdns_service_add("DialOS", "_http", "_tcp", 80, NULL, 0);
    }
    http_start();
    xTaskCreate(net_task, "net", 4096, NULL, 5, NULL);
}

/* ------------------------------------------------------------ Wi-Fi scan */

void wifi_scan_run(void)
{
    wifi_scan_config_t sc = {.show_hidden = false, .scan_type = WIFI_SCAN_TYPE_ACTIVE,
                             .scan_time.active = {.min = 80, .max = 150}};
    if (esp_wifi_scan_start(&sc, true) != ESP_OK) {
        s_scan_n = 0;
        return;
    }
    s_scan_n = sizeof(s_scan) / sizeof(s_scan[0]);
    esp_wifi_scan_get_ap_records(&s_scan_n, s_scan);
}

/* ------------------------------------------------------------ rollback guard */

void ota_confirm_if_healthy(void)
{
    const esp_partition_t *run = esp_ota_get_running_partition();
    esp_ota_img_states_t st;
    if (esp_ota_get_state_partition(run, &st) != ESP_OK || st != ESP_OTA_IMG_PENDING_VERIFY) {
        return;
    }
    /* Health check of a freshly installed image: the UI drew its first frame and
     * the device is reachable for the next update. Only then keep it. */
    for (int i = 0; i < 50 && !dial_ui_frame_ok(); i++) vTaskDelay(pdMS_TO_TICKS(100));
    bool ok = dial_ui_frame_ok() && s_state.http_up && (s_state.connected || s_state.ap_mode);
    if (ok) {
        esp_ota_mark_app_valid_cancel_rollback();
        s_state.just_updated = true;
        report_line("ota: new firmware confirmed after self-test");
    } else {
        ESP_LOGE(TAG, "ota: health check failed, rolling back");
        esp_ota_mark_app_invalid_rollback_and_reboot();
    }
}

/* Survey: every network per channel (passive: the Dial does not transmit
 * while it measures). Counts and best RSSI for channels 1..14. */
int wifi_scan_channels(int cnt[15], int best[15])
{
    for (int i = 0; i < 15; i++) {
        cnt[i] = 0;
        best[i] = -127;
    }
    wifi_scan_config_t sc = {.show_hidden = true, .scan_type = WIFI_SCAN_TYPE_PASSIVE,
                             .scan_time.passive = 150};
    wifi_lock();
    int n = -1;
    if (esp_wifi_scan_start(&sc, true) == ESP_OK) {
        uint16_t k = 64;
        wifi_ap_record_t *r = heap_caps_malloc(k * sizeof(*r), MALLOC_CAP_SPIRAM);
        if (r && esp_wifi_scan_get_ap_records(&k, r) == ESP_OK) {
            n = k;
            for (int i = 0; i < k; i++) {
                int c = r[i].primary;
                if (c < 1 || c > 14) continue;
                cnt[c]++;
                if (r[i].rssi > best[c]) best[c] = r[i].rssi;
            }
        } else {
            esp_wifi_clear_ap_list();
        }
        free(r);
    }
    wifi_unlock();
    return n;
}
