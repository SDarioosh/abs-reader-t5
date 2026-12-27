/* See rd_setup_http.h. */
#include "rd_setup_http.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_random.h"
#include "freertos/FreeRTOS.h"
#include "rd_app.h"
#include "rd_settings.h"
#include "rd_setup_form.h"

static const char *TAG = "setup-http";

#define BODY_MAX 4096 /* server (255) and key (1023), %-encoded at worst three times over */
#define MAX_BAD_CODES 10

static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static httpd_handle_t s_httpd;
static char s_code[RD_SETUP_CODE_LEN + 1];
static char s_url[64];
static char s_server[ABS_URL_LEN];
static bool s_server_fixed;
static int s_bad;            /* wrong codes since start */
static volatile bool s_done; /* a key was saved: the form is closed */
static volatile bool s_saved_flag;

static uint32_t rnd(void)
{
    return esp_random();
}

/* ---- the page ---- */

static const char HEAD[] =
    "<!doctype html><html lang=en><head><meta charset=utf-8>"
    "<meta name=viewport content=\"width=device-width,initial-scale=1\">"
    "<title>Set up your reader</title><style>"
    "body{font:17px/1.45 system-ui,sans-serif;margin:0 auto;max-width:34em;padding:1em 1.2em;color:#111}"
    "h1{font-size:1.4em;margin:.4em 0 .6em}label{display:block;font-weight:600;margin:1.1em 0 .3em}"
    "input,textarea{box-sizing:border-box;width:100%;font:inherit;padding:.6em;border:1px solid #888;border-radius:6px}"
    "textarea{height:7em;font-family:ui-monospace,monospace;font-size:.85em;word-break:break-all}"
    "button{margin-top:1.4em;width:100%;font:inherit;font-weight:600;padding:.8em;border:0;border-radius:6px;background:#111;color:#fff}"
    ".err{background:#fde8e8;border-left:4px solid #b00;padding:.6em .8em;margin:1em 0}"
    ".ok{background:#e6f4ea;border-left:4px solid #186a3b;padding:.6em .8em;margin:1em 0}"
    ".note{color:#444;font-size:.92em}code{word-break:break-all}"
    "</style></head><body>";
static const char TAIL[] = "</body></html>";

static void set_headers(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_set_hdr(req, "Referrer-Policy", "no-referrer");
    httpd_resp_set_hdr(req, "X-Frame-Options", "DENY");
    httpd_resp_set_hdr(req, "Content-Security-Policy",
                       "default-src 'none'; style-src 'unsafe-inline'; form-action 'self'; frame-ancestors 'none'");
}

/* An empty chunk is how HTTP ends a chunked response, so an empty string (no server address yet)
 * must not be sent: it would cut the page off there. */
static void chunk(httpd_req_t *req, const char *s)
{
    if (s[0]) {
        httpd_resp_sendstr_chunk(req, s);
    }
}

/* A page with one message (no form). */
static esp_err_t send_message(httpd_req_t *req, const char *status, const char *title, const char *cls,
                              const char *text)
{
    httpd_resp_set_status(req, status);
    set_headers(req);
    chunk(req, HEAD);
    chunk(req, "<h1>");
    chunk(req, title);
    chunk(req, "</h1><p class=");
    chunk(req, cls);
    chunk(req, ">");
    chunk(req, text);
    chunk(req, "</p>");
    chunk(req, TAIL);
    return httpd_resp_sendstr_chunk(req, NULL);
}

