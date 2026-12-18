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

int rd_wifilist_merge(rd_wifi_net_t *out, int max, const rd_wifi_net_t *first, int nfirst,
                      const rd_wifi_net_t *then, int nthen)
{
    int n = 0;
    for (int i = 0; i < nfirst && n < max; i++) {
        out[n++] = first[i];
    }
    for (int i = 0; i < nthen && n < max; i++) {
        bool dup = false;
        for (int k = 0; k < nfirst && !dup; k++) {
            dup = strcmp(first[k].ssid, then[i].ssid) == 0;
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
    } else if (wifi) {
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
    r = get_str(root, "username", out->username, sizeof(out->username), err, err_len, "username");
    if (r < 0) goto done;
    if (r == 1 || !out->username[0]) {
        fail(err, err_len, "\"username\" is missing");
        goto done;
    }
    /* The password may be gone after the first login (the tokens are in NVS by then). */
    if (get_str(root, "password", out->password, sizeof(out->password), err, err_len, "password") < 0) goto done;

    const cJSON *keep = cJSON_GetObjectItemCaseSensitive(root, "keep_password");
    if (keep && !cJSON_IsBool(keep) && !cJSON_IsNull(keep)) {
        fail(err, err_len, "\"keep_password\" must be true or false");
        goto done;
    }
    /* Kept unless the owner asks otherwise: with the password gone, a lost session (server
     * reset, NVS wiped, token revoked) can only be fixed with a PC. */
    out->keep_password = !cJSON_IsFalse(keep);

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

char *rd_config_strip_password(const char *json)
{
    if (!json) return NULL;
    cJSON *root = cJSON_Parse(json);
    if (!cJSON_IsObject(root)) {
        cJSON_Delete(root);
        return NULL;
    }
    /* Top level only: the Wi-Fi passwords inside "wifi" stay (the device needs them). */
    cJSON_DeleteItemFromObjectCaseSensitive(root, "password");
    char *text = cJSON_Print(root);
    cJSON_Delete(root);
    return text;
}
