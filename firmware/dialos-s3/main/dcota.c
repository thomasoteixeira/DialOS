/*
 * DialCore OTA over DialLink.
 *
 *  1. The whole image is held in PSRAM (DialCore images are ~250 KB), so the
 *     download can fail without touching DialCore at all.
 *  2. Checked before sending: ESP image magic, chip = ESP32, project name
 *     starting with "dialcore", size fits a DialCore slot; SHA-256 computed.
 *  3. BEGIN {size, sha256, version} -> DATA {offset, 1020 bytes}... -> END.
 *     DialCore verifies the SHA-256 and the image, switches slot and reboots;
 *     its new image is confirmed when it says HELLO to DialOS again
 *     (link.c sends OTA_CONFIRM), otherwise it rolls back by itself.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "dcota.h"
#include "bus.h"
#include "dialink.h"
#include "dialink_msgs.h"
#include "esp_app_desc.h"
#include "esp_app_format.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "link.h"
#include "settings.h"
#include "psa/crypto.h"

static const char *TAG = "dcota";

#define DC_MAX_IMAGE (0x1C0000)
#define CHUNK (DL_MAX_PAYLOAD - 4)

static volatile ota_phase_t s_phase = OTA_IDLE;
static volatile int s_pct;
static char s_msg[64], s_ver[32];

typedef struct {
    char *url;
    uint8_t *img;
    size_t len;
    bool quiet; /* autosync: "DialCore cannot take OTA" is not shown as a failure */
} job_t;

static volatile bool s_needs_usb; /* DialCore answered "unsupported" (pre-OTA firmware) */
static volatile bool s_chained;   /* step 2 of an update that started with DialOS */

bool dcota_chained(void)
{
    return s_chained;
}

ota_phase_t dcota_phase(int *pct, const char **msg, const char **version)
{
    if (pct) *pct = s_pct;
    if (msg) *msg = s_msg;
    if (version) *version = s_ver;
    return s_phase;
}

static void set(ota_phase_t p, int pct, const char *msg)
{
    if (p != s_phase) bus_post(BUS_OTA, BUS_OTA_PHASE, &(bus_ota_t){.src = 2, .phase = (uint8_t)p}, sizeof(bus_ota_t));
    s_phase = p;
    s_pct = pct;
    if (msg) snprintf(s_msg, sizeof(s_msg), "%s", msg);
    if (p == OTA_FAILED) ESP_LOGE(TAG, "%s", s_msg);
}

static bool busy(void);

const char *dcota_status_line(void)
{
    static char line[64];
    link_state_t l;
    link_get_state(&l);
    if (busy()) snprintf(line, sizeof(line), "atualizando %d%%", s_pct < 0 ? 0 : s_pct);
    else if (!l.alive) snprintf(line, sizeof(line), "sem resposta");
    else if (s_needs_usb) snprintf(line, sizeof(line), "%s · gravar 1x por USB", l.peer);
    else snprintf(line, sizeof(line), "%s · ok", l.peer);
    return line;
}

static bool busy(void)
{
    return s_phase == OTA_RECEIVING || s_phase == OTA_VERIFYING || s_phase == OTA_REBOOTING;
}

bool dcota_busy(void)
{
    return busy();
}

static bool dialos_updating(void)
{
    ota_phase_t p = ota_phase(NULL, NULL);
    return p == OTA_RECEIVING || p == OTA_VERIFYING || p == OTA_REBOOTING;
}

