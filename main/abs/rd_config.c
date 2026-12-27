/* config.json parsing (see rd_config.h for the format). Pure C + cJSON. */
#include "rd_config.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "cJSON.h"

static int fail(char *err, size_t err_len, const char *fmt, ...)
{
    if (err && err_len) {
        int n = snprintf(err, err_len, "config.json: ");
        if (n < 0 || (size_t)n >= err_len) n = 0;
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(err + n, err_len - (size_t)n, fmt, ap);
        va_end(ap);
    }
    return -1;
}

/* Copies an optional string member. Returns 1 if absent/null, 0 if copied, -1 on a wrong
 * type or a value too long for the field (a silently cut password or URL would only fail
 * later in a confusing way). */
static int get_str(const cJSON *obj, const char *key, char *dst, size_t dst_len, char *err,
                   size_t err_len, const char *what)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(obj, key);
    if (!v || cJSON_IsNull(v)) return 1;
    if (!cJSON_IsString(v)) return fail(err, err_len, "\"%s\" must be a string", what);
    size_t len = strlen(v->valuestring);
    if (len >= dst_len) return fail(err, err_len, "\"%s\" is too long (max %u characters)", what, (unsigned)(dst_len - 1));
    memcpy(dst, v->valuestring, len + 1);
    return 0;
}

static bool blank(const char *s)
{
    for (; *s; s++) {
        if (*s != ' ' && *s != '\t' && *s != '\r' && *s != '\n') return false;
    }
    return true;
}

static int parse_wifi(const cJSON *w, rd_wifi_net_t *net, char *err, size_t err_len)
{
    if (!cJSON_IsObject(w)) return fail(err, err_len, "each \"wifi\" entry must be {\"ssid\": ..., \"password\": ...}");
    int r = get_str(w, "ssid", net->ssid, sizeof(net->ssid), err, err_len, "wifi ssid");
    if (r < 0) return -1;
    if (r == 1 || !net->ssid[0]) return fail(err, err_len, "a \"wifi\" entry has no \"ssid\"");
    if (get_str(w, "password", net->password, sizeof(net->password), err, err_len, "wifi password") < 0) return -1;
    return 0;
}

int rd_wifilist_add(rd_wifi_net_t *list, int n, int max, const rd_wifi_net_t *net)
{
    int at = -1;
    for (int i = 0; i < n; i++) {
        if (strcmp(list[i].ssid, net->ssid) == 0) {
            at = i;
            break;
        }
    }
    if (at < 0) {
        if (n < max) n++;
        at = n - 1; /* a full list loses its last (oldest) entry to the shift */
    }
    memmove(&list[1], &list[0], (size_t)at * sizeof(*list));
    list[0] = *net;
    return n;
}

int rd_wifilist_remove(rd_wifi_net_t *list, int n, const char *ssid)
{
    for (int i = 0; i < n; i++) {
        if (strcmp(list[i].ssid, ssid) == 0) {
            memmove(&list[i], &list[i + 1], (size_t)(n - i - 1) * sizeof(*list));
            memset(&list[n - 1], 0, sizeof(*list));
            return n - 1;
        }
    }
    return n;
}

static bool same_net(const rd_wifi_net_t *a, const rd_wifi_net_t *b)
{
    return strcmp(a->ssid, b->ssid) == 0 && strcmp(a->password, b->password) == 0;
}

static bool net_in(const rd_wifi_net_t *net, const rd_wifi_net_t *list, int n)
{
    for (int i = 0; i < n; i++) {
        if (same_net(net, &list[i])) {
            return true;
        }
    }
    return false;
}

int rd_wifilist_drop_hidden(rd_wifi_net_t *out, const rd_wifi_net_t *cfg, int ncfg,
                            const rd_wifi_net_t *hidden, int nhidden)
{
    int n = 0;
    for (int i = 0; i < ncfg; i++) {
        if (!net_in(&cfg[i], hidden, nhidden)) {
            rd_wifi_net_t keep = cfg[i]; /* out may be cfg */
            out[n++] = keep;
            memset(&keep, 0, sizeof(keep));
        }
    }
    return n;
}

int rd_wifilist_hide(rd_wifi_net_t *hidden, int nhidden, int max, const rd_wifi_net_t *cfg, int ncfg,
                     const char *ssid)
{
    rd_wifi_net_t old[RD_WIFI_MAX];
    const int nold = nhidden < 0 ? 0 : nhidden > RD_WIFI_MAX ? RD_WIFI_MAX : nhidden;
    memcpy(old, hidden, (size_t)nold * sizeof(old[0]));
    int n = 0;
    /* in the file's order: what the file no longer names goes, so the list never outgrows it */
    for (int i = 0; i < ncfg && n < max; i++) {
        if ((net_in(&cfg[i], old, nold) || strcmp(cfg[i].ssid, ssid) == 0) && !net_in(&cfg[i], hidden, n)) {
            hidden[n++] = cfg[i];
        }
    }
    for (int i = n; i < nhidden; i++) {
        memset(&hidden[i], 0, sizeof(hidden[i]));
    }
    memset(old, 0, sizeof(old));
    return n;
}

int rd_wifilist_unhide(rd_wifi_net_t *hidden, int nhidden, const char *ssid)
{
    int n = nhidden, before;
    do {
        before = n;
        n = rd_wifilist_remove(hidden, n, ssid);
    } while (n != before);
    return n;
}

