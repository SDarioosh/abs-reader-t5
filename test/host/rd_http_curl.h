/* libcurl implementation of rd_http_ops_t, for host tools (tools/abs_live_test). */
#pragma once

#include "rd_http.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Fills ops with the curl transport. ca_file: optional CA bundle path (NULL = system). */
void rd_http_curl_init(rd_http_ops_t *ops, const char *ca_file);

#ifdef __cplusplus
}
#endif