/* One try. *again: worth another try (the connection broke, not a refusal). */
static uint8_t *download_once(const char *url, size_t *out_len, bool *again)
{
    *again = false;
    esp_http_client_config_t c = {.url = url, .crt_bundle_attach = esp_crt_bundle_attach,
                                  .timeout_ms = 15000, .buffer_size = 4096, .buffer_size_tx = 2048,
                                  .max_redirection_count = 5};
    esp_http_client_handle_t h = esp_http_client_init(&c);
    uint8_t *buf = NULL;
    if (!h) return NULL;
    /* GitHub answers with redirects: follow them until the file. */
    int64_t total = -1;
    esp_err_t oe = ESP_OK;
    int fails = 0;
    for (int i = 0; i < 8; i++) {
        oe = esp_http_client_open(h, 0);
        if (oe != ESP_OK) {
            /* TLS/DNS hiccup (often right after boot, with HA connecting too): retry */
            esp_http_client_close(h);
            if (++fails >= 3) break;
            vTaskDelay(pdMS_TO_TICKS(2000));
            continue;
        }
        total = esp_http_client_fetch_headers(h);
        if (total < 0 && total != -1) total = -1;
        int st = esp_http_client_get_status_code(h);
        if (st <= 0) { /* no answer (the connection dropped or timed out mid-redirect) */
            snprintf(s_msg, sizeof(s_msg), "GitHub não respondeu");
            *again = true;
            total = -2;
            break;
        }
        if (st >= 300 && st < 400) {
            esp_http_client_set_redirection(h);
            esp_http_client_close(h);
            total = -1;
            continue;
        }
        if (st != 200) {
            snprintf(s_msg, sizeof(s_msg), "HTTP %d", st);
            total = -2;
        }
        break;
    }
    if (total <= 0 || total > DC_MAX_IMAGE) {
        if (total == -1 && oe != ESP_OK)
            snprintf(s_msg, sizeof(s_msg), "download não iniciou (%s · RAM %u KB)", esp_err_to_name(oe),
                     (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) / 1024));
        else if (total == -1) snprintf(s_msg, sizeof(s_msg), "download sem resposta do GitHub");
        if (total == -1) *again = true;
        else if (total > DC_MAX_IMAGE || total == 0) snprintf(s_msg, sizeof(s_msg), "tamanho inválido");
        goto out;
    }
    buf = heap_caps_malloc(total, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!buf) {
        snprintf(s_msg, sizeof(s_msg), "sem memória");
        goto out;
    }
    int64_t got = 0;
    while (got < total) {
        int n = esp_http_client_read(h, (char *)buf + got, total - got);
        if (n <= 0) break;
        got += n;
        s_pct = (int)(got * 40 / total); /* download = first 40 % of the ring */
    }
    if (got != total) {
        snprintf(s_msg, sizeof(s_msg), "download interrompido");
        *again = true;
        free(buf);
        buf = NULL;
        goto out;
    }
    *out_len = (size_t)total;
out:
    esp_http_client_close(h);
    esp_http_client_cleanup(h);
    return buf;
}

/* GitHub's redirects (to its file CDN) sometimes drop the connection: each
 * try starts over with a fresh client, from the release URL. */
static uint8_t *download(const char *url, size_t *out_len)
{
    for (int t = 1; t <= 4; t++) {
        bool again;
        uint8_t *b = download_once(url, out_len, &again);
        if (b || !again) return b;
        ESP_LOGW(TAG, "download try %d: %s", t, s_msg);
        s_pct = 0;
        vTaskDelay(pdMS_TO_TICKS(1500 * t));
    }
    return NULL;
}

static const char *check_image(const uint8_t *img, size_t len)
{
    size_t head = sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t) + sizeof(esp_app_desc_t);
    if (len < head) return "arquivo pequeno demais";
    const esp_image_header_t *h = (const esp_image_header_t *)img;
    if (h->magic != ESP_IMAGE_HEADER_MAGIC) return "não é uma imagem ESP";
    if (h->chip_id != ESP_CHIP_ID_ESP32) return "não é para o ESP32 (DialCore)";
    const esp_app_desc_t *d = (const esp_app_desc_t *)(img + sizeof(esp_image_header_t) +
                                                       sizeof(esp_image_segment_header_t));
    if (d->magic_word != ESP_APP_DESC_MAGIC_WORD || strncmp(d->project_name, "dialcore", 8) != 0) {
        return "não é uma imagem DialCore";
    }
    if (len > DC_MAX_IMAGE) return "imagem grande demais";
    snprintf(s_ver, sizeof(s_ver), "%.31s", d->version);
    return NULL;
}

