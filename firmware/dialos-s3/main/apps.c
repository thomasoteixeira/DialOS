/* Declarative app packages: storage, validation, GitHub sync (see apps.h). */
#include "apps.h"
#include "energy.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_littlefs.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "ha.h"
#include "net.h"
#include "psa/crypto.h"
#include "rt.h"

static const char *TAG = "apps";

#define APP_MAX_BYTES (64 * 1024)
#define DIR_GH "/sys/apps/gh"
#define DIR_UP "/sys/apps/up"

static dpk_t *s_apps[APPS_MAX];
static int s_n;
static volatile uint32_t s_gen;
static bool s_mounted;
static char s_sync_msg[64] = "";
static volatile bool s_syncing;

/* ------------------------------------------------------------ validation */

static bool valid_id(const char *s)
{
    size_t n = s ? strlen(s) : 0;
    if (n < 1 || n > 31) return false;
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-')) return false;
    }
    return true;
}

static const char *str(const cJSON *o, const char *k)
{
    const cJSON *v = cJSON_GetObjectItem(o, k);
    return cJSON_IsString(v) ? v->valuestring : NULL;
}

static int house_of(const char *account)
{
    if (!account) return -1;
    if (!strcmp(account, "ha-araruama")) return 0;
    if (!strcmp(account, "ha-sp") || !strcmp(account, "ha-sao-paulo")) return 1;
    return -1;
}

static uint32_t parse_color(const char *s, uint32_t dflt)
{
    if (!s || s[0] != '#' || strlen(s) != 7) return dflt;
    return (uint32_t)strtoul(s + 1, NULL, 16);
}

/* Checks the package; on success fills `p` (root not set). */
static bool validate(const cJSON *r, dpk_t *p, char *err, size_t el)
{
#define FAIL(...) do { snprintf(err, el, __VA_ARGS__); return false; } while (0)
    if (!cJSON_IsObject(r)) FAIL("não é um objeto JSON");
    const char *schema = str(r, "schema");
    if (!schema || strcmp(schema, "dialos.app/0")) FAIL("schema deve ser \"dialos.app/0\"");
    const char *id = str(r, "id");
    if (!valid_id(id)) FAIL("id inválido (a-z, 0-9, -; até 31)");
    const char *name = str(r, "name");
    if (!name || !*name) FAIL("%s: falta name", id);
    const char *engine = str(r, "engine");
    if (!engine || strcmp(engine, "ha")) FAIL("%s: engine \"%s\" não suportado (v0: ha)", id, engine ? engine : "");
    int house = house_of(str(r, "account"));
    if (house < 0) FAIL("%s: account deve ser ha-araruama ou ha-sp", id);
    const cJSON *perm = cJSON_GetObjectItem(r, "permissions");
    if (!cJSON_IsArray(perm)) FAIL("%s: falta permissions", id);
    const cJSON *screens = cJSON_GetObjectItem(r, "screens");
    if (!cJSON_IsObject(screens) || !screens->child) FAIL("%s: falta screens", id);
    const char *entry = str(r, "entry");
    if (!entry || !cJSON_GetObjectItem(screens, entry)) FAIL("%s: entry não aponta para uma tela", id);
    const cJSON *sc;
    cJSON_ArrayForEach(sc, screens)
    {
        const char *layout = str(sc, "layout");
        if (layout && strcmp(layout, "list")) FAIL("%s/%s: layout \"%s\" ainda não suportado (v0: list)", id, sc->string, layout);
        const cJSON *items = cJSON_GetObjectItem(sc, "items");
        if (!cJSON_IsArray(items)) FAIL("%s/%s: falta items", id, sc->string);
        if (cJSON_GetArraySize(items) > RT_MAX_ITEMS) FAIL("%s/%s: no máximo %d itens", id, sc->string, RT_MAX_ITEMS);
        const cJSON *it;
        cJSON_ArrayForEach(it, items)
        {
            const char *t = str(it, "type");
            if (!t || !rt_widget_known(t)) FAIL("%s/%s: widget \"%s\" desconhecido", id, sc->string, t ? t : "");
            const cJSON *tap = cJSON_GetObjectItem(it, "on_tap");
            const char *go = tap ? str(tap, "goto") : NULL;
            if (go && !cJSON_GetObjectItem(screens, go)) FAIL("%s/%s: goto \"%s\" não existe", id, sc->string, go);
        }
    }
    memset(p, 0, sizeof(*p));
    snprintf(p->id, sizeof(p->id), "%s", id);
    snprintf(p->name, sizeof(p->name), "%s", name);
    snprintf(p->subtitle, sizeof(p->subtitle), "%s", str(r, "subtitle") ? str(r, "subtitle") : "app");
    snprintf(p->version, sizeof(p->version), "%s", str(r, "version") ? str(r, "version") : "0");
    p->house = house;
    p->app.name = p->name;
    p->app.subtitle = p->subtitle;
    p->app.icon = rt_icon_big(str(r, "icon"));
    p->app.color = parse_color(str(r, "accent"), 0x6366F1);
    return true;
#undef FAIL
}

