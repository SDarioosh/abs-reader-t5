#include "rd_sd.h"

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "driver/gpio.h"
#include "driver/sdspi_host.h"
#include "driver/spi_common.h"
#include "esp_log.h"
#include "esp_vfs_fat.h"
#include "rd_pins.h"
#include "sdmmc_cmd.h"

/* The emulator build mounts a FAT partition in flash at the same path instead
 * (main/qemu/rd_sd_qemu.c); the file helpers below are shared. */
#if !CONFIG_RD_TARGET_QEMU
static const char *TAG = "sd";

/* 20 MHz is SDSPI's default and what LilyGO's example runs; the shared bus has the radio's
 * stub on it, so no faster. */
#define SD_KHZ SDMMC_FREQ_DEFAULT
/* Big enough for a 4 MB XHTML chunk read or a download written in 16 KB pieces. */
#define SD_DMA_MAX 16384

static bool s_bus_ready;
static sdmmc_card_t *s_card;
static rd_sd_state_t s_state = RD_SD_NOT_TRIED;

static bool bus_init(void)
{
    if (s_bus_ready) {
        return true;
    }
    /* rd_board.c drove both chip selects high at boot; the SD driver takes CS 12 over,
     * the radio's CS 46 stays a high output. */
    const spi_bus_config_t bus = {
        .mosi_io_num = T5_SPI_MOSI,
        .miso_io_num = T5_SPI_MISO,
        .sclk_io_num = T5_SPI_SCLK,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = SD_DMA_MAX,
    };
    const esp_err_t err = spi_bus_initialize(SPI2_HOST, &bus, SPI_DMA_CH_AUTO);
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "SPI bus: %s", esp_err_to_name(err));
        return false;
    }
    s_bus_ready = true;
    return true;
}

rd_sd_state_t rd_sd_mount(void)
{
    if (s_card) {
        return s_state = RD_SD_OK;
    }
    if (!bus_init()) {
        return s_state = RD_SD_ERROR;
    }
    sdmmc_host_t host = SDSPI_HOST_DEFAULT();
    host.slot = SPI2_HOST;
    host.max_freq_khz = SD_KHZ;
    sdspi_device_config_t slot = SDSPI_DEVICE_CONFIG_DEFAULT();
    slot.gpio_cs = T5_SD_CS;
    slot.host_id = SPI2_HOST;
    const esp_vfs_fat_sdmmc_mount_config_t mc = {
        /* Never format: the card holds the owner's config.json, and a card the T5 can't
         * read (exFAT) gets a clear message instead of being wiped. */
        .format_if_mount_failed = false,
        .max_files = 8,
        .allocation_unit_size = 16 * 1024,
    };
    const esp_err_t err = esp_vfs_fat_sdspi_mount(RD_SD_MOUNT, &host, &slot, &mc, &s_card);
    if (err == ESP_OK) {
        s_state = RD_SD_OK;
        char d[48];
        rd_sd_describe(d, sizeof(d));
        ESP_LOGI(TAG, "mounted at %s: %s", RD_SD_MOUNT, d);
        return s_state;
    }
    s_card = NULL;
    /* esp_vfs_fat_sdspi_mount: ESP_FAIL = the card answered but f_mount found no FAT
     * volume; card init errors (timeout, bad response, CRC) = no usable card. */
    s_state = err == ESP_FAIL ? RD_SD_NOT_FAT : RD_SD_NO_CARD;
    ESP_LOGW(TAG, "mount: %s (%s)", esp_err_to_name(err), rd_sd_state_text(s_state));
    return s_state;
}

void rd_sd_unmount(void)
{
    if (s_card) {
        esp_vfs_fat_sdcard_unmount(RD_SD_MOUNT, s_card);
        s_card = NULL;
        s_state = RD_SD_NOT_TRIED;
    }
}

rd_sd_state_t rd_sd_check(void)
{
    if (!s_card) {
        return rd_sd_mount();
    }
    const esp_err_t err = sdmmc_get_status(s_card);
    if (err == ESP_OK) {
        return s_state;
    }
    ESP_LOGW(TAG, "card not answering (%s): mounting it again", esp_err_to_name(err));
    rd_sd_unmount();
    return rd_sd_mount();
}

rd_sd_state_t rd_sd_state(void)
{
    return s_state;
}

void rd_sd_describe(char *out, size_t len)
{
    if (!s_card) {
        snprintf(out, len, "%s", "");
        return;
    }
    const uint64_t bytes = (uint64_t)s_card->csd.capacity * s_card->csd.sector_size;
    const char *type = (s_card->ocr & (1u << 30)) ? "SDHC/SDXC" : "SDSC";
    snprintf(out, len, "%s %.1f GB", type, (double)bytes / 1e9);
}

