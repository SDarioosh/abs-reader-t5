/* Setup / status screen for what keeps the T5 from the library: no card, a card that isn't
 * FAT, config.json missing or invalid (saying exactly what to put on the card), signing in,
 * a failed sign-in (abs_err_str + the server's detail). Retry runs the start-up flow again. */
#include <stdio.h>
#include <string.h>

#include "gfx.h"
#include "rd_app.h"
#include "rd_sd.h"
#include "rd_settings.h"
#include "ui_layout.h"
#include "ui_screens.h"
#include "ui_widgets.h"

enum { A_RETRY = 1, A_OFFLINE, A_STATUS };

static struct {
    bool signing_in;
    int err;               /* the last sign-in's abs_err_t, 0 = none */
    char detail[160];
} S;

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
        ui_header("abs-reader", "Setup");
        y = ui_paragraph(BIG, y + 10, "Put config.json on the card", 2);
        y = ui_paragraph(TEXT, y + 10,
                         "Create the folder abs-reader on the card and the file abs-reader/config.json "
                         "in it, like this (see README for all options):",
                         4);
        y = draw_example(y + 10);
        y = ui_paragraph(TEXT, y, "Books already on the card: tap Downloaded.", 2);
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
    const char *labels[3] = {"Retry", offline_ok ? "Downloaded" : NULL, "Status"};
    const int ids[3] = {A_RETRY, A_OFFLINE, A_STATUS};
    if (!S.signing_in) {
        ui_button_row(labels, ids, 3);
    }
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
    case A_OFFLINE:
        ui_library_show(true);
        break;
    case A_STATUS:
        ui_status_open();
        break;
    default:
        break;
    }
}

static void setup_job(const rd_job_result_t *r)
{
    if (r->kind != RD_JOB_SIGN_IN || !S.signing_in) {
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
    S.err = 0;
    S.detail[0] = '\0';
    if (ui_top() != &ui_setup_screen) {
        ui_reset(&ui_setup_screen);
    }
    ui_invalidate();
}