bool apps_allowed(const dpk_t *p, const char *what, const char *entity_id)
{
    const cJSON *perm = cJSON_GetObjectItem(p->root, "permissions");
    size_t wl = strlen(what);
    const cJSON *it;
    cJSON_ArrayForEach(it, perm)
    {
        if (!cJSON_IsString(it)) continue;
        const char *s = it->valuestring;
        if (strncmp(s, what, wl) || s[wl] != ':') continue;
        const char *pat = s + wl + 1;
        size_t pl = strlen(pat);
        if (pl && pat[pl - 1] == '*') {
            if (!strncmp(entity_id, pat, pl - 1)) return true;
        } else if (!strcmp(entity_id, pat)) {
            return true;
        }
    }
    return false;
}

/* ------------------------------------------------------------ list */

static void push_extras(void)
{
    /* Every entity the packages show or act on gets subscribed by its house. */
    for (int h = 0; h < HA_HOUSES; h++) {
        static char buf[HA_MAX_EXTRA][64];
        const char *ids[HA_MAX_EXTRA];
        int n = 0;
        for (int i = 0; i < s_n; i++) {
            if (s_apps[i]->house == h) n += rt_collect_entities(s_apps[i], buf + n, HA_MAX_EXTRA - n);
        }
        for (int i = 0; i < n; i++) ids[i] = buf[i];
        ha_set_extra(h, ids, n);
    }
}

static int find(const char *id)
{
    for (int i = 0; i < s_n; i++) {
        if (!strcmp(s_apps[i]->id, id)) return i;
    }
    return -1;
}

static void unload(int i)
{
    dpk_t *p = s_apps[i];
    if (ui_shell_app() == &p->app) ui_shell_close();
    cJSON_Delete(p->root);
    free(p);
    memmove(&s_apps[i], &s_apps[i + 1], (s_n - i - 1) * sizeof(s_apps[0]));
    s_n--;
}

/* Parse + validate + put in the list (replacing the same id). Caller holds the UI lock. */
static esp_err_t load_mem(const char *json, size_t len, bool uploaded, char *err, size_t el)
{
    cJSON *r = cJSON_ParseWithLength(json, len);
    if (!r) {
        snprintf(err, el, "JSON inválido perto do byte %d", (int)(cJSON_GetErrorPtr() ? cJSON_GetErrorPtr() - json : 0));
        return ESP_ERR_INVALID_ARG;
    }
    dpk_t *p = heap_caps_malloc(sizeof(dpk_t), MALLOC_CAP_SPIRAM);
    if (!p) {
        cJSON_Delete(r);
        snprintf(err, el, "sem memória");
        return ESP_ERR_NO_MEM;
    }
    if (!validate(r, p, err, el)) {
        cJSON_Delete(r);
        free(p);
        return ESP_ERR_INVALID_ARG;
    }
    p->root = r;
    p->uploaded = uploaded;
    rt_bind_app(p);
    int i = find(p->id);
    if (i >= 0) {
        if (s_apps[i]->uploaded && !uploaded) { /* a local upload wins over GitHub */
            cJSON_Delete(r);
            free(p);
            return ESP_OK;
        }
        unload(i);
    }
    if (s_n >= APPS_MAX) {
        cJSON_Delete(r);
        free(p);
        snprintf(err, el, "limite de %d apps", APPS_MAX);
        return ESP_ERR_NO_MEM;
    }
    s_apps[s_n++] = p;
    s_gen++;
    return ESP_OK;
}

