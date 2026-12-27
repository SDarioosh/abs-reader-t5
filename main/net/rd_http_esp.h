/* rd_http_ops_t (rd_http.h) on esp_http_client: HTTPS checked against the ESP-IDF
 * certificate bundle, or against /sdcard/abs-reader/ca.pem alone when that file exists (a
 * self-signed or private-CA server); plain http:// for a LAN server. Redirects are followed
 * by hand (at most 5), dropping the request's own headers (tokens, Cloudflare Access) when
 * the redirect leaves the host. The Date header of every response is captured for the
 * server clock. Tokens and request headers are never logged. */
#pragma once

#include <stdbool.h>

#include "rd_http.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Load ca_pem_path if it exists (after the SD card is mounted; call again to reload). */
void rd_http_esp_init(const char *ca_pem_path);
bool rd_http_esp_custom_ca(void);
/* ca.pem's text when loaded, else NULL (the bundle): for other HTTPS clients (rd_ota.c). */
const char *rd_http_esp_ca_pem(void);
const rd_http_ops_t *rd_http_esp_ops(void);
/* Requests in a row to one server share a connection. End it: at the end of each job and
 * before the radio goes. Network task only, like the requests. */
void rd_http_esp_close(void);

#ifdef __cplusplus
}
#endif
