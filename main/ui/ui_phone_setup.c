/* Set up from a phone: the reader turns Wi-Fi on, starts the setup page (app/rd_setup_http.c)
 * and shows its address and one-time code, as text and as a QR code. On the phone the person
 * pastes the Audiobookshelf API key (and the server's address when there is no config.json);
 * once the page has saved it, this screen signs in with it as Retry would. Leaving the screen
 * stops the page and lets Wi-Fi go.
 *
 *   starting  Wi-Fi is coming up and the page starting
 *   ready     the address, the QR code and the code; waits for the phone
 *   no_wifi   the reader knows no network: join one first (Wi-Fi), then it starts by itself
 *   failed    Wi-Fi or the page didn't start: why, with Try again and Wi-Fi */
#include <stdio.h>
#include <string.h>

#include "gfx.h"
#include "qrcodegen.h"
#include "rd_app.h"
#include "rd_sd.h"
#include "rd_setup_form.h"
#include "rd_setup_http.h"
#include "rd_wifi.h"
#include "ui_layout.h"
#include "ui_screens.h"
#include "ui_widgets.h"

enum { A_AGAIN = 1, A_WIFI, A_CANCEL };
typedef enum { M_STARTING, M_READY, M_NO_WIFI, M_FAILED } phone_mode_t;

static struct {
    phone_mode_t mode;
    uint32_t tag;     /* the SETUP_START whose result counts */
    bool page_up;     /* a SETUP_START was sent and no SETUP_STOP since */
    char detail[160]; /* why it failed */
    char url[64];
    char code[RD_SETUP_CODE_LEN + 1];
    uint8_t qr[qrcodegen_BUFFER_LEN_FOR_VERSION(4)];
    bool have_qr;
} PS;

extern const ui_screen_t ui_phone_setup_screen;

static void start_page(void)
{
    rd_wifi_net_t nets[RD_WIFI_MAX];
    const int n = rd_app_wifi_networks(nets, RD_WIFI_MAX);
    memset(nets, 0, sizeof(nets));
    if (n == 0) {
        PS.mode = M_NO_WIFI;
        ui_invalidate();
        return;
    }
    const rd_app_state_t *a = rd_app();
    rd_job_t j = {.kind = RD_JOB_SETUP_START, .tag = ++PS.tag};
    /* config.json names the server: the page asks only for the key (the file's server wins
     * at sign-in anyway) */
    j.flag = a->cfg_state == RD_CFG_OK && rd_sd_state() == RD_SD_OK && rd_fs_exists(RD_SD_CONFIG);
    PS.mode = M_STARTING;
    PS.have_qr = false;
    if (rd_net_submit(&j)) {
        PS.page_up = true;
    } else {
        PS.mode = M_FAILED;
        snprintf(PS.detail, sizeof(PS.detail), "The reader is busy. Wait a moment and try again.");
    }
    ui_invalidate();
}

static void stop_page(void)
{
    if (PS.page_up) {
        const rd_job_t j = {.kind = RD_JOB_SETUP_STOP};
        PS.page_up = !rd_net_submit(&j); /* a full queue: the next leave tries again */
    }
    PS.tag++; /* a late SETUP_START result no longer counts */
    memset(PS.code, 0, sizeof(PS.code));
    memset(PS.url, 0, sizeof(PS.url));
}

/* The QR code, `px` pixels a module, with its four-module quiet zone, centred at cy. Returns
 * the y below it. */
static int draw_qr(int cy, int px)
{
    const int size = qrcodegen_getSize(PS.qr);
    const int full = (size + 8) * px;
    const int x0 = (W - full) / 2, y0 = cy - full / 2;
    gfx_fill((EpdRect){x0, y0, full, full}, 0xFF); /* white quiet zone */
    for (int y = 0; y < size; y++) {
        for (int x = 0; x < size; x++) {
            if (qrcodegen_getModule(PS.qr, x, y)) {
                gfx_fill((EpdRect){x0 + (x + 4) * px, y0 + (y + 4) * px, px, px}, GFX_INK);
            }
        }
    }
    return y0 + full;
}

static void draw_ready(void)
{
    int y = ui_paragraph(TEXT, TOP + 30, "1.  Connect your phone to the same Wi-Fi as the reader.", 2);
    y = ui_paragraph(TEXT, y + 8, "2.  Point the phone's camera at this code and open the link:", 2);
    if (PS.have_qr) {
        const int size = qrcodegen_getSize(PS.qr);
        int px = 260 / (size + 8);
        if (px > 9) px = 9;
        if (px < 3) px = 3;
        y = draw_qr(y + 10 + (size + 8) * px / 2, px);
    }
    y = ui_paragraph(TEXT, y + 26, "Or type this address in the phone's browser:", 1);
    gfx_text_fit(TEXT_B, MARGIN, y + 8, LIST_W, PS.url, GFX_INK);
    y += 8 + LH;
    y = ui_paragraph(TEXT, y + 14,
                     "3.  Paste the API key from Audiobookshelf on that page and tap Save. The reader "
                     "signs in by itself.",
                     3);
    (void)y;
}

