#include "rd_settings.h"

#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "nvs.h"
#include "nvs_flash.h"

static const char *TAG = "settings";
#define NS "rd"

void rd_settings_init(void)
{
    /* NO_FREE_PAGES (a full or damaged partition) and NEW_VERSION_FOUND (written by a newer
     * ESP-IDF, i.e. after flashing an older build) can't be opened at all, so nothing can be
     * copied out first: erase, and remember that it happened so the setup screen can say why
     * the sign-in key is gone and has to be set again over the USB console. (An update or a
     * re-flash of the app doesn't touch the NVS partition, so the key survives those.) */
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(TAG, "NVS %s: erased (tokens and settings reset)", esp_err_to_name(err));
        nvs_flash_erase();
        if (nvs_flash_init() == ESP_OK) {
            rd_settings_set_int("wiped", 1);
        }
    }
}

bool rd_settings_was_reset(void)
{
    return rd_settings_get_int("wiped", 0) != 0;
}

void rd_settings_erase_all(void)
{
    const esp_err_t err = nvs_flash_erase(); /* de-initializes the partition first */
    ESP_LOGW(TAG, "NVS erased by Reset this reader (%s)", esp_err_to_name(err));
}

static bool get_blob(const char *key, void *out, size_t len)
{
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READONLY, &h) != ESP_OK) {
        return false;
    }
    size_t n = len;
    const esp_err_t err = nvs_get_blob(h, key, out, &n);
    nvs_close(h);
    return err == ESP_OK && n == len;
}

/* A blob of at least min and at most len bytes (an older build's shorter struct); out keeps
 * what the caller put there past the bytes read. */
static bool get_blob_upto(const char *key, void *out, size_t min, size_t len)
{
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READONLY, &h) != ESP_OK) {
        return false;
    }
    size_t n = 0;
    bool ok = nvs_get_blob(h, key, NULL, &n) == ESP_OK && n >= min && n <= len;
    if (ok) {
        ok = nvs_get_blob(h, key, out, &n) == ESP_OK;
    }
    nvs_close(h);
    return ok;
}

/* False (and logged) when the blob didn't reach flash: NVS full or worn out. */
static bool set_blob(const char *key, const void *data, size_t len)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(NS, NVS_READWRITE, &h);
    if (err == ESP_OK) {
        err = nvs_set_blob(h, key, data, len);
        if (err == ESP_OK) {
            err = nvs_commit(h);
        }
        nvs_close(h);
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "saving \"%s\" (%u bytes): %s", key, (unsigned)len, esp_err_to_name(err));
        return false;
    }
    return true;
}

static bool get_str(nvs_handle_t h, const char *key, char *out, size_t len)
{
    size_t n = len;
    if (nvs_get_str(h, key, out, &n) != ESP_OK) {
        if (len) {
            out[0] = '\0';
        }
        return false;
    }
    return true;
}

void rd_settings_load_prefs(rd_prefs_t *p)
{
    const rd_prefs_t def = RD_PREFS_DEFAULT;
    *p = def;
    /* 7 bytes: the prefs before the footer choice */
    if (!get_blob_upto("prefs", p, offsetof(rd_prefs_t, footer), sizeof(*p))) {
        *p = def;
    }
    if (p->clean_every < 1 || p->clean_every > 50) {
        p->clean_every = def.clean_every;
    }
    if (p->sleep_min < 1 || p->sleep_min > 120) {
        p->sleep_min = def.sleep_min;
    }
    if (p->sort > ABS_SORT_ADDED) {
        p->sort = ABS_SORT_TITLE;
    }
    if (p->light > 100) {
        p->light = 0;
    }
    if (p->light_on < 1 || p->light_on > 100) {
        p->light_on = def.light_on;
    }
    if (p->footer >= RD_FOOTER_COUNT) {
        p->footer = def.footer;
    }
    if (p->side_button >= RD_SIDE_COUNT) {
        p->side_button = def.side_button;
    }
}

void rd_settings_save_prefs(const rd_prefs_t *p)
{
    set_blob("prefs", p, sizeof(*p));
}

