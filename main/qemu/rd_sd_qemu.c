/* The microSD card in the emulator build (CONFIG_RD_TARGET_QEMU): Espressif's QEMU has no
 * SD host and no SPI2 for esp32s3, so the card is the "sdcard" FAT partition in flash
 * (partitions_qemu.csv), with wear levelling, mounted at the same /sdcard path. The run
 * script fills it from a folder on the host (tools/qemu/run.sh, wl_fatfsgen.py), so
 * config.json and everything the app writes keep their real paths. */
#include <stdio.h>

#include "esp_log.h"
#include "esp_vfs_fat.h"
#include "rd_sd.h"
#include "wear_levelling.h"

static const char *TAG = "sd-qemu";

static wl_handle_t s_wl = WL_INVALID_HANDLE;
static rd_sd_state_t s_state = RD_SD_NOT_TRIED;

rd_sd_state_t rd_sd_mount(void)
{
    if (s_wl != WL_INVALID_HANDLE) {
        return s_state = RD_SD_OK;
    }
    const esp_vfs_fat_mount_config_t mc = {
        .format_if_mount_failed = false, /* as the real card: never format */
        .max_files = 8,
        .allocation_unit_size = 4096,
    };
    const esp_err_t err = esp_vfs_fat_spiflash_mount_rw_wl(RD_SD_MOUNT, "sdcard", &mc, &s_wl);
    if (err == ESP_OK) {
        char d[48];
        rd_sd_describe(d, sizeof(d));
        ESP_LOGI(TAG, "flash FAT partition mounted at %s: %s", RD_SD_MOUNT, d);
        return s_state = RD_SD_OK;
    }
    s_wl = WL_INVALID_HANDLE;
    s_state = err == ESP_FAIL ? RD_SD_NOT_FAT : RD_SD_NO_CARD;
    ESP_LOGW(TAG, "mount: %s (%s)", esp_err_to_name(err), rd_sd_state_text(s_state));
    return s_state;
}

void rd_sd_unmount(void)
{
    if (s_wl != WL_INVALID_HANDLE) {
        esp_vfs_fat_spiflash_unmount_rw_wl(RD_SD_MOUNT, s_wl);
        s_wl = WL_INVALID_HANDLE;
        s_state = RD_SD_NOT_TRIED;
    }
}

rd_sd_state_t rd_sd_check(void)
{
    return rd_sd_mount(); /* flash doesn't come and go */
}

rd_sd_state_t rd_sd_state(void)
{
    return s_state;
}

void rd_sd_describe(char *out, size_t len)
{
    uint64_t total = 0;
    if (s_wl == WL_INVALID_HANDLE || rd_sd_space(NULL, &total) != ESP_OK) {
        snprintf(out, len, "%s", "");
        return;
    }
    snprintf(out, len, "QEMU flash FAT %.1f MB", (double)total / 1e6);
}

esp_err_t rd_sd_space(uint64_t *free_bytes, uint64_t *total_bytes)
{
    if (s_wl == WL_INVALID_HANDLE) {
        return ESP_ERR_INVALID_STATE;
    }
    uint64_t total = 0, fr = 0;
    const esp_err_t err = esp_vfs_fat_info(RD_SD_MOUNT, &total, &fr);
    if (err == ESP_OK) {
        if (free_bytes) {
            *free_bytes = fr;
        }
        if (total_bytes) {
            *total_bytes = total;
        }
    }
    return err;
}