static void job_task(void *arg)
{
    job_t *j = arg;
    char rmsg[33];
    int r;
    int64_t t0 = esp_timer_get_time();
    if (dialos_updating()) { /* one update at a time; DialOS's reboots anyway */
        set(OTA_IDLE, -1, "");
        goto out;
    }
    if (!j->img) {
        set(OTA_RECEIVING, 0, "baixando");
        j->img = download(j->url, &j->len);
        if (!j->img) {
            set(OTA_FAILED, -1, NULL);
            goto out;
        }
    }
    const char *bad = check_image(j->img, j->len);
    if (bad) {
        set(OTA_FAILED, -1, bad);
        goto out;
    }
    if (strcmp(s_ver, link_peer_version()) == 0) {
        set(OTA_UPTODATE, -1, "já está na versão mais recente");
        goto out;
    }
    dl_ota_begin_t b = {.image_size = (uint32_t)j->len};
    size_t sl;
    psa_crypto_init(); /* idempotent */
    psa_hash_compute(PSA_ALG_SHA_256, j->img, j->len, b.sha256, sizeof(b.sha256), &sl);
    snprintf(b.version, sizeof(b.version), "%.15s", s_ver);
    ESP_LOGI(TAG, "DialCore %s, %u bytes", s_ver, (unsigned)j->len);

    set(OTA_RECEIVING, 40, "enviando ao DialCore");
    r = link_request(DL_OTA_BEGIN, &b, sizeof(b), 5000, rmsg, sizeof(rmsg));
    if (r == -38) {
        s_needs_usb = true;
        set(j->quiet ? OTA_IDLE : OTA_FAILED, -1, "este DialCore não aceita OTA: grave uma vez por USB");
        goto out;
    }
    if (r) {
        snprintf(s_msg, sizeof(s_msg), "DialCore recusou (%d %s)", r, rmsg);
        set(OTA_FAILED, -1, NULL);
        goto out;
    }
    static uint8_t frame[DL_MAX_PAYLOAD];
    for (size_t off = 0; off < j->len;) {
        size_t n = j->len - off < CHUNK ? j->len - off : CHUNK;
        uint32_t o = (uint32_t)off;
        memcpy(frame, &o, 4);
        memcpy(frame + 4, j->img + off, n);
        int tries = 0;
        do { /* -110 lost frame, -16 DialCore's queue full: both pass */
            r = link_request(DL_OTA_DATA, frame, n + 4, 3000, rmsg, sizeof(rmsg));
            if (r == -16) vTaskDelay(pdMS_TO_TICKS(50));
        } while ((r == -110 || r == -16) && ++tries < 5);
        if (r) {
            snprintf(s_msg, sizeof(s_msg), "envio falhou em %u KB (%d %s)", (unsigned)(off >> 10), r, rmsg);
            set(OTA_FAILED, -1, NULL);
            link_request(DL_OTA_ABORT, NULL, 0, 1000, NULL, 0);
            goto out;
        }
        off += n;
        s_pct = 40 + (int)((uint64_t)off * 58 / j->len);
    }
    set(OTA_VERIFYING, 98, "DialCore verificando");
    r = link_request(DL_OTA_END, NULL, 0, 10000, rmsg, sizeof(rmsg));
    if (r) {
        snprintf(s_msg, sizeof(s_msg), "DialCore rejeitou a imagem (%s)", rmsg);
        set(OTA_FAILED, -1, NULL);
        goto out;
    }
    ESP_LOGI(TAG, "sent in %.1f s, DialCore rebooting", (esp_timer_get_time() - t0) / 1e6);
    set(OTA_REBOOTING, 100, "DialCore reiniciando");
    /* Done when DialCore says HELLO with the new version (or 20 s pass). */
    for (int i = 0; i < 200; i++) {
        vTaskDelay(pdMS_TO_TICKS(100));
        if (i > 10 && strcmp(link_peer_version(), s_ver) == 0) break;
    }
    if (strcmp(link_peer_version(), s_ver) == 0) {
        set(OTA_IDLE, -1, "");
    } else {
        set(OTA_FAILED, -1, "DialCore não voltou com a versão nova");
    }
out:
    free(j->img);
    free(j->url);
    free(j);
    vTaskDelete(NULL);
}

