/* Results registry, report, system info, battery and microSD tests. */
#include <unistd.h>
#include <dirent.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#include "diag.h"
#include "driver/sdmmc_host.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_app_desc.h"
#include "esp_chip_info.h"
#include "esp_flash.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_psram.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_vfs_fat.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "sdmmc_cmd.h"

static const char *TAG = "diag";

/* ------------------------------------------------------------ results */
static const char *s_names[TEST_COUNT] = {"System", "Display", "Touch", "Knob", "Haptics",
                                          "Battery", "microSD", "DialCore", "USB C6", "Wi-Fi"};
static tstate_t s_state[TEST_COUNT];
static char s_text[TEST_COUNT][40];

void results_set(test_id_t id, tstate_t st, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(s_text[id], sizeof(s_text[id]), fmt, ap);
    va_end(ap);
    s_state[id] = st;
    static const char *sn[] = {"PENDING", "RUNNING", "PASS", "WARN", "FAIL", "SKIP"};
    if (st >= T_PASS) {
        report_line("RESULT %-8s %-7s %s", s_names[id], sn[st], s_text[id]);
    }
}

tstate_t results_state(test_id_t id) { return s_state[id]; }
const char *results_text(test_id_t id) { return s_text[id]; }
const char *results_name(test_id_t id) { return s_names[id]; }

/* ------------------------------------------------------------ report */
#define REPORT_CAP 16384
static char *s_report;
static size_t s_report_len;
static SemaphoreHandle_t s_report_lock;

void report_line(const char *fmt, ...)
{
    char line[192];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    ESP_LOGI(TAG, "%s", line);
    if (!s_report_lock) {
        s_report_lock = xSemaphoreCreateMutex();
        s_report = heap_caps_calloc(1, REPORT_CAP, MALLOC_CAP_SPIRAM);
    }
    if (!s_report || n <= 0) return;
    xSemaphoreTake(s_report_lock, portMAX_DELAY);
    int len = snprintf(s_report + s_report_len, REPORT_CAP - s_report_len, "[%7.3f] %s\n",
                       esp_timer_get_time() / 1e6, line);
    if (len > 0 && s_report_len + len < REPORT_CAP) s_report_len += len;
    xSemaphoreGive(s_report_lock);
}

const char *diag_report_text(size_t *len)
{
    *len = s_report_len;
    return s_report;
}

const char *report_save(void)
{
    static char path[64];
    if (!sd_mounted() || !s_report) return NULL;
    mkdir("/sdcard/dialos-diag", 0775);
    for (int i = 1; i < 1000; i++) {
        snprintf(path, sizeof(path), "/sdcard/dialos-diag/report-%03d.txt", i);
        struct stat st;
        if (stat(path, &st) != 0) break;
    }
    FILE *f = fopen(path, "w");
    if (!f) return NULL;
    xSemaphoreTake(s_report_lock, portMAX_DELAY);
    fwrite(s_report, 1, s_report_len, f);
    xSemaphoreGive(s_report_lock);
    fclose(f);
    return path;
}

/* ------------------------------------------------------------ system */
void system_test(void)
{
    esp_chip_info_t ci;
    esp_chip_info(&ci);
    uint32_t flash = 0;
    esp_flash_get_size(NULL, &flash);
    size_t psram = esp_psram_get_size();
    const esp_app_desc_t *app = esp_app_get_description();
    const esp_partition_t *run = esp_ota_get_running_partition();
    report_line("chip: ESP32-S3 rev v%d.%d, %d cores, features 0x%" PRIx32, ci.revision / 100,
                ci.revision % 100, ci.cores, ci.features);
    report_line("flash %" PRIu32 " MB, PSRAM %u MB, app %s %s (IDF %s), partition %s",
                flash >> 20, (unsigned)(psram >> 20), app->project_name, app->version,
                app->idf_ver, run->label);
    report_line("reset reason %d", (int)esp_reset_reason());
    bool ok = flash >= 16u * 1024 * 1024 && psram >= 8u * 1024 * 1024;
    results_set(TEST_SYSTEM, ok ? T_PASS : T_WARN, "flash %" PRIu32 "M psram %uM", flash >> 20,
                (unsigned)(psram >> 20));
}

void system_status_lines(char l[][40], int max)
{
    const esp_app_desc_t *app = esp_app_get_description();
    int i = 0;
    snprintf(l[i++], 40, "%s %s", app->project_name, app->version);
    snprintf(l[i++], 40, "IDF %s", app->idf_ver);
    snprintf(l[i++], 40, "run: %s", esp_ota_get_running_partition()->label);
    snprintf(l[i++], 40, "int %uk blk %uk", (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) >> 10),
             (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) >> 10));
    snprintf(l[i++], 40, "psram %uk free", (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) >> 10));
    snprintf(l[i++], 40, "up %llus", (unsigned long long)(esp_timer_get_time() / 1000000));
    while (i < max) l[i++][0] = 0;
}

/* ------------------------------------------------------------ battery */
static adc_oneshot_unit_handle_t s_adc;
static adc_cali_handle_t s_cali;

