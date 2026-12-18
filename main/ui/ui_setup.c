/* Setup / status screen for what keeps the T5 from the library: no card, a card that isn't
 * FAT, config.json missing or invalid (saying exactly what to put on the card), signing in,
 * a failed sign-in (abs_err_str + the server's detail). Retry runs the start-up flow again. */
#include <stdio.h>
#include <string.h>

#include "esp_timer.h"
#include "gfx.h"
#include "rd_app.h"
#include "rd_sd.h"
#include "rd_settings.h"
#include "ui_layout.h"
#include "ui_screens.h"
#include "ui_widgets.h"

enum { A_RETRY = 1, A_OFFLINE, A_STATUS, A_CANCEL, A_WIFI, A_LOGIN };

/* Wi-Fi (20 s), /status and the login (15 s each) fit well inside this; past it the result
 * is taken as lost and the screen offers Retry. A sign-in that does finish later still
 * counts. */
#define SIGN_IN_WATCHDOG_MS 90000

static struct {
    bool signing_in;
    int err;               /* the last sign-in's abs_err_t, 0 = none */
    char detail[160];
    int64_t since_ms;      /* when signing_in started */
    char l_server[96], l_user[72]; /* the account being typed on the reader */
} S;

static int64_t mono_ms(void)
{
    return esp_timer_get_time() / 1000;
}

/* Stop waiting for the sign-in (Cancel, or the watchdog): the failed state, with Retry. */
static void stop_waiting(int err, const char *detail)
{
    rd_net_cancel();
    S.signing_in = false;
    S.err = err;
    snprintf(S.detail, sizeof(S.detail), "%s", detail);
    ui_invalidate();
}

static const char *const CONFIG_EXAMPLE =
    "{\n"
    "  \"wifi\": [{\"ssid\": \"MyWifi\", \"password\": \"...\"}],\n"
    "  \"server\": \"https://abs.example.com\",\n"
    "  \"username\": \"me\",\n"
    "  \"password\": \"...\"\n"
    "}";

static int draw_example(int y)
{
    /* the JSON in a frame, one line per line */
    const EpdRect box = {MARGIN, y, LIST_W, 7 * LH + 16};
    gfx_frame(box, 0x00);
    char line[96];
    const char *p = CONFIG_EXAMPLE;
    int ly = y + 8 + 22;
    while (*p) {
        const size_t n = strcspn(p, "\n");
        snprintf(line, sizeof(line), "%.*s", (int)n, p);
        gfx_text_fit(TEXT, MARGIN + 12, ly, LIST_W - 24, line, GFX_INK);
        ly += LH;
        p += n + (p[n] == '\n');
    }
    return y + box.height + 20;
}

static void setup_draw(void)
{
    const rd_app_state_t *a = rd_app();
    const rd_sd_state_t sd = rd_sd_state();
    int y = TOP + 36;
    /* The Downloaded tab needs only the card: whatever config.json's state, the books
     * already on it can be read. */
    const bool offline_ok = sd == RD_SD_OK;
    if (sd != RD_SD_OK) {
        ui_header("abs-reader", "microSD card");
        y = ui_paragraph(BIG, y + 10, sd == RD_SD_NOT_FAT ? "Card not readable" : "No microSD card", 2);
        y = ui_paragraph(TEXT, y + 10, rd_sd_state_text(sd), 6);
    } else if (a->cfg_state == RD_CFG_MISSING) {
        ui_header("abs-reader", "Welcome");
        y = ui_paragraph(BIG, y + 10, "Let's set up your reader", 2);
        y = ui_paragraph(TEXT, y + 14, "1.  Tap Wi-Fi and join your home network.", 2);
        y = ui_paragraph(TEXT, y + 6,
                         "2.  Tap Sign in, then type your Audiobookshelf address, username and password.", 3);
        y = ui_paragraph(TEXT, y + 14, "Books already on the card: tap My books.", 2);
    } else if (a->cfg_state == RD_CFG_INVALID) {
        ui_header("abs-reader", "Setup");
        y = ui_paragraph(BIG, y + 10, "config.json has a problem", 2);
        y = ui_paragraph(TEXT_B, y + 10, a->cfg_err, 4);
        y = ui_paragraph(TEXT, y + 10, "It should look like this:", 1);
        y = draw_example(y + 10);
    } else if (S.signing_in) {
        ui_header("abs-reader", a->server);
        y = ui_paragraph(BIG, y + 10, "Signing in\xe2\x80\xa6", 1);
        char t[200];
        snprintf(t, sizeof(t), "As %s. Wi-Fi comes on for this and goes off again after.",
                 a->cfg.username);
        y = ui_paragraph(TEXT, y + 10, t, 3);
    } else {
        ui_header("abs-reader", a->server);
        if (S.err) {
            y = ui_paragraph(BIG, y + 10, "Sign-in failed", 1);
            y = ui_paragraph(TEXT_B, y + 10, abs_err_str((abs_err_t)S.err), 2);
            if (S.detail[0]) {
                y = ui_paragraph(TEXT, y + 6, S.detail, 5);
            }
        } else {
            y = ui_paragraph(BIG, y + 10, "Not signed in", 1);
        }
        if (!a->cfg.password[0]) {
            y = ui_paragraph(TEXT, y + 16,
                             rd_settings_was_reset()
                                 ? "The reader's saved sign-in was lost (its memory was reset), and "
                                   "config.json has no \"password\". Add \"password\" for the user in "
                                   "\"username\" and tap Retry."
                                 : "config.json has no \"password\" (\"keep_password\": false removes it "
                                   "after a sign-in). Add \"password\" for the user in \"username\" and "
                                   "tap Retry.",
                             5);
        }
        (void)y;
    }
    const bool welcome = sd == RD_SD_OK && a->cfg_state == RD_CFG_MISSING;
    const char *labels[3] = {"Retry", offline_ok ? "My books" : NULL, "Settings"};
    int ids[3] = {A_RETRY, A_OFFLINE, A_STATUS};
    if (welcome) {
        labels[0] = "Wi-Fi";
        labels[1] = "Sign in";
        labels[2] = "My books";
        ids[0] = A_WIFI;
        ids[1] = A_LOGIN;
        ids[2] = A_OFFLINE;
    }
    if (!S.signing_in) {
        ui_button_row(labels, ids, 3);
    } else if (a->cfg_state == RD_CFG_OK && sd == RD_SD_OK) {
        const char *cl[3] = {NULL, "Cancel", NULL};
        const int ci[3] = {0, A_CANCEL, 0};
        ui_button_row(cl, ci, 3);
    }
}