/* The form, with an error above it (or none) and the server address the person typed. */
static esp_err_t send_form(httpd_req_t *req, const char *error, const char *server_typed)
{
    char esc[ABS_URL_LEN * 6];
    set_headers(req);
    chunk(req, HEAD);
    chunk(req, "<h1>Set up your reader</h1>");
    if (error) {
        chunk(req, "<p class=err>");
        rd_html_escape(error, esc, sizeof(esc));
        chunk(req, esc);
        chunk(req, "</p>");
    }
    chunk(req, "<form method=post action=/save autocomplete=off>"
               "<input type=hidden name=c value=\"");
    chunk(req, s_code);
    chunk(req, "\">");
    if (s_server_fixed) {
        chunk(req, "<p class=note>Server, from the card's config.json:<br><code>");
        rd_html_escape(s_server, esc, sizeof(esc));
        chunk(req, esc);
        chunk(req, "</code></p>");
    } else {
        chunk(req, "<label for=s>Audiobookshelf server</label>"
                   "<input id=s name=server inputmode=url autocapitalize=off autocorrect=off spellcheck=false "
                   "placeholder=\"https://abs.example.com\" required value=\"");
        rd_html_escape(server_typed ? server_typed : s_server, esc, sizeof(esc));
        chunk(req, esc);
        chunk(req, "\"><p class=note>The address you open Audiobookshelf at in a browser.</p>");
    }
    chunk(req, "<label for=k>API key</label>"
               "<textarea id=k name=key autocapitalize=off autocorrect=off spellcheck=false required></textarea>"
               "<p class=note>In Audiobookshelf an admin makes it under <b>Settings &gt; API Keys</b>: "
               "pick the user who will read on this device and <b>no expiry</b>, then copy the key "
               "and paste it here. It is kept on the reader only.</p>"
               "<button type=submit>Save</button></form>");
    chunk(req, TAIL);
    return httpd_resp_sendstr_chunk(req, NULL);
}

static bool closed(void)
{
    bool c;
    portENTER_CRITICAL(&s_mux);
    c = s_done || s_bad >= MAX_BAD_CODES;
    portEXIT_CRITICAL(&s_mux);
    return c;
}

static esp_err_t send_closed(httpd_req_t *req)
{
    if (s_done) {
        return send_message(req, "200 OK", "Your reader is set up", "ok",
                            "The key is saved. Look at the reader: it is signing in now. You can close this page.");
    }
    return send_message(req, "429 Too Many Requests", "Setup closed", "err",
                        "Too many wrong codes. On the reader, go back and open phone setup again for a new code.");
}

static esp_err_t get_root(httpd_req_t *req)
{
    rd_app_activity(); /* someone is setting the reader up: it stays awake */
    if (closed()) {
        return send_closed(req);
    }
    char q[64] = "", c[16] = "";
    if (httpd_req_get_url_query_str(req, q, sizeof(q)) == ESP_OK) {
        rd_form_get(q, "c", c, sizeof(c));
    }
    if (!rd_setup_code_eq(c, s_code)) {
        return send_message(req, "200 OK", "Set up your reader", "note",
                            "Scan the code on the reader's screen with your phone's camera, or type the whole "
                            "address the reader shows, with its code.");
    }
    return send_form(req, NULL, NULL);
}

static esp_err_t post_save(httpd_req_t *req)
{
    rd_app_activity();
    if (closed()) {
        return send_closed(req);
    }
    if (req->content_len <= 0 || req->content_len >= BODY_MAX) {
        return send_message(req, "413 Content Too Large", "Set up your reader", "err",
                            "That was too much to be a server address and a key. Go back and try again.");
    }
    char *body = calloc(1, BODY_MAX);
    char *key = calloc(1, ABS_TOKEN_LEN + 1);
    char *typed = calloc(1, ABS_URL_LEN);
    char *srv = calloc(1, ABS_URL_LEN);
    esp_err_t ret = ESP_FAIL;
    if (!body || !key || !typed || !srv) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "out of memory");
        goto out;
    }
    size_t got = 0;
    int waits = 0;
    while (got < req->content_len) {
        const int n = httpd_req_recv(req, body + got, req->content_len - got);
        if (n == HTTPD_SOCK_ERR_TIMEOUT && ++waits < 3) { /* a phone that left mustn't hold httpd_stop */
            continue;
        }
        if (n <= 0) {
            goto out; /* the connection went away */
        }
        got += (size_t)n;
    }
    char c[16] = "";
    rd_form_get(body, "c", c, sizeof(c));
    if (!rd_setup_code_eq(c, s_code)) {
        portENTER_CRITICAL(&s_mux);
        s_bad++;
        portEXIT_CRITICAL(&s_mux);
        ESP_LOGW(TAG, "wrong setup code (%d)", s_bad);
        ret = closed() ? send_closed(req)
                       : send_message(req, "403 Forbidden", "Set up your reader", "err",
                                      "This page's code doesn't match the reader. Scan the code on the "
                                      "reader's screen again.");
        goto out;
    }
    const char *problem = NULL;
    if (s_server_fixed) {
        snprintf(srv, ABS_URL_LEN, "%s", s_server);
    } else if (!rd_form_get(body, "server", typed, ABS_URL_LEN)) {
        problem = "The server address is missing or too long.";
    } else {
        problem = rd_server_problem(typed, srv, ABS_URL_LEN);
    }
    if (!problem) {
        if (!rd_form_get(body, "key", key, ABS_TOKEN_LEN + 1)) {
            problem = "The key is missing or too long for the reader.";
        } else {
            problem = rd_apikey_problem(rd_setup_trim(key), ABS_TOKEN_LEN);
        }
    }
    if (problem) {
        ret = send_form(req, problem, typed); /* the key is never sent back */
        goto out;
    }
    rd_settings_save_key(srv, key);
    portENTER_CRITICAL(&s_mux);
    s_done = true;
    s_saved_flag = true;
    portEXIT_CRITICAL(&s_mux);
    ESP_LOGI(TAG, "key saved from the setup page for %s", srv);
    ret = send_closed(req);
