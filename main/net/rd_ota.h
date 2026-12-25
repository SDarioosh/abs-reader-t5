/* Firmware updates over Wi-Fi (README "Updates"): the firmware image (build/abs_reader_t5.bin)
 * comes from config.json's "update_url", or by default from the latest GitHub release
 * (CONFIG_RD_UPDATE_URL); the reader reads its header to say which version it is,
 * and on the owner's yes writes it to the other app slot (partitions.csv: ota_0 / ota_1)
 * and boots it. The bootloader runs a new image once on trial (rollback is on): if it
 * doesn't get through start-up (rd_ota_confirm, called by ui_main.c once the first screen is
 * drawn with the card mounted, or after a minute), the next reset boots the old one again.
 * Device builds take https:// only (the default against the certificate bundle; an
 * update_url against ca.pem when there is one, else the bundle); the emulator build also takes http://. Runs on the network task. */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    char version[32];  /* the image's version (its PROJECT_VER) */
    bool same;         /* the very build that is running (same ELF hash) */
} rd_ota_info_t;

/* Return false to stop (cancelled). */
typedef bool (*rd_ota_progress_fn)(int64_t done, int64_t total, void *arg);

/* url: config.json's "update_url"; "" or NULL means the default (CONFIG_RD_UPDATE_URL). */
bool rd_ota_has_source(const char *url);

/* Read the image's header at url. 0, or -1 with a one-line reason in err. */
int rd_ota_check(const char *url, rd_ota_info_t *info, char *err, size_t err_len);

/* What's new in the release at url: its notes file (abs_reader_t5.bin.notes next to the image,
 * the CHANGELOG section release.yml publishes) shortened for the Install dialog
 * (rd_ota_notes_shorten). Returns the length, 0 when there are none (an older release, or the
 * file can't be read: nothing to tell). */
#define RD_OTA_NOTES_MAX 200
int rd_ota_notes(const char *url, char *out, size_t len);

/* Download the image at url into the other slot and make it the one to boot. want_version
 * (may be NULL): refuse an image of another version (the file changed since the check).
 * When the release publishes a checksum (abs_reader_t5.bin.sha256 next to the image), the
 * downloaded bytes must match it before the image is made bootable; without one (an older
 * release) the image's own checks (its hash, the header) decide, as before.
 * 0 = installed (restart to run it), -1 = failed (err says why), -2 = cancelled. The
 * running firmware stays untouched either way. */
int rd_ota_install(const char *url, const char *want_version, rd_ota_progress_fn progress,
                   void *arg, char *err, size_t err_len);

/* The dictionary the release publishes next to the image (README "Dictionary"): the list
 * abs_reader_t5.bin.dict (rd_ota_util.h) and the files it names, from the same folder and
 * checked the same way as the image (url as above). Each file is written as <name>.part,
 * checked against its SHA-256 and only then renamed into dir, the .ifo last, so the reader
 * never opens half a dictionary; a file already in dir with the right SHA-256 isn't fetched
 * again (an install stopped halfway goes on where it stopped). progress gets the bytes so far
 * (total -1). 0 = installed, 1 = the release publishes none, -1 = failed (err says why),
 * -2 = cancelled. */
int rd_ota_dict_install(const char *url, const char *dir, rd_ota_progress_fn progress, void *arg,
                        char *err, size_t err_len);

/* Start-up got through: keep the running image (cancels the bootloader's rollback). */
void rd_ota_confirm(void);

/* The running firmware's version. */
const char *rd_ota_version(void);

#ifdef __cplusplus
}
#endif