static char *read_file(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *b = NULL;
    if (n > 0 && n <= APP_MAX_BYTES && (b = heap_caps_malloc(n + 1, MALLOC_CAP_SPIRAM))) {
        if (fread(b, 1, n, f) != (size_t)n) {
            free(b);
            b = NULL;
        } else {
            b[n] = 0;
            *len = n;
        }
    }
    fclose(f);
    return b;
}

static void load_dir(const char *dir, bool uploaded)
{
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d))) {
        size_t l = strlen(e->d_name);
        if (l < 6 || strcmp(e->d_name + l - 5, ".json")) continue;
        char path[300], err[96];
        snprintf(path, sizeof(path), "%s/%s", dir, e->d_name);
        size_t n = 0;
        char *b = read_file(path, &n);
        if (!b) continue;
        if (load_mem(b, n, uploaded, err, sizeof(err)) != ESP_OK) ESP_LOGW(TAG, "%s: %s", path, err);
        free(b);
    }
    closedir(d);
}

/* Once per boot, a little after Wi-Fi comes up: pick up what the release brought. */
static void boot_sync_task(void *arg)
{
    for (;;) {
        net_state_t n;
        net_get_state(&n);
        if (n.connected) break;
        vTaskDelay(pdMS_TO_TICKS(2000));
    }
    vTaskDelay(pdMS_TO_TICKS(15000));
    apps_sync_start();
    vTaskDelete(NULL);
}

void apps_init(void)
{
    esp_vfs_littlefs_conf_t c = {.base_path = "/sys", .partition_label = "sysfs", .format_if_mount_failed = true};
    esp_err_t e = esp_vfs_littlefs_register(&c);
    s_mounted = e == ESP_OK;
    if (!s_mounted) {
        ESP_LOGW(TAG, "sysfs mount failed: %s (apps stay in RAM until reboot)", esp_err_to_name(e));
    } else {
        mkdir("/sys/apps", 0775);
        mkdir(DIR_GH, 0775);
        mkdir(DIR_UP, 0775);
        dial_ui_lock();
        load_dir(DIR_GH, false);
        load_dir(DIR_UP, true);
        push_extras();
        dial_ui_unlock();
        ESP_LOGI(TAG, "%d app(s) installed", s_n);
    }
    xTaskCreate(boot_sync_task, "apps_boot", 3072, NULL, 2, NULL);
}

int apps_count(void)
{
    return s_n;
}

const dpk_t *apps_get(int i)
{
    return i >= 0 && i < s_n ? s_apps[i] : NULL;
}

uint32_t apps_generation(void)
{
    return s_gen;
}

static esp_err_t write_file(const char *path, const char *data, size_t len)
{
    if (!s_mounted) return ESP_ERR_INVALID_STATE;
    char tmp[320];
    snprintf(tmp, sizeof(tmp), "%.300s.tmp", path);
    FILE *f = fopen(tmp, "wb");
    if (!f) return ESP_FAIL;
    bool ok = fwrite(data, 1, len, f) == len;
    ok = fclose(f) == 0 && ok;
    if (!ok) {
        remove(tmp);
        return ESP_FAIL;
    }
    /* LittleFS renames over the old file atomically: a power cut leaves the
     * old version or the new one, never none */
    return rename(tmp, path) == 0 ? ESP_OK : ESP_FAIL;
}