esp_err_t battery_init(void)
{
    adc_oneshot_unit_init_cfg_t u = {.unit_id = ADC_UNIT_1};
    ESP_ERROR_CHECK(adc_oneshot_new_unit(&u, &s_adc));
    adc_oneshot_chan_cfg_t c = {.atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_DEFAULT};
    ESP_ERROR_CHECK(adc_oneshot_config_channel(s_adc, ADC_CHANNEL_0, &c)); /* GPIO1 */
    adc_cali_curve_fitting_config_t cc = {.unit_id = ADC_UNIT_1, .chan = ADC_CHANNEL_0,
                                          .atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_DEFAULT};
    if (adc_cali_create_scheme_curve_fitting(&cc, &s_cali) != ESP_OK) s_cali = NULL;

    int mv = battery_rail_mv();
    if (mv < 0) {
        results_set(TEST_BATTERY, T_FAIL, "ADC read failed");
    } else if (mv > 4600) {
        /* On USB the divider sees the 5 V rail: battery state is NOT observable. */
        results_set(TEST_BATTERY, T_WARN, "USB rail %d mV (batt hidden)", mv);
    } else if (mv > 3000) {
        results_set(TEST_BATTERY, T_PASS, "battery %d mV", mv);
    } else {
        results_set(TEST_BATTERY, T_FAIL, "rail %d mV?", mv);
    }
    return ESP_OK;
}

int battery_rail_mv(void)
{
    int sum = 0, n = 0;
    for (int i = 0; i < 16; i++) {
        int raw, mv;
        if (adc_oneshot_read(s_adc, ADC_CHANNEL_0, &raw) != ESP_OK) continue;
        if (s_cali && adc_cali_raw_to_voltage(s_cali, raw, &mv) == ESP_OK) sum += mv;
        else sum += raw * 3100 / 4095;
        n++;
    }
    return n ? (sum / n) * 2 : -1;
}

/* ------------------------------------------------------------ microSD */
static sdmmc_card_t *s_card;

bool sd_mounted(void)
{
    return s_card != NULL;
}

void sd_run_test(void)
{
    results_set(TEST_SD, T_RUNNING, "mounting");
    sdmmc_host_t host = SDMMC_HOST_DEFAULT();
    host.max_freq_khz = SDMMC_FREQ_HIGHSPEED;
    sdmmc_slot_config_t slot = SDMMC_SLOT_CONFIG_DEFAULT();
    slot.width = 4;
    slot.clk = PIN_SD_CLK;
    slot.cmd = PIN_SD_CMD;
    slot.d0 = PIN_SD_D0;
    slot.d1 = PIN_SD_D1;
    slot.d2 = PIN_SD_D2;
    slot.d3 = PIN_SD_D3;
    esp_vfs_fat_sdmmc_mount_config_t mc = {.format_if_mount_failed = false, .max_files = 4,
                                           .allocation_unit_size = 32 * 1024};
    esp_err_t e = esp_vfs_fat_sdmmc_mount("/sdcard", &host, &slot, &mc, &s_card);
    if (e != ESP_OK) {
        s_card = NULL;
        results_set(TEST_SD, T_FAIL, "mount: %s", esp_err_to_name(e));
        return;
    }
    report_line("sd: %s, %llu MB, %u kHz, bus %d-bit", s_card->cid.name,
                (unsigned long long)s_card->csd.capacity * s_card->csd.sector_size >> 20,
                (unsigned)s_card->real_freq_khz, s_card->log_bus_width ? 4 : 1);

    const size_t chunk = 32 * 1024, total = 4 * 1024 * 1024;
    uint8_t *buf = heap_caps_malloc(chunk, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    if (!buf) {
        results_set(TEST_SD, T_WARN, "mounted, no mem for bench");
        return;
    }
    for (size_t i = 0; i < chunk; i++) buf[i] = (uint8_t)(i * 7);
    mkdir("/sdcard/dialos-diag", 0775);
    const char *p = "/sdcard/dialos-diag/bench.bin";
    int64_t t0 = esp_timer_get_time();
    FILE *f = fopen(p, "wb");
    bool ok = f != NULL;
    for (size_t w = 0; ok && w < total; w += chunk) ok = fwrite(buf, 1, chunk, f) == chunk;
    if (f) { fflush(f); fsync(fileno(f)); fclose(f); }
    int64_t t1 = esp_timer_get_time();
    f = fopen(p, "rb");
    size_t r = 0, bad = 0;
    if (f) {
        size_t n;
        while ((n = fread(buf, 1, chunk, f)) > 0) {
            for (size_t i = 0; i < n; i += 997) bad += buf[i] != (uint8_t)(i * 7);
            r += n;
        }
        fclose(f);
    }
    int64_t t2 = esp_timer_get_time();
    unlink(p);
    free(buf);
    float wmb = total / 1048576.0f / ((t1 - t0) / 1e6f), rmb = r / 1048576.0f / ((t2 - t1) / 1e6f);
    report_line("sd bench: write %.2f MB/s, read %.2f MB/s, verify errors %u", wmb, rmb, (unsigned)bad);
    if (!ok || r != total || bad) {
        results_set(TEST_SD, T_FAIL, "bench failed (r=%u bad=%u)", (unsigned)r, (unsigned)bad);
    } else {
        results_set(TEST_SD, T_PASS, "W %.1f R %.1f MB/s", wmb, rmb);
    }
}
