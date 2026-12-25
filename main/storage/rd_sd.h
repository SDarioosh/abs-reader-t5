/* The microSD card: SDSPI on the bus it shares with the (unpowered) LoRa radio, FAT with
 * long file names, mounted at /sdcard. Books, their caches, progress.json and config.json
 * all live here (docs/DESIGN.md "Format choice"), never in flash. Plus the few file helpers
 * the app needs (mkdir -p, rm -r, read a whole file, free space). */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define RD_SD_MOUNT "/sdcard"
#define RD_SD_APP_DIR RD_SD_MOUNT "/abs-reader"
#define RD_SD_BOOKS_DIR RD_SD_APP_DIR "/books"
/* Cover thumbnails and detail images of any book the library showed (rd_app_cover_path). */
#define RD_SD_COVERS_DIR RD_SD_APP_DIR "/covers"
#define RD_DICT_DIR RD_SD_APP_DIR "/dict" /* a StarDict dictionary (docs/DESIGN.md "Dictionary") */
#define RD_SD_CONFIG RD_SD_APP_DIR "/config.json"
#define RD_SD_CA_PEM RD_SD_APP_DIR "/ca.pem"

typedef enum {
    RD_SD_NOT_TRIED,
    RD_SD_OK,
    RD_SD_NO_CARD,  /* nothing answered on the bus (no card, or not seated) */
    RD_SD_NOT_FAT,  /* a card answered but holds no FAT file system (exFAT, unformatted) */
    RD_SD_ERROR,    /* the SPI bus or the driver failed */
} rd_sd_state_t;

/* Start the SPI bus (once) and mount the card. Safe to call again after a failure (the
 * setup screen's Retry, a card inserted later). Never formats the card. */
rd_sd_state_t rd_sd_mount(void);
void rd_sd_unmount(void);
/* Ask the mounted card whether it is still there (one status command); when it doesn't
 * answer (pulled out, put back, a contact glitch), unmount and mount it again. Call only
 * when no file is open (no network job running). Returns the state after. */
rd_sd_state_t rd_sd_check(void);
rd_sd_state_t rd_sd_state(void);
/* One line for the setup screen, e.g. "No microSD card: insert a FAT32-formatted card". */
const char *rd_sd_state_text(rd_sd_state_t st);
/* "SDHC 29.7 GB" or "" when no card is mounted. */
void rd_sd_describe(char *out, size_t len);

/* Free and total bytes of the mounted card. Returns ESP_OK or an error. */
esp_err_t rd_sd_space(uint64_t *free_bytes, uint64_t *total_bytes);

/* mkdir -p. Returns 0 or -1 (errno set). */
int rd_fs_mkdirs(const char *path);
/* rm -r: a file or a directory tree. Returns 0 or -1 when something stayed. */
int rd_fs_rmtree(const char *path);
bool rd_fs_exists(const char *path);
bool rd_fs_is_dir(const char *path);
/* Whole file into a malloc'd NUL-terminated buffer (PSRAM for big files); NULL if missing,
 * unreadable or larger than max_len. *len_out (may be NULL) gets the length. */
char *rd_fs_read_all(const char *path, size_t max_len, size_t *len_out);
/* Write a whole file through path + ".tmp" and a rename, so a power cut leaves the old one.
 * Returns 0 or -1. */
int rd_fs_write_all(const char *path, const void *data, size_t len);
/* Size of a file, -1 if missing. */
int64_t rd_fs_size(const char *path);

#ifdef __cplusplus
}
#endif