esp_err_t apps_install(const char *json, size_t len, bool uploaded, char *err, size_t el)
{
    if (len > APP_MAX_BYTES) {
        snprintf(err, el, "maior que %d KB", APP_MAX_BYTES / 1024);
        return ESP_ERR_INVALID_SIZE;
    }
    /* 1. validate only, nothing active yet */
    char id[32] = "";
    {
        cJSON *r = cJSON_ParseWithLength(json, len);
        if (!r) {
            snprintf(err, el, "JSON inválido perto do byte %d", (int)(cJSON_GetErrorPtr() ? cJSON_GetErrorPtr() - json : 0));
            return ESP_ERR_INVALID_ARG;
        }
        dpk_t *p = heap_caps_malloc(sizeof(dpk_t), MALLOC_CAP_SPIRAM);
        bool ok = p && validate(r, p, err, el);
        if (ok) snprintf(id, sizeof(id), "%s", p->id);
        if (!p) snprintf(err, el, "sem memória");
        free(p);
        cJSON_Delete(r);
        if (!ok) return p ? ESP_ERR_INVALID_ARG : ESP_ERR_NO_MEM;
    }
    /* 2. stored on flash: only then does it replace the running version */
    char path[300];
    snprintf(path, sizeof(path), "%s/%s.json", uploaded ? DIR_UP : DIR_GH, id);
    energy_hold(ENERGY_HOLD_APPS, true);
    esp_err_t w = write_file(path, json, len);
    if (!s_syncing) energy_hold(ENERGY_HOLD_APPS, false);
    if (w != ESP_OK) {
        snprintf(err, el, w == ESP_ERR_INVALID_STATE ? "armazenamento indisponível: não instalado"
                                                     : "não foi gravado na flash: não instalado");
        return ESP_FAIL;
    }
    /* 3. active */
    dial_ui_lock();
    esp_err_t e = load_mem(json, len, uploaded, err, el);
    if (e == ESP_OK) push_extras();
    dial_ui_unlock();
    if (e == ESP_OK) ESP_LOGI(TAG, "installed %s (%s)", id, uploaded ? "upload" : "GitHub");
    return e;
}

esp_err_t apps_remove(const char *id)
{
    if (!valid_id(id)) return ESP_ERR_INVALID_ARG;
    dial_ui_lock();
    int i = find(id);
    bool up = i >= 0 && s_apps[i]->uploaded;
    if (i >= 0) {
        unload(i);
        s_gen++;
        push_extras();
    }
    dial_ui_unlock();
    char path[300];
    snprintf(path, sizeof(path), "%s/%s.json", up ? DIR_UP : DIR_GH, id);
    remove(path);
    if (up) { /* the GitHub copy, if any, comes back */
        snprintf(path, sizeof(path), "%s/%s.json", DIR_GH, id);
        size_t n;
        char *b = read_file(path, &n), err[96];
        if (b) {
            dial_ui_lock();
            if (load_mem(b, n, false, err, sizeof(err)) == ESP_OK) push_extras();
            dial_ui_unlock();
            free(b);
        }
    }
    return i >= 0 ? ESP_OK : ESP_ERR_NOT_FOUND;
}

/* ------------------------------------------------------------ GitHub sync */

static char *download(const char *url, size_t max, size_t *out_len)
{
    esp_http_client_config_t c = {.url = url, .crt_bundle_attach = esp_crt_bundle_attach, .timeout_ms = 15000,
                                  .buffer_size = 4096, .buffer_size_tx = 2048, .max_redirection_count = 5};
    esp_http_client_handle_t h = esp_http_client_init(&c);
    if (!h) return NULL;
    char *buf = NULL;
    int64_t total = -1;
    for (int i = 0; i < 6; i++) {
        if (esp_http_client_open(h, 0) != ESP_OK) break;
        total = esp_http_client_fetch_headers(h);
        int st = esp_http_client_get_status_code(h);
        if (st >= 300 && st < 400) {
            esp_http_client_set_redirection(h);
            esp_http_client_close(h);
            total = -1;
            continue;
        }
        if (st != 200) {
            snprintf(s_sync_msg, sizeof(s_sync_msg), st == 404 ? "a release não tem apps" : "HTTP %d", st);
            total = -2;
        }
        break;
    }
    if (total > 0 && (size_t)total <= max && (buf = heap_caps_malloc(total + 1, MALLOC_CAP_SPIRAM))) {
        int64_t got = 0;
        while (got < total) {
            int n = esp_http_client_read(h, buf + got, total - got);
            if (n <= 0) break;
            got += n;
        }
        if (got == total) {
            buf[total] = 0;
            *out_len = total;
        } else {
            free(buf);
            buf = NULL;
        }
    }
    esp_http_client_close(h);
    esp_http_client_cleanup(h);
    return buf;
}

static void hex(const uint8_t *d, size_t n, char *out)
{
    for (size_t i = 0; i < n; i++) sprintf(out + 2 * i, "%02x", d[i]);
}

