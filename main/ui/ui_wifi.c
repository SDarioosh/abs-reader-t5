/* Settings > Wi-Fi: the networks the reader knows, and adding one without a computer.
 *
 *   list      the networks added here (tap one to forget it), those config.json names, and
 *             "Add a network"
 *   scanning  the network task listens for networks (a few seconds)
 *   pick      what it heard, strongest first; Rescan; Other... for a hidden network
 *   testing   joins the chosen network once with the password just typed, so a typo is found
 *             now and not on the next sync; the result decides what is kept
 *
 * A network that joined is saved in NVS (rd_settings_save_wifi), newest first, and handed to
 * the radio at once. One that didn't can still be saved (it may just be out of reach).
 * Passwords live in NVS and in the radio's list only; nothing is written to the card or the
 * log. config.json's networks stay what they were (the file is the owner's, not rewritten). */
#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "gfx.h"
#include "rd_app.h"
#include "rd_wifi.h"
#include "ui_layout.h"
#include "ui_screens.h"
#include "ui_widgets.h"

static const char *TAG = "ui-wifi";

enum { A_ADD = 1, A_NET, A_CFGNET, A_PICK, A_RESCAN, A_OTHER };
typedef enum { M_LIST, M_SCANNING, M_PICK, M_TESTING } wifi_mode_t;

#define PICK_ROWS 7

static struct {
    wifi_mode_t mode;
    rd_wifi_net_t saved[RD_WIFI_SAVED_MAX];
    int nsaved;
    rd_wifi_ap_t aps[RD_WIFI_SCAN_MAX];
    int nap;
    char scan_err[160];
    rd_wifi_net_t pend; /* the network being added */
    bool pend_secured;  /* picked from the list as password-protected */
    bool pend_hidden;   /* typed in by name: it may well have no password */
    uint32_t tag;       /* the job whose result counts */
    char forget[33];
} WS;

extern const ui_screen_t ui_wifi_screen;

static void reload(void)
{
    WS.nsaved = rd_settings_load_wifi(WS.saved, RD_WIFI_SAVED_MAX);
}

static bool in_config(const char *ssid)
{
    const rd_app_state_t *a = rd_app();
    for (int i = 0; i < a->cfg.nwifi; i++) {
        if (strcmp(a->cfg.wifi[i].ssid, ssid) == 0) {
            return true;
        }
    }
    return false;
}

static bool is_saved(const char *ssid)
{
    for (int i = 0; i < WS.nsaved; i++) {
        if (strcmp(WS.saved[i].ssid, ssid) == 0) {
            return true;
        }
    }
    return false;
}

/* ---- drawing ---- */

static void draw_list(void)
{
    const rd_app_state_t *a = rd_app();
    char sub[96];
    rd_wifi_describe(sub, sizeof(sub));
    ui_header("Wi-Fi", sub);
    int y = TOP + 4;
    int rows = 0;
    for (int i = 0; i < WS.nsaved; i++) {
        y = ui_list_row(y, WS.saved[i].ssid, NULL, A_NET, i);
        rows++;
    }
    for (int i = 0; i < a->cfg.nwifi; i++) {
        if (!is_saved(a->cfg.wifi[i].ssid)) {
            y = ui_list_row(y, a->cfg.wifi[i].ssid, "config.json", A_CFGNET, i);
            rows++;
        }
    }
    y = ui_list_row(y, "Add a network", NULL, A_ADD, 0);
    if (y + 100 < LIST_BOTTOM) {
        if (rows == 0) {
            ui_paragraph(TEXT, y + 40,
                         "The reader knows no network yet. Add yours so it can reach your server.", 3);
        } else {
            ui_paragraph(TEXT, y + 40,
                         "The reader joins the strongest of these in range, and only when it needs "
                         "the server. Tap a network to forget it.",
                         4);
        }
    }
}

static const char *signal_word(int rssi)
{
    return rssi >= -55 ? "Strong" : rssi >= -70 ? "Good" : "Weak";
}

static void draw_pick(void)
{
    ui_header("Choose a network", NULL);
    int y = TOP + 4;
    const int shown = WS.nap < PICK_ROWS ? WS.nap : PICK_ROWS;
    for (int i = 0; i < shown; i++) {
        char v[24];
        snprintf(v, sizeof(v), "%s%s", signal_word(WS.aps[i].rssi), WS.aps[i].open ? ", open" : "");
        y = ui_list_row(y, WS.aps[i].ssid, v, A_PICK, i);
    }
    if (WS.scan_err[0]) {
        y = ui_paragraph(TEXT_B, y + 40, WS.scan_err, 3);
    } else if (WS.nap == 0) {
        y = ui_paragraph(BIG, y + 50, "No network heard", 1);
        ui_paragraph(TEXT, y + 14,
                     "Move closer to the router and tap Rescan. This reader only hears 2.4 GHz "
                     "networks. A hidden network: tap Other.",
                     5);
    }
    const char *labels[3] = {"Rescan", NULL, "Other\xe2\x80\xa6"};
    const int ids[3] = {A_RESCAN, 0, A_OTHER};
    ui_button_row(labels, ids, 3);
}