static void pass_done(const char *text, void *ctx)
{
    (void)ctx;
    if (text) {
        rd_settings_save_login(S.l_server, S.l_user, text);
        rd_app_write_config(S.l_server, S.l_user, text); /* a copy on the card, so no PC is needed */
        ui_flow_start(false);
    }
    memset(S.l_server, 0, sizeof(S.l_server));
    memset(S.l_user, 0, sizeof(S.l_user));
}

static void user_done(const char *text, void *ctx)
{
    (void)ctx;
    if (!text) {
        return;
    }
    snprintf(S.l_user, sizeof(S.l_user), "%s", text);
    ui_text_input("Password", "The password for your Audiobookshelf account. Tap Show to check it.", "", true, 71,
                  false, pass_done, NULL);
}

static void server_done(const char *text, void *ctx)
{
    (void)ctx;
    if (!text) {
        return;
    }
    snprintf(S.l_server, sizeof(S.l_server), "%s", text);
    ui_text_input("Username", "Your Audiobookshelf username.", "", false, 63, false, user_done, NULL);
}

static void setup_hit(int id, int arg, bool lng)
{
    (void)arg;
    (void)lng;
    switch (id) {
    case A_RETRY:
        S.err = 0;
        S.detail[0] = '\0';
        rd_sd_unmount(); /* a card swapped meanwhile is mounted afresh */
        ui_flow_start(false);
        break;
    case A_WIFI:
        ui_wifi_open();
        break;
    case A_LOGIN:
        ui_text_input("Server address", "The web address of your Audiobookshelf, like https://abs.example.com", "https://",
                      false, 71, false, server_done, NULL);
        break;
    case A_OFFLINE:
        ui_library_show(true);
        break;
    case A_STATUS:
        ui_status_open();
        break;
    case A_CANCEL:
        if (S.signing_in) {
            stop_waiting(ABS_ERR_CANCELLED, "Sign-in stopped. Tap Retry to try again.");
        }
        break;
    default:
        break;
    }
}

static void setup_tick(void)
{
    if (S.signing_in && mono_ms() - S.since_ms > SIGN_IN_WATCHDOG_MS) {
        stop_waiting(ABS_ERR_NETWORK, "Signing in took too long. Check that the Wi-Fi and the "
                                      "server are working, then tap Retry.");
    }
}

static void setup_job(const rd_job_result_t *r)
{
    if (r->kind != RD_JOB_SIGN_IN) {
        return;
    }
    if (!S.signing_in) {
        /* late, after Cancel or the watchdog: a success still signs in */
        if (r->err == ABS_OK && S.err && ui_top() == &ui_setup_screen) {
            S.err = 0;
            ui_flow_signed_in();
        }
        return;
    }
    S.signing_in = false;
    if (r->err == ABS_OK) {
        ui_flow_signed_in();
        return;
    }
    S.err = r->err;
    snprintf(S.detail, sizeof(S.detail), "%s", r->detail);
    ui_invalidate();
}

const ui_screen_t ui_setup_screen = {
    .name = "setup",
    .draw = setup_draw,
    .on_hit = setup_hit,
    .on_job = setup_job,
    .on_tick = setup_tick,
};

void ui_setup_show(void)
{
    S.signing_in = false;
    if (ui_top() != &ui_setup_screen) {
        ui_reset(&ui_setup_screen);
    }
    ui_invalidate();
}

void ui_setup_signing_in(void)
{
    S.signing_in = true;
    S.since_ms = mono_ms();
    S.err = 0;
    S.detail[0] = '\0';
    if (ui_top() != &ui_setup_screen) {
        ui_reset(&ui_setup_screen);
    }
    ui_invalidate();
}
