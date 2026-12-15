/*
 * DialCore OTA over DialLink (level 3 of the DialOS OTA plan).
 *
 *   S3 -> BEGIN {size, sha256, version}  -> RESULT
 *   S3 -> DATA  {u32 offset, bytes...}   -> RESULT   (strictly in order)
 *   S3 -> END                            -> RESULT, then reboot
 *   S3 -> ABORT                          -> RESULT
 *
 * Frames are copied to a queue and flashed by a separate task, so the link's
 * receive task never blocks on flash erase. The new image boots "pending
 * verify": DialOS sends OTA_CONFIRM after the HELLO, and if no confirmation
 * arrives within 60 s the image rolls back by itself.
 */
#include <string.h>

#include "dialink_node.h"
#include "esp_app_format.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "psa/crypto.h"
#include "ota.h"
#include "espnow.h"

static const char *TAG = "ota";

typedef struct {
    dl_frame_t req; /* header copy (for the RESULT); payload in data */
    uint16_t type;
    uint16_t len;
    uint8_t data[DL_MAX_PAYLOAD];
} ota_msg_t;

static dl_node_t *s_node;
static QueueHandle_t s_q;
static esp_ota_handle_t s_h;
static const esp_partition_t *s_part;
static uint32_t s_size, s_got;
static uint8_t s_sha[32];
static psa_hash_operation_t s_ctx;
static bool s_active;

bool dc_ota_active(void)
{
    return s_active;
}

static void finish(const ota_msg_t *m, int16_t code, const char *msg)
{
    if (code) ESP_LOGW(TAG, "%s", msg ? msg : "error");
    dl_node_result(s_node, &m->req, code, msg);
}

static void abort_ota(void)
{
    if (s_active) {
        esp_ota_abort(s_h);
        psa_hash_abort(&s_ctx);
    }
    s_active = false;
}

static void handle(const ota_msg_t *m)
{
    switch (m->type) {
    case DL_OTA_BEGIN: {
        abort_ota();
        espnow_peer_lost(); /* ZProbe radio off: the whole CPU and UART for the image */
        dl_ota_begin_t b;
        if (m->len < sizeof(b)) return finish(m, -22, "short begin");
        memcpy(&b, m->data, sizeof(b));
        s_part = esp_ota_get_next_update_partition(NULL);
        if (!s_part || b.image_size == 0 || b.image_size > s_part->size) return finish(m, -27, "too big");
        if (esp_ota_begin(s_part, OTA_WITH_SEQUENTIAL_WRITES, &s_h) != ESP_OK) return finish(m, -5, "begin failed");
        s_size = b.image_size;
        s_got = 0;
        memcpy(s_sha, b.sha256, sizeof(s_sha));
        psa_crypto_init(); /* idempotent */
        s_ctx = psa_hash_operation_init();
        if (psa_hash_setup(&s_ctx, PSA_ALG_SHA_256) != PSA_SUCCESS) {
            esp_ota_abort(s_h);
            return finish(m, -5, "sha init failed");
        }
        s_active = true;
        ESP_LOGI(TAG, "begin %.16s, %u bytes -> %s", b.version, (unsigned)s_size, s_part->label);
        return finish(m, 0, s_part->label);
    }
    case DL_OTA_DATA: {
        if (!s_active) return finish(m, -9, "not started");
        if (m->len <= 4) return finish(m, -22, "empty");
        uint32_t off;
        memcpy(&off, m->data, 4);
        uint32_t n = m->len - 4;
        if (off + n <= s_got) return finish(m, 0, "dup"); /* retransmitted chunk */
        if (off != s_got || s_got + n > s_size) {
            abort_ota();
            return finish(m, -22, "bad offset");
        }
        if (esp_ota_write(s_h, m->data + 4, n) != ESP_OK) {
            abort_ota();
            return finish(m, -5, "write failed");
        }
        psa_hash_update(&s_ctx, m->data + 4, n);
        s_got += n;
        return finish(m, 0, NULL);
    }
    case DL_OTA_END: {
        if (!s_active || s_got != s_size) {
            abort_ota();
            return finish(m, -22, "incomplete");
        }
        uint8_t sha[32];
        size_t sl = 0;
        psa_hash_finish(&s_ctx, sha, sizeof(sha), &sl);
        s_active = false;
        if (memcmp(sha, s_sha, 32) != 0) {
            esp_ota_abort(s_h);
            return finish(m, -74, "sha256 mismatch");
        }
        if (esp_ota_end(s_h) != ESP_OK) return finish(m, -74, "image invalid");
        if (esp_ota_set_boot_partition(s_part) != ESP_OK) return finish(m, -5, "set boot failed");
        finish(m, 0, "rebooting");
        ESP_LOGI(TAG, "image ok, rebooting into %s", s_part->label);
        vTaskDelay(pdMS_TO_TICKS(300));
        esp_restart();
        return;
    }
    case DL_OTA_ABORT:
        abort_ota();
        return finish(m, 0, NULL);
    }
}

static void ota_task(void *arg)
{
    static ota_msg_t m;
    for (;;) {
        if (xQueueReceive(s_q, &m, portMAX_DELAY) == pdTRUE) handle(&m);
    }
}

bool dc_ota_frame(dl_node_t *node, const dl_frame_t *f)
{
    if (DL_SVC(f->hdr.type) != DL_SVC_OTA || f->hdr.type == DL_OTA_CONFIRM) return false;
    static ota_msg_t m; /* copied into the queue: one static staging buffer */
    m.req = *f;
    m.req.payload = NULL;
    m.req.len = 0;
    m.type = f->hdr.type;
    m.len = f->len > DL_MAX_PAYLOAD ? DL_MAX_PAYLOAD : f->len;
    memcpy(m.data, f->payload, m.len);
    if (xQueueSend(s_q, &m, pdMS_TO_TICKS(20)) != pdTRUE) dl_node_result(node, f, -16, "busy");
    return true;
}

static void rollback_guard(void *arg)
{
    vTaskDelay(pdMS_TO_TICKS(60000));
    const esp_partition_t *run = esp_ota_get_running_partition();
    esp_ota_img_states_t st;
    if (esp_ota_get_state_partition(run, &st) == ESP_OK && st == ESP_OTA_IMG_PENDING_VERIFY) {
        ESP_LOGE(TAG, "not confirmed by DialOS in 60 s, rolling back");
        esp_ota_mark_app_invalid_rollback_and_reboot();
    }
    vTaskDelete(NULL);
}

void dc_ota_init(dl_node_t *node)
{
    s_node = node;
    s_q = xQueueCreate(3, sizeof(ota_msg_t));
    xTaskCreate(ota_task, "ota", 4096, NULL, 7, NULL);
    const esp_partition_t *run = esp_ota_get_running_partition();
    esp_ota_img_states_t st;
    if (esp_ota_get_state_partition(run, &st) == ESP_OK && st == ESP_OTA_IMG_PENDING_VERIFY) {
        xTaskCreate(rollback_guard, "rb_guard", 2048, NULL, 3, NULL);
    }
}