static void draw_busy(const char *line, const char *note)
{
    ui_header("Wi-Fi", NULL);
    const int y = ui_paragraph(BIG, TOP + 70, line, 2);
    ui_paragraph(TEXT, y + 14, note, 4);
}

static void wifi_draw(void)
{
    char line[96];
    switch (WS.mode) {
    case M_SCANNING: draw_busy("Listening for networks\xe2\x80\xa6", "This takes a few seconds."); break;
    case M_PICK: draw_pick(); break;
    case M_TESTING:
        snprintf(line, sizeof(line), "Joining %.40s\xe2\x80\xa6", WS.pend.ssid);
        draw_busy(line, "Checking the password with the router. This takes up to 15 seconds.");
        break;
    default: draw_list(); break;
    }
}

/* ---- adding a network ---- */

static void start_scan(void)
{
    WS.nap = 0;
    WS.scan_err[0] = '\0';
    rd_job_t j = {.kind = RD_JOB_WIFI_SCAN, .tag = ++WS.tag};
    if (rd_net_submit(&j)) {
        WS.mode = M_SCANNING;
    } else {
        WS.mode = M_PICK;
        snprintf(WS.scan_err, sizeof(WS.scan_err), "The reader is busy. Tap Rescan in a moment.");
    }
    ui_invalidate();
}

static void start_test(void)
{
    rd_job_t j = {.kind = RD_JOB_WIFI_TEST, .tag = ++WS.tag};
    snprintf(j.ssid, sizeof(j.ssid), "%s", WS.pend.ssid);
    snprintf(j.wifi_pw, sizeof(j.wifi_pw), "%s", WS.pend.password);
    const bool queued = rd_net_submit(&j);
    memset(j.wifi_pw, 0, sizeof(j.wifi_pw));
    if (queued) {
        WS.mode = M_TESTING;
    } else {
        WS.mode = M_PICK;
        ui_toast("The reader is busy: try again in a moment");
    }
    ui_invalidate();
}

static void pw_done(const char *text, void *ctx);

static void ask_password(const char *initial)
{
    char prompt[160];
    if (WS.pend_hidden) {
        snprintf(prompt, sizeof(prompt), "Password for \"%.40s\". Leave it empty if the network has none.",
                 WS.pend.ssid);
    } else {
        snprintf(prompt, sizeof(prompt), "Password for \"%.40s\". Tap Show to check what you typed.",
                 WS.pend.ssid);
    }
    ui_text_input("Wi-Fi password", prompt, initial, true, 64, WS.pend_hidden, pw_done, NULL);
}

static void pw_done(const char *text, void *ctx)
{
    (void)ctx;
    if (!text) {
        memset(&WS.pend, 0, sizeof(WS.pend)); /* cancelled: back to the list of networks */
        WS.mode = M_PICK;
        ui_invalidate();
        return;
    }
    snprintf(WS.pend.password, sizeof(WS.pend.password), "%s", text);
    start_test();
}

static void name_done(const char *text, void *ctx)
{
    (void)ctx;
    if (!text) {
        return;
    }
    memset(&WS.pend, 0, sizeof(WS.pend));
    snprintf(WS.pend.ssid, sizeof(WS.pend.ssid), "%s", text);
    WS.pend_hidden = true;
    WS.pend_secured = true;
    ask_password("");
}

/* Keep WS.pend (joined, or kept on the owner's word) at the front of the saved list. */
static void save_pending(void)
{
    rd_wifi_net_t list[RD_WIFI_SAVED_MAX];
    int n = rd_settings_load_wifi(list, RD_WIFI_SAVED_MAX);
    bool known = false;
    for (int i = 0; i < n && !known; i++) {
        known = strcmp(list[i].ssid, WS.pend.ssid) == 0;
    }
    const bool full = n == RD_WIFI_SAVED_MAX && !known;
    n = rd_wifilist_add(list, n, RD_WIFI_SAVED_MAX, &WS.pend);
    rd_settings_save_wifi(list, n);
    rd_app_apply_wifi();
    ESP_LOGI(TAG, "saved \"%s\" (%d on the reader)", WS.pend.ssid, n);
    if (full) {
        ui_toast("Saved \"%.40s\" (the oldest one was replaced)", WS.pend.ssid);
    } else {
        ui_toast("Saved \"%.40s\"", WS.pend.ssid);
    }
    memset(list, 0, sizeof(list));
    memset(&WS.pend, 0, sizeof(WS.pend));
    reload();
    WS.mode = M_LIST;
}

static void failed_chosen(int choice, void *ctx)
{
    (void)ctx;
    if (choice == 0) {
        save_pending();
    } else if (choice == 1) {
        if (WS.pend_secured) {
            ask_password(WS.pend.password);
        } else {
            start_test();
        }
    } else {
        memset(&WS.pend, 0, sizeof(WS.pend));
        WS.mode = M_PICK;
    }
    ui_invalidate();
}

