/* Setting the reader up from a phone (docs/DESIGN.md "Setup from a phone"): a small web page
 * on the home network where the person pastes the Audiobookshelf API key (and, without a
 * config.json, the server's address). The setup screen (ui/ui_phone_setup.c) shows the page's
 * address with a one-time code, as text and as a QR code; a phone on the same Wi-Fi opens it.
 *
 * The code is in the address and in the form, so only someone who can see the reader's screen
 * can save a key: other devices on the network get a page that says to scan the code. Ten
 * wrong codes close the form until the setup screen is opened again. The key is checked for
 * shape (rd_setup_form.h), stored with rd_settings_save_key (NVS only, as the USB console's
 * "apikey" does), never echoed back, logged or written to the card, and the page stops taking
 * keys once one is saved.
 *
 * The page is plain HTTP on the local network (the reader has no certificate a phone would
 * trust): the key crosses the home Wi-Fi once, protected by the Wi-Fi's own encryption.
 *
 * The network task starts and stops it (RD_JOB_SETUP_START / RD_JOB_SETUP_STOP, which hold
 * Wi-Fi up in between); the UI task polls rd_setup_http_take_saved(). */
#pragma once

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Start the page (Wi-Fi must be up) with a new code. server: the address config.json names,
 * shown on the page and used for the key when server_fixed; else the page asks for one and
 * offers this one (may be "") to start from. 0, or -1 with a reason in err. */
int rd_setup_http_start(const char *server, bool server_fixed, char *err, size_t err_len);
void rd_setup_http_stop(void);
bool rd_setup_http_running(void);
/* "http://192.168.1.23/?c=AB3DEF" (what the QR code holds) and the code alone. "" if not
 * running. */
void rd_setup_http_url(char *out, size_t len);
void rd_setup_http_code(char *out, size_t len);
/* true once after the page saved a key (the UI then signs in with it). */
bool rd_setup_http_take_saved(void);

#ifdef __cplusplus
}
#endif