static void sync_task(void *arg)
{
    energy_hold(ENERGY_HOLD_APPS, true); /* no hibernation in the middle of a sync */
    /* Base URL of the release assets, from the firmware OTA URL. */
    char base[160];
    snprintf(base, sizeof(base), "%s", CONFIG_DIALOS_OTA_DEFAULT_URL);
    char *slash = strrchr(base, '/');
    if (slash) slash[1] = 0;
    char url[200];
    snprintf(url, sizeof(url), "%sapps-index.json", base);
    snprintf(s_sync_msg, sizeof(s_sync_msg), "procurando apps…");
    size_t n = 0;
    char *idx = download(url, 16 * 1024, &n);
    cJSON *r = idx ? cJSON_ParseWithLength(idx, n) : NULL;
    free(idx);
    const cJSON *list = r ? cJSON_GetObjectItem(r, "apps") : NULL;
    if (!cJSON_IsArray(list)) {
        if (!idx && !s_sync_msg[0]) snprintf(s_sync_msg, sizeof(s_sync_msg), "sem resposta do GitHub");
        else if (idx) snprintf(s_sync_msg, sizeof(s_sync_msg), "índice de apps inválido");
        goto out;
    }
    int installed = 0, failed = 0;
    const cJSON *it;
    cJSON_ArrayForEach(it, list)
    {
        const char *id = str(it, "id"), *sha = str(it, "sha256"), *file = str(it, "file");
        if (!valid_id(id) || !sha || !file || strchr(file, '/')) continue;
        /* Same content already installed from GitHub? */
        char path[300];
        snprintf(path, sizeof(path), "%s/%s.json", DIR_GH, id);
        size_t ol = 0;
        char *old = read_file(path, &ol);
        if (old) {
            uint8_t d[32];
            size_t dl;
            char hx[65];
            psa_crypto_init();
            psa_hash_compute(PSA_ALG_SHA_256, (uint8_t *)old, ol, d, sizeof(d), &dl);
            hex(d, 32, hx);
            free(old);
            if (!strcmp(hx, sha)) continue;
        }
        snprintf(url, sizeof(url), "%s%s", base, file);
        size_t len = 0;
        char *body = download(url, APP_MAX_BYTES, &len);
        if (!body) {
            failed++;
            continue;
        }
        uint8_t d[32];
        size_t dl;
        char hx[65], err[96];
        psa_crypto_init();
        psa_hash_compute(PSA_ALG_SHA_256, (uint8_t *)body, len, d, sizeof(d), &dl);
        hex(d, 32, hx);
        if (strcmp(hx, sha)) {
            ESP_LOGW(TAG, "%s: sha256 mismatch", id);
            failed++;
        } else if (apps_install(body, len, false, err, sizeof(err)) != ESP_OK) {
            ESP_LOGW(TAG, "%s: %s", id, err);
            failed++;
        } else {
            installed++;
        }
        free(body);
    }
    /* GitHub apps that left the index go away. */
    dial_ui_lock();
    for (int i = s_n - 1; i >= 0; i--) {
        const dpk_t *p = s_apps[i];
        if (p->uploaded) continue;
        bool keep = false;
        cJSON_ArrayForEach(it, list)
        {
            const char *id = str(it, "id");
            if (id && !strcmp(id, p->id)) keep = true;
        }
        if (!keep) {
            char id[32];
            snprintf(id, sizeof(id), "%s", p->id);
            apps_remove(id);
        }
    }
    dial_ui_unlock();
    if (failed) snprintf(s_sync_msg, sizeof(s_sync_msg), "%d atualizado(s), %d com erro", installed, failed);
    else if (installed) snprintf(s_sync_msg, sizeof(s_sync_msg), "%d app(s) atualizado(s)", installed);
    else snprintf(s_sync_msg, sizeof(s_sync_msg), "apps em dia");
out:
    cJSON_Delete(r);
    ESP_LOGI(TAG, "sync: %s", s_sync_msg);
    s_syncing = false;
    energy_hold(ENERGY_HOLD_APPS, false);
    vTaskDelete(NULL);
}

esp_err_t apps_sync_start(void)
{
    net_state_t n;
    net_get_state(&n);
    if (!n.connected) return ESP_ERR_INVALID_STATE;
    if (s_syncing) return ESP_ERR_INVALID_STATE;
    s_syncing = true;
    s_sync_msg[0] = 0;
    if (xTaskCreate(sync_task, "apps_sync", 6144, NULL, 3, NULL) != pdPASS) {
        s_syncing = false;
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

const char *apps_sync_status(void)
{
    return s_syncing && !s_sync_msg[0] ? "procurando apps…" : s_sync_msg;
}