void rd_settings_load_layout(rd_layout_settings_t *s)
{
    rd_layout_settings_default(s);
    /* 6 bytes: the settings before hyphenation (which then stays on, the default) */
    if (!get_blob_upto("layout", s, offsetof(rd_layout_settings_t, hyphenate), sizeof(*s)) ||
        s->family > RD_FONT_SANS || s->size >= RD_FONT_SIZES || s->margin > 2 || s->line_spacing < 100 ||
        s->line_spacing > 200) {
        rd_layout_settings_default(s);
    }
}

void rd_settings_save_layout(const rd_layout_settings_t *s)
{
    set_blob("layout", s, sizeof(*s));
}

bool rd_settings_load_tokens(abs_tokens_t *t)
{
    memset(t, 0, sizeof(*t));
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READONLY, &h) != ESP_OK) {
        return false;
    }
    get_str(h, "tok_a", t->access, sizeof(t->access));
    get_str(h, "tok_r", t->refresh, sizeof(t->refresh));
    nvs_close(h);
    return t->access[0] != '\0';
}

void rd_settings_save_tokens(const abs_tokens_t *t)
{
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READWRITE, &h) != ESP_OK) {
        ESP_LOGE(TAG, "NVS unavailable: tokens not kept");
        return;
    }
    /* ABS rotates the refresh token on every refresh: losing the new one loses the session,
     * so commit at once. */
    nvs_set_str(h, "tok_a", t->access);
    nvs_set_str(h, "tok_r", t->refresh);
    if (t->access[0]) {
        nvs_erase_key(h, "wiped"); /* signed in again since the reset */
    }
    if (nvs_commit(h) != ESP_OK) {
        ESP_LOGE(TAG, "tokens not committed");
    }
    nvs_close(h);
}

bool rd_settings_load_account(char *server, size_t server_len, char *username, size_t user_len,
                              char *user_id, size_t id_len)
{
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READONLY, &h) != ESP_OK) {
        server[0] = username[0] = user_id[0] = '\0';
        return false;
    }
    const bool ok = get_str(h, "acc_srv", server, server_len) &&
                    get_str(h, "acc_user", username, user_len);
    get_str(h, "acc_id", user_id, id_len);
    nvs_close(h);
    return ok;
}

void rd_settings_save_account(const char *server, const char *username, const char *user_id)
{
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READWRITE, &h) != ESP_OK) {
        return;
    }
    nvs_set_str(h, "acc_srv", server);
    nvs_set_str(h, "acc_user", username);
    nvs_set_str(h, "acc_id", user_id ? user_id : "");
    nvs_commit(h);
    nvs_close(h);
}

bool rd_settings_load_login(char *server, size_t slen)
{
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READONLY, &h) != ESP_OK) {
        if (slen) server[0] = '\0';
        return false;
    }
    const bool ok = get_str(h, "lg_srv", server, slen);
    nvs_close(h);
    return ok && server[0];
}

static void erase_keys(const char *const *keys, size_t n)
{
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READWRITE, &h) != ESP_OK) {
        return;
    }
    for (size_t i = 0; i < n; i++) {
        nvs_erase_key(h, keys[i]);
    }
    nvs_commit(h);
    nvs_close(h);
}

void rd_settings_save_key(const char *server, const char *key)
{
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READWRITE, &h) != ESP_OK) {
        ESP_LOGE(TAG, "NVS unavailable: key not kept");
        return;
    }
    nvs_set_str(h, "tok_a", key); /* the key is the Bearer token */
    nvs_set_str(h, "lg_srv", server);
    /* leftovers of the old password sign-in, and the account the previous key was checked for */
    static const char *const old[] = {"tok_r", "lg_usr", "lg_pw", "acc_srv", "acc_user", "acc_id"};
    for (size_t i = 0; i < sizeof(old) / sizeof(old[0]); i++) {
        nvs_erase_key(h, old[i]);
    }
    nvs_erase_key(h, "wiped"); /* a key is stored again since the reset */
    if (nvs_commit(h) != ESP_OK) {
        ESP_LOGE(TAG, "key not committed");
    }
    nvs_close(h);
}

void rd_settings_sign_out(void)
{
    static const char *const keys[] = {"acc_srv", "acc_user", "acc_id"};
    erase_keys(keys, sizeof(keys) / sizeof(keys[0]));
    ESP_LOGI(TAG, "account forgotten (the key stays)");
}