int rd_wifilist_merge(rd_wifi_net_t *out, int max, const rd_wifi_net_t *first, int nfirst,
                      const rd_wifi_net_t *then, int nthen)
{
    int n = 0;
    for (int i = 0; i < nfirst && n < max; i++) {
        out[n++] = first[i];
    }
    for (int i = 0; i < nthen && n < max; i++) {
        /* The same network twice is dropped; the same name with another password is kept
         * (after the first list's): the router's password changed and only one of the two
         * lists has the new one. The radio tries both, the first list's first. */
        bool dup = false;
        for (int k = 0; k < nfirst && !dup; k++) {
            dup = strcmp(first[k].ssid, then[i].ssid) == 0 &&
                  strcmp(first[k].password, then[i].password) == 0;
        }
        if (!dup) {
            out[n++] = then[i];
        }
    }
    return n;
}

int rd_config_parse(const char *json, rd_config_t *out, char *err, size_t err_len)
{
    memset(out, 0, sizeof(*out));
    if (err && err_len) err[0] = '\0';
    if (!json) return fail(err, err_len, "file is empty");
    cJSON *root = cJSON_Parse(json);
    if (!root) {
        /* Point at the place the parser stopped: the usual mistake is a missing comma. */
        const char *at = cJSON_GetErrorPtr();
        int line = 1;
        for (const char *p = json; at && p < at && *p; p++) {
            if (*p == '\n') line++;
        }
        return fail(err, err_len, "not valid JSON (near line %d)", line);
    }
    int rc = -1;
    if (!cJSON_IsObject(root)) {
        fail(err, err_len, "must be a JSON object { ... }");
        goto done;
    }

    /* "wifi": a list of networks, or one {ssid, password} object for convenience. */
    const cJSON *wifi = cJSON_GetObjectItemCaseSensitive(root, "wifi");
    if (cJSON_IsArray(wifi)) {
        const cJSON *w;
        cJSON_ArrayForEach(w, wifi)
        {
            if (out->nwifi >= RD_CFG_MAX_WIFI) {
                fail(err, err_len, "at most %d \"wifi\" networks", RD_CFG_MAX_WIFI);
                goto done;
            }
            if (parse_wifi(w, &out->wifi[out->nwifi], err, err_len) < 0) goto done;
            out->nwifi++;
        }
    } else if (cJSON_IsObject(wifi)) {
        if (parse_wifi(wifi, &out->wifi[0], err, err_len) < 0) goto done;
        out->nwifi = 1;
    } else if (wifi && !cJSON_IsNull(wifi)) { /* null is absent, as for the other keys */
        fail(err, err_len, "\"wifi\" must be a list of {\"ssid\", \"password\"}");
        goto done;
    }
    /* No "wifi" is fine: networks can be added on the reader (Settings > Wi-Fi). */

    int r = get_str(root, "server", out->server, sizeof(out->server), err, err_len, "server");
    if (r < 0) goto done;
    if (r == 1 || blank(out->server)) {
        fail(err, err_len, "\"server\" is missing");
        goto done;
    }
    /* No username or password here: the reader signs in with an API key that is set over the
     * USB console and kept in NVS only (docs/DESIGN.md "Tokens and credentials"). Old
     * "username", "password" and "keep_password" entries are ignored like any unknown key. */

    const cJSON *console = cJSON_GetObjectItemCaseSensitive(root, "console");
    if (console && !cJSON_IsBool(console) && !cJSON_IsNull(console)) {
        fail(err, err_len, "\"console\" must be true or false");
        goto done;
    }
    out->console = cJSON_IsTrue(console);

    const cJSON *headers = cJSON_GetObjectItemCaseSensitive(root, "headers");
    if (headers && !cJSON_IsNull(headers)) {
        if (!cJSON_IsObject(headers)) {
            fail(err, err_len, "\"headers\" must be an object {\"Name\": \"value\"}");
            goto done;
        }
        const cJSON *h;
        cJSON_ArrayForEach(h, headers)
        {
            if (out->nheaders >= RD_CFG_MAX_HEADERS) {
                fail(err, err_len, "at most %d \"headers\"", RD_CFG_MAX_HEADERS);
                goto done;
            }
            if (!cJSON_IsString(h) || !h->string || !h->string[0]) {
                fail(err, err_len, "header values must be strings");
                goto done;
            }
            if (strlen(h->string) >= sizeof(out->header_name[0]) ||
                strlen(h->valuestring) >= sizeof(out->header_value[0])) {
                fail(err, err_len, "header \"%.40s\" is too long", h->string);
                goto done;
            }
            /* CR/LF in a header would let the value inject other headers. */
            if (strpbrk(h->string, "\r\n:") || strpbrk(h->valuestring, "\r\n")) {
                fail(err, err_len, "header \"%.40s\" has invalid characters", h->string);
                goto done;
            }
            strcpy(out->header_name[out->nheaders], h->string);
            strcpy(out->header_value[out->nheaders], h->valuestring);
            out->nheaders++;
        }
    }

    if (get_str(root, "timezone", out->timezone, sizeof(out->timezone), err, err_len, "timezone") < 0) goto done;
    if (get_str(root, "library", out->library, sizeof(out->library), err, err_len, "library") < 0) goto done;
    if (get_str(root, "update_url", out->update_url, sizeof(out->update_url), err, err_len, "update_url") < 0) goto done;
    if (blank(out->update_url)) {
        out->update_url[0] = '\0';
    } else if (strncmp(out->update_url, "https://", 8) != 0 && strncmp(out->update_url, "http://", 7) != 0) {
        fail(err, err_len, "\"update_url\" must start with https://");
        goto done;
    }
    rc = 0;

done:
    cJSON_Delete(root);
    if (rc != 0) {
        /* Don't leave half a config (with secrets) behind on failure. */
        memset(out, 0, sizeof(*out));
    }
    return rc;
}
