/* Dial PIN (see pin.h). */
#include "pin.h"

#include <string.h>

#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "nvs.h"
#include "psa/crypto.h"

static const char *TAG = "pin";

#define MAX_FAILS 3
#define LOCK_US (5LL * 60 * 1000000)

static int64_t s_lock_until;
static int s_fails = -1; /* -1 = not loaded */

static bool valid_pin(const char *p)
{
    size_t n = p ? strlen(p) : 0;
    if (n < 4 || n > 6) return false;
    for (size_t i = 0; i < n; i++) {
        if (p[i] < '0' || p[i] > '9') return false;
    }
    return true;
}

static void digest(const uint8_t salt[16], const char *pin, uint8_t out[32])
{
    uint8_t buf[16 + 6];
    size_t n = strlen(pin);
    memcpy(buf, salt, 16);
    memcpy(buf + 16, pin, n);
    size_t ol = 0;
    psa_crypto_init(); /* idempotent */
    psa_hash_compute(PSA_ALG_SHA_256, buf, 16 + n, out, 32, &ol);
    memset(buf, 0, sizeof(buf));
}

static bool load(uint8_t salt[16], uint8_t hash[32], uint8_t *len)
{
    nvs_handle_t h;
    if (nvs_open("sec", NVS_READONLY, &h) != ESP_OK) return false;
    size_t sl = 16, hl = 32;
    bool ok = nvs_get_blob(h, "salt", salt, &sl) == ESP_OK && sl == 16 &&
              nvs_get_blob(h, "hash", hash, &hl) == ESP_OK && hl == 32 && nvs_get_u8(h, "plen", len) == ESP_OK;
    nvs_close(h);
    return ok;
}

static void save_fails(int f)
{
    s_fails = f;
    nvs_handle_t h;
    if (nvs_open("sec", NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_u8(h, "fails", (uint8_t)f);
    nvs_commit(h);
    nvs_close(h);
}

static void load_fails(void)
{
    if (s_fails >= 0) return;
    uint8_t f = 0;
    nvs_handle_t h;
    if (nvs_open("sec", NVS_READONLY, &h) == ESP_OK) {
        nvs_get_u8(h, "fails", &f);
        nvs_close(h);
    }
    s_fails = f;
    /* Rebooting does not reset the count: a lock in progress restarts. */
    if (s_fails >= MAX_FAILS) s_lock_until = esp_timer_get_time() + LOCK_US;
}

bool pin_is_set(void)
{
    return pin_length() > 0;
}

int pin_length(void)
{
    uint8_t salt[16], hash[32], len = 0;
    return load(salt, hash, &len) ? len : 0;
}

int pin_locked_seconds(void)
{
    load_fails();
    int64_t left = s_lock_until - esp_timer_get_time();
    return left > 0 ? (int)(left / 1000000) + 1 : 0;
}

pin_result_t pin_check(const char *pin)
{
    uint8_t salt[16], hash[32], got[32], len;
    if (!load(salt, hash, &len)) return PIN_NOT_SET;
    if (pin_locked_seconds()) return PIN_LOCKED;
    bool ok = valid_pin(pin);
    if (ok) {
        digest(salt, pin, got);
        uint8_t diff = 0;
        for (int i = 0; i < 32; i++) diff |= got[i] ^ hash[i];
        ok = diff == 0;
    }
    if (ok) {
        if (s_fails) save_fails(0);
        return PIN_OK;
    }
    save_fails(s_fails + 1);
    ESP_LOGW(TAG, "wrong PIN (%d in a row)", s_fails);
    if (s_fails >= MAX_FAILS) {
        s_lock_until = esp_timer_get_time() + LOCK_US;
        return PIN_LOCKED;
    }
    return PIN_WRONG;
}

pin_result_t pin_change(const char *old, const char *pin)
{
    if (!valid_pin(pin)) return PIN_WRONG;
    if (pin_is_set()) {
        pin_result_t r = pin_check(old ? old : "");
        if (r != PIN_OK) return r;
    }
    uint8_t salt[16], hash[32];
    esp_fill_random(salt, sizeof(salt));
    digest(salt, pin, hash);
    nvs_handle_t h;
    if (nvs_open("sec", NVS_READWRITE, &h) != ESP_OK) return PIN_WRONG;
    nvs_set_blob(h, "salt", salt, sizeof(salt));
    nvs_set_blob(h, "hash", hash, sizeof(hash));
    nvs_set_u8(h, "plen", (uint8_t)strlen(pin));
    nvs_set_u8(h, "fails", 0);
    esp_err_t e = nvs_commit(h);
    nvs_close(h);
    s_fails = 0;
    s_lock_until = 0;
    ESP_LOGI(TAG, "PIN changed");
    return e == ESP_OK ? PIN_OK : PIN_WRONG;
}