void rd_settings_forget_key(void)
{
    static const char *const keys[] = {"tok_a", "tok_r", "lg_srv", "lg_usr", "lg_pw",
                                       "acc_srv", "acc_user", "acc_id"};
    erase_keys(keys, sizeof(keys) / sizeof(keys[0]));
    ESP_LOGI(TAG, "key erased");
}

typedef struct {
    int32_t n;
    rd_wifi_net_t nets[RD_WIFI_SAVED_MAX];
} wifi_blob_t;
_Static_assert(RD_CFG_MAX_WIFI <= RD_WIFI_SAVED_MAX, "wifi_hide uses the same blob");

static int load_nets(const char *key, rd_wifi_net_t *out, int max)
{
    wifi_blob_t b;
    int n = 0;
    if (get_blob(key, &b, sizeof(b)) && b.n > 0) {
        for (int i = 0; i < b.n && i < RD_WIFI_SAVED_MAX && n < max; i++) {
            if (b.nets[i].ssid[0]) {
                out[n] = b.nets[i];
                /* a blob from elsewhere could lack the NULs */
                out[n].ssid[sizeof(out[n].ssid) - 1] = '\0';
                out[n].password[sizeof(out[n].password) - 1] = '\0';
                n++;
            }
        }
    }
    memset(&b, 0, sizeof(b));
    return n;
}

static bool save_nets(const char *key, const rd_wifi_net_t *nets, int n)
{
    wifi_blob_t b;
    memset(&b, 0, sizeof(b));
    b.n = n < 0 ? 0 : n > RD_WIFI_SAVED_MAX ? RD_WIFI_SAVED_MAX : n;
    if (b.n) {
        memcpy(b.nets, nets, (size_t)b.n * sizeof(b.nets[0]));
    }
    const bool ok = set_blob(key, &b, sizeof(b));
    memset(&b, 0, sizeof(b));
    return ok;
}

int rd_settings_load_wifi(rd_wifi_net_t *out, int max)
{
    return load_nets("wifi_saved", out, max);
}

bool rd_settings_save_wifi(const rd_wifi_net_t *nets, int n)
{
    return save_nets("wifi_saved", nets, n);
}

int rd_settings_load_wifi_hidden(rd_wifi_net_t *out, int max)
{
    return load_nets("wifi_hide", out, max);
}

bool rd_settings_save_wifi_hidden(const rd_wifi_net_t *nets, int n)
{
    return save_nets("wifi_hide", nets, n);
}

typedef struct {
    int64_t offset_ms;
    uint8_t known;
} clock_blob_t;

bool rd_settings_load_clock(rd_clock_t *c)
{
    clock_blob_t b;
    if (!get_blob("clock", &b, sizeof(b))) {
        c->offset_ms = 0;
        c->known = false;
        return false;
    }
    c->offset_ms = b.offset_ms;
    c->known = b.known != 0;
    return true;
}

void rd_settings_save_clock(const rd_clock_t *c)
{
    const clock_blob_t b = {.offset_ms = c->offset_ms, .known = c->known};
    set_blob("clock", &b, sizeof(b));
}

void rd_settings_get_str(const char *key, char *out, size_t len)
{
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READONLY, &h) != ESP_OK) {
        if (len) {
            out[0] = '\0';
        }
        return;
    }
    get_str(h, key, out, len);
    nvs_close(h);
}

void rd_settings_set_str(const char *key, const char *value)
{
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READWRITE, &h) != ESP_OK) {
        return;
    }
    char cur[128];
    size_t n = sizeof(cur);
    /* Skip identical writes: every flash write wears the NVS sectors. */
    if (nvs_get_str(h, key, cur, &n) != ESP_OK || strcmp(cur, value ? value : "") != 0) {
        nvs_set_str(h, key, value ? value : "");
        nvs_commit(h);
    }
    nvs_close(h);
}

int rd_settings_get_int(const char *key, int def)
{
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READONLY, &h) != ESP_OK) {
        return def;
    }
    int32_t v = def;
    if (nvs_get_i32(h, key, &v) != ESP_OK) {
        v = def;
    }
    nvs_close(h);
    return (int)v;
}

void rd_settings_set_int(const char *key, int value)
{
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READWRITE, &h) != ESP_OK) {
        return;
    }
    int32_t cur = 0;
    if (nvs_get_i32(h, key, &cur) != ESP_OK || cur != value) {
        nvs_set_i32(h, key, value);
        nvs_commit(h);
    }
    nvs_close(h);
}
