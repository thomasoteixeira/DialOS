/* microSD, 4-bit SDMMC (bench: 40 MHz, 1.9 MB/s write, 5.0 MB/s read). */
#include "dial_bsp.h"
#include "driver/sdmmc_host.h"
#include "esp_log.h"
#include "esp_vfs_fat.h"
#include "sdmmc_cmd.h"

static sdmmc_card_t *s_card;

esp_err_t dial_sd_mount(void)
{
    if (s_card) return ESP_OK;
    sdmmc_host_t host = SDMMC_HOST_DEFAULT();
    host.max_freq_khz = SDMMC_FREQ_HIGHSPEED;
    sdmmc_slot_config_t slot = SDMMC_SLOT_CONFIG_DEFAULT();
    slot.width = 4;
    slot.clk = DIAL_PIN_SD_CLK;
    slot.cmd = DIAL_PIN_SD_CMD;
    slot.d0 = DIAL_PIN_SD_D0;
    slot.d1 = DIAL_PIN_SD_D1;
    slot.d2 = DIAL_PIN_SD_D2;
    slot.d3 = DIAL_PIN_SD_D3;
    esp_vfs_fat_sdmmc_mount_config_t mc = {.format_if_mount_failed = false, .max_files = 4,
                                           .allocation_unit_size = 32 * 1024};
    esp_err_t e = esp_vfs_fat_sdmmc_mount(DIAL_SD_MOUNT, &host, &slot, &mc, &s_card);
    if (e != ESP_OK) {
        s_card = NULL;
        ESP_LOGW("bsp_sd", "no card (%s)", esp_err_to_name(e));
    }
    return e;
}

bool dial_sd_mounted(void)
{
    return s_card != NULL;
}

uint32_t dial_sd_size_mb(void)
{
    return s_card ? (uint32_t)((uint64_t)s_card->csd.capacity * s_card->csd.sector_size >> 20) : 0;
}