static void forget_chosen(int choice, void *ctx)
{
    (void)ctx;
    if (choice != 0) {
        return;
    }
    rd_wifi_net_t list[RD_WIFI_SAVED_MAX];
    int n = rd_settings_load_wifi(list, RD_WIFI_SAVED_MAX);
    n = rd_wifilist_remove(list, n, WS.forget);
    rd_settings_save_wifi(list, n);
    memset(list, 0, sizeof(list));
    rd_app_apply_wifi();
    ui_toast("Forgot \"%.40s\"", WS.forget);
    reload();
}

/* ---- events ---- */

static void wifi_hit(int id, int arg, bool lng)
{
    (void)lng;
    switch (id) {
    case A_ADD:
    case A_RESCAN: start_scan(); break;
    case A_NET:
        if (arg >= 0 && arg < WS.nsaved) {
            char text[200];
            snprintf(WS.forget, sizeof(WS.forget), "%s", WS.saved[arg].ssid);
            if (in_config(WS.forget)) {
                /* forgetting here leaves the file's entry, which the reader still uses */
                snprintf(text, sizeof(text),
                         "\"%.40s\" is removed from this reader, but config.json on the card names "
                         "it too, so the reader still joins it. Edit the file to stop that.",
                         WS.forget);
            } else {
                snprintf(text, sizeof(text),
                         "\"%.40s\" is removed from this reader. Add it again any time.", WS.forget);
            }
            ui_dialog("Forget this network?", text, "Forget", "Cancel", forget_chosen, NULL);
        }
        break;
    case A_CFGNET:
        ui_toast("This one is in config.json on the card: edit the file to change it");
        break;
    case A_PICK:
        if (arg >= 0 && arg < WS.nap) {
            memset(&WS.pend, 0, sizeof(WS.pend));
            snprintf(WS.pend.ssid, sizeof(WS.pend.ssid), "%s", WS.aps[arg].ssid);
            WS.pend_secured = !WS.aps[arg].open;
            WS.pend_hidden = false;
            if (WS.pend_secured) {
                ask_password("");
            } else {
                start_test();
            }
        }
        break;
    case A_OTHER:
        ui_text_input("Network name", "Type the exact name of the network, capitals and spaces included.", "",
                      false, 32, false, name_done, NULL);
        break;
    default: break;
    }
}

static void wifi_job(const rd_job_result_t *r)
{
    if (r->kind == RD_JOB_WIFI_SCAN) {
        if (WS.mode != M_SCANNING || r->tag != WS.tag) {
            return; /* the owner went back, or asked again */
        }
        WS.nap = 0;
        WS.scan_err[0] = '\0';
        if (r->err == ABS_OK && r->aps) {
            WS.nap = r->count < RD_WIFI_SCAN_MAX ? r->count : RD_WIFI_SCAN_MAX;
            memcpy(WS.aps, r->aps, (size_t)WS.nap * sizeof(WS.aps[0]));
        } else {
            snprintf(WS.scan_err, sizeof(WS.scan_err), "Couldn't look for networks: %.120s",
                     r->detail[0] ? r->detail : abs_err_str((abs_err_t)r->err));
        }
        WS.mode = M_PICK;
        ui_invalidate();
        return;
    }
    if (r->kind == RD_JOB_WIFI_TEST) {
        if (WS.mode != M_TESTING || r->tag != WS.tag) {
            return;
        }
        if (r->err == ABS_OK) {
            save_pending();
            ui_invalidate();
            return;
        }
        char text[300];
        snprintf(text, sizeof(text), "%.180s. If the network is just out of reach right now, you can save it anyway.",
                 r->detail[0] ? r->detail : "it didn't answer");
        /* the mode stays "testing" while the dialog is up: the pending network is kept until
         * the answer decides (failed_chosen) */
        ui_dialog("Couldn't join", text, "Save anyway", "Try again", failed_chosen, NULL);
    }
}

static bool wifi_back(void)
{
    switch (WS.mode) {
    case M_TESTING: ui_toast("Wait a moment: the reader is checking the network"); return true;
    case M_SCANNING:
        WS.tag++; /* the result of this scan no longer counts */
        WS.mode = M_LIST;
        return true;
    case M_PICK:
        WS.mode = M_LIST;
        return true;
    default: return false; /* the list: leave the screen */
    }
}

static void wifi_enter(void)
{
    reload();
}

static void wifi_leave(void)
{
    memset(&WS.pend, 0, sizeof(WS.pend));
}

const ui_screen_t ui_wifi_screen = {
    .name = "wifi",
    .enter = wifi_enter,
    .leave = wifi_leave,
    .draw = wifi_draw,
    .on_hit = wifi_hit,
    .on_job = wifi_job,
    .on_back = wifi_back,
};

void ui_wifi_open(void)
{
    if (ui_top() == &ui_wifi_screen) {
        return;
    }
    WS.mode = M_LIST;
    WS.tag++;
    reload();
    ui_push(&ui_wifi_screen);
}
