/* What the T5 keeps in NVS (namespace "rd"; docs/DESIGN.md "Tokens and credentials"):
 * the ABS tokens and the account they belong to (server URL, username, user id), the text
 * layout settings, the reader preferences, the server clock offset, the last library and the
 * last opened book. The screen rotation is kept by board/rd_epd.c ("rd"/"rot"). Nothing
 * here is ever written to the SD card or the log. */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "abs_client.h"
#include "rd_config.h"
#include "rd_layout.h"
#include "rd_reading.h" /* rd_footer_t */
#include "rd_sync.h"

#ifdef __cplusplus
extern "C" {
#endif

/* What the side button does on the reading page (Screen and sleep > Side button). Elsewhere it
 * always switches the light (held: a clean refresh). */
typedef enum {
    RD_SIDE_TURN = 0, /* short: next page, held: previous page (the default) */
    RD_SIDE_LIGHT,    /* the light, as on every other screen */
    RD_SIDE_COUNT
} rd_side_t;

typedef struct {
    uint8_t clean_every; /* clean refresh every N counted updates (page turns), 1..50 */
    uint8_t sleep_min;   /* deep sleep after N minutes without input, 1..120 */
    bool fast_turns;     /* page turns with DU (black and white) instead of GL16 */
    uint8_t sort;        /* abs_sort_t of the library list */
    bool sort_desc;
    uint8_t light;       /* front light level 0..100 (0 = off) */
    uint8_t light_on;    /* the level the side button turns on */
    /* Added later: kept at the end, so the blob of an older build still loads (its fields
     * come from the defaults). */
    uint8_t footer;      /* rd_footer_t */
    uint8_t side_button; /* rd_side_t */
} rd_prefs_t;

#define RD_PREFS_DEFAULT                                                                     \
    {                                                                                        \
        .clean_every = 10, .sleep_min = 10, .fast_turns = false, .sort = ABS_SORT_TITLE,     \
        .sort_desc = false, .light = 0, .light_on = 50, .footer = RD_FOOTER_CHAPTER,         \
        .side_button = RD_SIDE_TURN,                                                        \
    }

/* nvs_flash_init (erasing a full or newer-version partition). Call first. */
void rd_settings_init(void);
/* True after NVS had to be erased (the tokens and settings with it), until the next sign-in. */
bool rd_settings_was_reset(void);
/* Settings > About > Reset this reader: erase the whole NVS partition (key, account, saved
 * Wi-Fi, settings, rotation; also the Wi-Fi driver's own data). Restart right after it. */
void rd_settings_erase_all(void);

void rd_settings_load_prefs(rd_prefs_t *p);
void rd_settings_save_prefs(const rd_prefs_t *p);

/* Missing or damaged: rd_layout_settings_default(). A blob from an older build (fewer fields)
 * keeps its values and takes the defaults for the new ones. */
void rd_settings_load_layout(rd_layout_settings_t *s);
void rd_settings_save_layout(const rd_layout_settings_t *s);

/* Tokens: false when none are stored. */
bool rd_settings_load_tokens(abs_tokens_t *t);
void rd_settings_save_tokens(const abs_tokens_t *t);
/* The account the key was checked for: the normalized server URL, the username and user id
 * the server reported. */
bool rd_settings_load_account(char *server, size_t server_len, char *username, size_t user_len,
                              char *user_id, size_t id_len);
void rd_settings_save_account(const char *server, const char *username, const char *user_id);
/* Forget the checked account (server, username, user id) but keep the key: the next start
 * checks the key against the server again. */
void rd_settings_sign_out(void);

/* The reader's API key and the server it was made on (set over the USB console, kept in NVS
 * only, never on the card). Saving replaces any earlier key and forgets the checked account. */
bool rd_settings_load_login(char *server, size_t slen);
void rd_settings_save_key(const char *server, const char *key);
/* Key, server and account all gone (console: "apikey clear"). */
void rd_settings_forget_key(void);

/* The Wi-Fi networks added on the reader (Settings > Wi-Fi), newest first; passwords included.
 * Returns how many were loaded (at most max). Like the tokens, they stay in NVS only. */
int rd_settings_load_wifi(rd_wifi_net_t *out, int max);
/* False when it didn't reach flash (logged). */
bool rd_settings_save_wifi(const rd_wifi_net_t *nets, int n);
/* config.json's networks forgotten on the reader (rd_wifilist_hide), as name and password. */
int rd_settings_load_wifi_hidden(rd_wifi_net_t *out, int max);
bool rd_settings_save_wifi_hidden(const rd_wifi_net_t *nets, int n);

bool rd_settings_load_clock(rd_clock_t *c);
void rd_settings_save_clock(const rd_clock_t *c);

/* Small strings: "lib_id" (last library), "lib_name", "last_book" (item id). "" if none. */
void rd_settings_get_str(const char *key, char *out, size_t len);
void rd_settings_set_str(const char *key, const char *value);
/* Small flags/numbers: "resume" (the reader was open when the T5 went to sleep), "pace" (the
 * learnt reading speed, rd_pace_pack). */
int rd_settings_get_int(const char *key, int def);
void rd_settings_set_int(const char *key, int value);

#ifdef __cplusplus
}
#endif