out:
    if (body) memset(body, 0, BODY_MAX);
    if (key) memset(key, 0, ABS_TOKEN_LEN + 1);
    free(body);
    free(key);
    free(typed);
    free(srv);
    return ret;
}

/* Anything else (a phone asking for /favicon.ico, captive-portal probes): 404, no page. */
static esp_err_t not_found(httpd_req_t *req, httpd_err_code_t err)
{
    (void)err;
    httpd_resp_set_status(req, "404 Not Found");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_send(req, NULL, 0);
    return ESP_OK;
}

/* ---- start, stop ---- */

int rd_setup_http_start(const char *server, bool server_fixed, char *err, size_t err_len)
{
    rd_setup_http_stop();
    esp_netif_t *netif = esp_netif_get_default_netif();
    esp_netif_ip_info_t ip = {0};
    if (!netif || esp_netif_get_ip_info(netif, &ip) != ESP_OK || ip.ip.addr == 0) {
        snprintf(err, err_len, "The reader has no network address yet.");
        return -1;
    }
    portENTER_CRITICAL(&s_mux);
    s_bad = 0;
    s_done = false;
    s_saved_flag = false;
    portEXIT_CRITICAL(&s_mux);
    rd_setup_code_make(rnd, s_code);
    snprintf(s_server, sizeof(s_server), "%s", server ? server : "");
    s_server_fixed = server_fixed && s_server[0];
    snprintf(s_url, sizeof(s_url), "http://" IPSTR "/?c=%s", IP2STR(&ip.ip), s_code);

    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.stack_size = 6144;
    cfg.max_open_sockets = 3;
    cfg.max_uri_handlers = 4;
    cfg.lru_purge_enable = true;
    cfg.core_id = 1;
    const esp_err_t e = httpd_start(&s_httpd, &cfg);
    if (e != ESP_OK) {
        s_httpd = NULL;
        s_url[0] = '\0';
        snprintf(err, err_len, "The setup page didn't start (%s).", esp_err_to_name(e));
        return -1;
    }
    const httpd_uri_t root = {.uri = "/", .method = HTTP_GET, .handler = get_root};
    const httpd_uri_t save = {.uri = "/save", .method = HTTP_POST, .handler = post_save};
    httpd_register_uri_handler(s_httpd, &root);
    httpd_register_uri_handler(s_httpd, &save);
    httpd_register_err_handler(s_httpd, HTTPD_404_NOT_FOUND, not_found);
    ESP_LOGI(TAG, "setup page up at http://" IPSTR "/", IP2STR(&ip.ip)); /* the code stays off the log */
    return 0;
}

void rd_setup_http_stop(void)
{
    if (s_httpd) {
        httpd_stop(s_httpd);
        s_httpd = NULL;
        ESP_LOGI(TAG, "setup page stopped");
    }
    s_url[0] = '\0';
    memset(s_code, 0, sizeof(s_code));
}

bool rd_setup_http_running(void)
{
    return s_httpd != NULL;
}

void rd_setup_http_url(char *out, size_t len)
{
    portENTER_CRITICAL(&s_mux);
    snprintf(out, len, "%s", s_httpd ? s_url : "");
    portEXIT_CRITICAL(&s_mux);
}

void rd_setup_http_code(char *out, size_t len)
{
    portENTER_CRITICAL(&s_mux);
    snprintf(out, len, "%s", s_httpd ? s_code : "");
    portEXIT_CRITICAL(&s_mux);
}

bool rd_setup_http_take_saved(void)
{
    bool v;
    portENTER_CRITICAL(&s_mux);
    v = s_saved_flag;
    s_saved_flag = false;
    portEXIT_CRITICAL(&s_mux);
    return v;
}