static esp_err_t start(job_t *j)
{
    if (busy()) {
        free(j->img);
        free(j->url);
        free(j);
        return ESP_ERR_INVALID_STATE;
    }
    s_ver[0] = 0;
    set(OTA_RECEIVING, 0, "preparando");
    if (xTaskCreate(job_task, "dcota", 8192, j, 5, NULL) != pdPASS) {
        set(OTA_FAILED, -1, "sem memória");
        free(j->img);
        free(j->url);
        free(j);
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

esp_err_t dcota_start_url(const char *url)
{
    job_t *j = calloc(1, sizeof(*j));
    if (!j) return ESP_ERR_NO_MEM;
    j->url = strdup(url ? url : DCOTA_DEFAULT_URL);
    return start(j);
}

static job_t *sync_job(const char *mine)
{
    job_t *j = calloc(1, sizeof(*j));
    if (!j) return NULL;
    char url[160];
    snprintf(url, sizeof(url),
             "https://github.com/thomasoteixeira/dialos/releases/download/v%s/dialcore-diag.bin", mine);
    j->url = strdup(url);
    return j;
}

/* Step 2 of an update: DialOS just rebooted into the new version. The
 * overlay stays up from the first frame ("concluindo") until DialCore is on
 * the same version, so the two updates read as one. */
static void chained(const char *mine)
{
    s_chained = true;
    for (int i = 0; i < 180; i++) { /* up to 90 s for Wi-Fi and DialCore */
        net_state_t n;
        net_get_state(&n);
        if (n.connected && link_alive() && link_peer_version()[0]) break;
        char m[64]; /* what is missing, and the seconds left: never a frozen line */
        snprintf(m, sizeof(m), "esperando %s · %d s", !n.connected ? "o Wi-Fi" : "o DialCore", 90 - i / 2);
        set(OTA_RECEIVING, 0, m);
        vTaskDelay(pdMS_TO_TICKS(500));
    }
    net_state_t n;
    net_get_state(&n);
    if (!n.connected || !link_alive()) {
        set(OTA_FAILED, -1, !n.connected ? "sem Wi-Fi para atualizar o DialCore" : "DialCore não respondeu");
    } else if (strcmp(link_peer_version(), mine) == 0) {
        snprintf(s_ver, sizeof(s_ver), "%.31s", mine);
        set(OTA_UPTODATE, -1, "Dial atualizado");
    } else {
        job_t *j = sync_job(mine); /* the download itself retries the connection */
        /* start() refuses while busy(), and the wait above kept the phase at
           RECEIVING: hand the phase over (start sets it again at once). */
        s_phase = OTA_IDLE;
        esp_err_t se = j ? start(j) : ESP_ERR_NO_MEM;
        if (se != ESP_OK) set(OTA_FAILED, -1, "não iniciou a atualização do DialCore");
        if (se == ESP_OK) {
            vTaskDelay(pdMS_TO_TICKS(100));
            /* every step of the job has its own timeout; 10 min is the net under them */
            for (int i = 0; i < 2000 && busy(); i++) vTaskDelay(pdMS_TO_TICKS(300));
            if (busy()) set(OTA_FAILED, -1, "DialCore demorou demais");
        }
        if (s_phase == OTA_IDLE) {
            snprintf(s_ver, sizeof(s_ver), "%.31s", mine);
            set(OTA_UPTODATE, -1, "Dial atualizado");
        }
    }
    settings_set_u8("upd2", 0);
    vTaskDelay(pdMS_TO_TICKS(7000)); /* the overlay shows the end, then goes */
    s_chained = false;
}

static void now_task(void *arg)
{
    chained(esp_app_get_description()->version);
    vTaskDelete(NULL);
}

void dcota_sync_now(void)
{
    const char *mine = esp_app_get_description()->version;
    if (busy() || s_chained || s_needs_usb || strchr(mine, '-') || dialos_updating()) return;
    if (!link_alive() || strcmp(link_peer_version(), mine) == 0) return;
    s_chained = true; /* before the task runs: the overlay must not see a gap */
    xTaskCreate(now_task, "dcnow", 4096, NULL, 4, NULL);
}

static void autosync_task(void *arg)
{
    const char *mine = esp_app_get_description()->version;
    int tries = 0;
    if (settings_get_u8("upd2", 0)) {
        if (!strchr(mine, '-')) chained(mine);
        else settings_set_u8("upd2", 0);
    }
    /* Afterwards keep watching (DialCore may be reflashed by USB). Local
       builds ("-dev") have no release to follow. */
    while (!strchr(mine, '-') && tries < 5 && !s_needs_usb) {
        vTaskDelay(pdMS_TO_TICKS(tries ? 60000 * tries : 20000));
        net_state_t n;
        net_get_state(&n);
        const char *peer = link_peer_version();
        if (!n.connected || !link_alive() || !peer[0] || busy() || s_chained || dialos_updating()) continue;
        if (strcmp(peer, mine) == 0) {
            tries = 0;
            vTaskDelay(pdMS_TO_TICKS(60000));
            continue;
        }
        ESP_LOGI(TAG, "DialCore %s, DialOS %s: syncing", peer, mine);
        job_t *j = sync_job(mine);
        if (!j) continue;
        j->quiet = true;
        tries++;
        if (start(j) == ESP_OK) {
            while (busy()) vTaskDelay(pdMS_TO_TICKS(500));
        }
    }
    vTaskDelete(NULL);
}

void dcota_autosync_start(void)
{
    xTaskCreate(autosync_task, "dcsync", 4096, NULL, 3, NULL);
}

esp_err_t dcota_start_buffer(uint8_t *img, size_t len)
{
    job_t *j = calloc(1, sizeof(*j));
    if (!j) {
        free(img);
        return ESP_ERR_NO_MEM;
    }
    j->img = img;
    j->len = len;
    return start(j);
}