static void phone_draw(void)
{
    ui_header("Phone setup", PS.mode == M_READY ? "Waiting for your phone" : NULL);
    int y = TOP + 70;
    const char *labels[3] = {NULL, NULL, NULL};
    int ids[3] = {0, 0, 0};
    switch (PS.mode) {
    case M_STARTING:
        y = ui_paragraph(BIG, y, "Starting\xe2\x80\xa6", 1);
        ui_paragraph(TEXT, y + 14, "Joining your Wi-Fi and starting the setup page. This takes a few seconds.", 3);
        labels[1] = "Cancel";
        ids[1] = A_CANCEL;
        break;
    case M_READY:
        draw_ready();
        labels[1] = "Cancel";
        ids[1] = A_CANCEL;
        break;
    case M_NO_WIFI:
        y = ui_paragraph(BIG, y, "Join your Wi-Fi first", 2);
        ui_paragraph(TEXT, y + 14,
                     "The phone reaches the reader over your home network. Tap Wi-Fi and join it; "
                     "the setup page starts as soon as you come back.",
                     4);
        labels[0] = "Wi-Fi";
        ids[0] = A_WIFI;
        labels[2] = "Cancel";
        ids[2] = A_CANCEL;
        break;
    case M_FAILED:
        y = ui_paragraph(BIG, y, "The setup page didn't start", 2);
        y = ui_paragraph(TEXT_B, y + 14, PS.detail, 4);
        ui_paragraph(TEXT, y + 14, "Check that the Wi-Fi is working, then tap Try again.", 2);
        labels[0] = "Try again";
        ids[0] = A_AGAIN;
        labels[1] = "Wi-Fi";
        ids[1] = A_WIFI;
        labels[2] = "Cancel";
        ids[2] = A_CANCEL;
        break;
    }
    ui_button_row(labels, ids, 3);
}

static void phone_hit(int id, int arg, bool lng)
{
    (void)arg;
    (void)lng;
    switch (id) {
    case A_AGAIN:
        start_page();
        break;
    case A_WIFI:
        stop_page();
        PS.mode = M_NO_WIFI; /* coming back starts the page again */
        ui_wifi_open();
        break;
    case A_CANCEL:
        ui_go_back();
        break;
    default:
        break;
    }
}

static void phone_enter(void)
{
    /* back from Wi-Fi: try again with the network just added */
    if (PS.mode == M_NO_WIFI) {
        start_page();
    }
}

static void phone_leave(void)
{
    stop_page();
}

static void phone_job(const rd_job_result_t *r)
{
    if (r->kind != RD_JOB_SETUP_START || r->tag != PS.tag) {
        return;
    }
    if (r->err != ABS_OK) {
        PS.mode = M_FAILED;
        snprintf(PS.detail, sizeof(PS.detail), "%s", r->detail[0] ? r->detail : abs_err_str((abs_err_t)r->err));
        ui_invalidate();
        return;
    }
    rd_setup_http_url(PS.url, sizeof(PS.url));
    rd_setup_http_code(PS.code, sizeof(PS.code));
    uint8_t tmp[qrcodegen_BUFFER_LEN_FOR_VERSION(4)];
    PS.have_qr = PS.url[0] && qrcodegen_encodeText(PS.url, tmp, PS.qr, qrcodegen_Ecc_MEDIUM, 1, 4,
                                                   qrcodegen_Mask_AUTO, true);
    PS.mode = PS.url[0] ? M_READY : M_FAILED;
    if (!PS.url[0]) {
        snprintf(PS.detail, sizeof(PS.detail), "The setup page stopped.");
    }
    ui_invalidate_clean(); /* a crisp QR code: one flash */
}

static void phone_tick(void)
{
    if (PS.mode == M_READY && rd_setup_http_take_saved()) {
        ui_toast("Key saved. Signing in\xe2\x80\xa6");
        /* Stop the page before the sign-in is queued: its web server takes internal RAM that
         * the HTTPS connection needs. */
        stop_page();
        /* as Retry: reads the key and the server again, signs in, then the library */
        ui_flow_start(false);
    }
}

const ui_screen_t ui_phone_setup_screen = {
    .name = "phone setup",
    .enter = phone_enter,
    .leave = phone_leave,
    .draw = phone_draw,
    .on_hit = phone_hit,
    .on_job = phone_job,
    .on_tick = phone_tick,
};

void ui_phone_setup_open(void)
{
    const uint32_t tag = PS.tag; /* stays counting up: an old screen's late result doesn't count */
    memset(&PS, 0, sizeof(PS));
    PS.tag = tag;
    ui_push(&ui_phone_setup_screen);
    start_page();
}