esp_err_t rd_sd_space(uint64_t *free_bytes, uint64_t *total_bytes)
{
    if (!s_card) {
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
#endif /* !CONFIG_RD_TARGET_QEMU */

const char *rd_sd_state_text(rd_sd_state_t st)
{
    switch (st) {
    case RD_SD_OK: return "microSD card ready";
    case RD_SD_NO_CARD: return "No microSD card found. Insert a FAT32-formatted card and tap Retry.";
    case RD_SD_NOT_FAT:
        return "The microSD card isn't FAT32 (exFAT and NTFS can't be read). Format it as FAT32 "
               "on a computer, copy abs-reader/config.json back, and tap Retry.";
    case RD_SD_ERROR: return "The microSD card's SPI bus failed to start. Restart the T5.";
    default: return "microSD card not checked yet";
    }
}

/* ---- file helpers ---- */

bool rd_fs_exists(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0;
}

bool rd_fs_is_dir(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

int64_t rd_fs_size(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 ? (int64_t)st.st_size : -1;
}

int rd_fs_mkdirs(const char *path)
{
    char buf[256];
    const size_t n = strlen(path);
    if (n == 0 || n >= sizeof(buf)) {
        errno = ENAMETOOLONG;
        return -1;
    }
    memcpy(buf, path, n + 1);
    for (char *p = buf + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            if (mkdir(buf, 0775) != 0 && errno != EEXIST && !rd_fs_is_dir(buf)) {
                return -1;
            }
            *p = '/';
        }
    }
    if (mkdir(buf, 0775) != 0 && errno != EEXIST && !rd_fs_is_dir(buf)) {
        return -1;
    }
    return 0;
}

int rd_fs_rmtree(const char *path)
{
    struct stat st;
    if (stat(path, &st) != 0) {
        return 0; /* already gone */
    }
    if (!S_ISDIR(st.st_mode)) {
        return unlink(path) == 0 ? 0 : -1;
    }
    DIR *d = opendir(path);
    if (!d) {
        return -1;
    }
    int rc = 0;
    /* PSRAM: recursion depth is small (books/<id>/cache), but each level needs a path. */
    char *child = malloc(512);
    if (!child) {
        closedir(d);
        return -1;
    }
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0) {
            continue;
        }
        snprintf(child, 512, "%s/%s", path, e->d_name);
        if (rd_fs_rmtree(child) != 0) {
            rc = -1;
        }
    }
    closedir(d);
    free(child);
    if (rmdir(path) != 0) {
        rc = -1;
    }
    return rc;
}

char *rd_fs_read_all(const char *path, size_t max_len, size_t *len_out)
{
    FILE *f = fopen(path, "rb");
    if (!f) {
        return NULL;
    }
    fseek(f, 0, SEEK_END);
    const long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz < 0 || (size_t)sz > max_len) {
        fclose(f);
        return NULL;
    }
    char *buf = malloc((size_t)sz + 1);
    if (!buf) {
        fclose(f);
        return NULL;
    }
    const size_t n = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    if (n != (size_t)sz) {
        free(buf);
        return NULL;
    }
    buf[n] = '\0';
    if (len_out) {
        *len_out = n;
    }
    return buf;
}

/* Writes in pieces of at most 4 KB. A big fwrite() from a PSRAM buffer makes the SD driver
 * allocate a DMA bounce buffer of the whole size in internal RAM, which fails ("can't write
 * to the SD card") once that heap is tight; a 4 KB piece needs only a small one. */
static size_t write_chunked(FILE *f, const void *buf, size_t len)
{
    const unsigned char *p = buf;
    size_t done = 0;
    while (done < len) {
        const size_t n = len - done > 4096 ? 4096 : len - done;
        if (fwrite(p + done, 1, n, f) != n) {
            break;
        }
        done += n;
    }
    return done;
}

int rd_fs_write_all(const char *path, const void *data, size_t len)
{
    char tmp[264];
    if (snprintf(tmp, sizeof(tmp), "%s.tmp", path) >= (int)sizeof(tmp)) {
        return -1;
    }
    FILE *f = fopen(tmp, "wb");
    if (!f) {
        return -1;
    }
    bool ok = write_chunked(f, data, len) == len;
    /* On the card before the old copy goes: a power cut between the unlink and the rename
     * leaves the complete .tmp, which readers that care (config.json, progress) fall back to. */
    ok = fflush(f) == 0 && ok;
    ok = fsync(fileno(f)) == 0 && ok;
    if (fclose(f) != 0 || !ok) {
        unlink(tmp);
        return -1;
    }
    /* FAT's rename doesn't replace an existing file. */
    unlink(path);
    if (rename(tmp, path) != 0) {
        unlink(tmp);
        return -1;
    }
    return 0;
}
