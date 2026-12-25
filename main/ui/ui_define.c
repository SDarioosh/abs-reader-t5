/* The definition of a held word (docs/DESIGN.md "Dictionary"): an overlay over the reading
 * page. The word is framed where it is on the page; the definition sits in a panel in the
 * other half of the screen, so the word stays in sight. Close (or a tap outside the panel, or
 * BOOT) goes back to the page; More pages through a long entry.
 *
 * The dictionary is a StarDict one in RD_DICT_DIR on the card (rd_dict.c), opened on the first
 * held word and kept open (its sparse index is a few KB in PSRAM). When the card has none, the
 * panel gets the release's over Wi-Fi (rd_net_dict_fetch) and looks the word up once it is
 * there. */
#include <stdio.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "gfx.h"
#include "rd_app.h"
#include "rd_dict.h"
#include "rd_net.h"
#include "rd_ota.h"
#include "rd_sd.h"
#include "ui_layout.h"
#include "ui_screens.h"
#include "ui_widgets.h"

static const char *TAG = "define";

#define TEXT_CAP 3000 /* under gfx_wrap's 4096-byte buffer, with room for transliteration */
#define PANEL_X 12
#define PANEL_W (W - 2 * PANEL_X)
#define PAD 20
#define HEAD_Y 50       /* the headword's baseline below the panel's top */
#define TEXT_TOP 88     /* the first text baseline below the panel's top */
#define BTN_H 60
#define MAX_PANEL_H (H / 2 - 24)
#define MIN_LINES 3

enum { D_CLOSE = 1, D_MORE, D_PREV };

typedef enum { ST_LOADING, ST_FETCHING, ST_FOUND, ST_NOT_FOUND, ST_NO_DICT, ST_ERROR } state_t;

static struct {
    rd_dict_t *dict;
    char open_err[120];
    char *text;           /* TEXT_CAP bytes in PSRAM */
    rd_word_hit_t hit;
    state_t state;
    char head[RD_DICT_WORD_MAX];
    char msg[240];
    int skip;             /* text lines scrolled past */
    int lines;            /* text lines in all */
    int per_page;         /* text lines the panel shows */
    EpdRect panel;
    bool fetch_ended;     /* this word waited for a download that ended: don't start another */
    int fetch_mb;         /* megabytes shown so far while fetching */
} D;

static void close_overlay(void)
{
    ui_pop();
}

static bool open_dict(void)
{
    if (D.dict) {
        return true;
    }
    /* a failed open is tried again on the next held word: the card may have a dictionary by
     * then (opening without one is a directory listing) */
    D.dict = rd_dict_open(RD_DICT_DIR, D.open_err, sizeof(D.open_err));
    if (D.dict) {
        ESP_LOGI(TAG, "dictionary \"%s\", %u words%s", rd_dict_name(D.dict), (unsigned)rd_dict_word_count(D.dict),
                 rd_dict_index_built(D.dict) ? " (index built)" : "");
    } else {
        ESP_LOGW(TAG, "no dictionary: %s", D.open_err);
    }
    return D.dict != NULL;
}

/* Looks the hit up; sets the state and the text. */
static void look_up(void)
{
    D.skip = 0;
    D.head[0] = '\0';
    D.msg[0] = '\0';
    if (!open_dict()) {
        char why[96] = "";
        const rd_dict_fetch_t fetch = rd_net_dict_state(NULL, why, sizeof(why));
        const bool none = strcmp(D.open_err, "no dictionary") == 0;
        if (none && (fetch == RD_DICT_BUSY ||
                     (!D.fetch_ended && rd_ota_has_source(rd_app()->cfg.update_url) && rd_net_dict_fetch()))) {
            D.state = ST_FETCHING;
            D.fetch_mb = 0;
            snprintf(D.msg, sizeof(D.msg),
                     "Getting the dictionary over Wi-Fi (about 10 MB, a minute or two). The definition "
                     "shows here when it's ready.");
            ESP_LOGI(TAG, "%s -> getting the dictionary", D.hit.word);
            return;
        }
        if (none && fetch == RD_DICT_FAILED && D.fetch_ended) {
            D.state = ST_NO_DICT;
            snprintf(D.msg, sizeof(D.msg),
                     "The dictionary couldn't be downloaded: %s. It's tried again later, or copy it "
                     "into abs-reader/dict on the card (see the README).", why);
            ESP_LOGI(TAG, "%s -> no dictionary (download failed: %s)", D.hit.word, why);
            return;
        }
        if (none) {
            D.state = ST_NO_DICT;
            snprintf(D.msg, sizeof(D.msg),
                     "There's no dictionary on the card yet. Copy Open English WordNet (made by "
                     "tools/make_dict.py, see the README) or another StarDict dictionary into the "
                     "folder abs-reader/dict on the card.");
        } else {
            D.state = ST_ERROR;
            snprintf(D.msg, sizeof(D.msg), "The dictionary on the card can't be used: %s.", D.open_err);
        }
        ESP_LOGI(TAG, "%s -> no dictionary", D.hit.word);
        return;
    }
    if (!D.text) {
        D.text = heap_caps_malloc(TEXT_CAP, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!D.text) {
            D.state = ST_ERROR;
            snprintf(D.msg, sizeof(D.msg), "Out of memory.");
            return;
        }
    }
    rd_dict_result_t r;
    char err[120] = "";
    int rc = 0;
    /* "well-known" may be a headword of its own; else its part under the finger */
    if (D.hit.compound[0] && strcmp(D.hit.compound, D.hit.word) != 0) {
        rc = rd_dict_lookup(D.dict, D.hit.compound, D.text, TEXT_CAP, &r, err, sizeof(err));
    }
    if (rc == 0) {
        rc = rd_dict_lookup(D.dict, D.hit.word, D.text, TEXT_CAP, &r, err, sizeof(err));
    }
    if (rc > 0) {
        D.state = ST_FOUND;
        snprintf(D.head, sizeof(D.head), "%s", r.head);
        ESP_LOGI(TAG, "%s -> %s (%u bytes%s)", D.hit.word, r.head, (unsigned)r.len, r.cut ? ", cut" : "");
    } else if (rc == 0) {
        D.state = ST_NOT_FOUND;
        snprintf(D.msg, sizeof(D.msg), "Not in the dictionary.");
        ESP_LOGI(TAG, "%s -> not found", D.hit.word);
    } else {
        D.state = ST_ERROR;
        snprintf(D.msg, sizeof(D.msg), "The dictionary couldn't be read: %s.", err);
        ESP_LOGW(TAG, "%s -> error %s", D.hit.word, err);
    }
}

static const char *body(void)
{
    return D.state == ST_FOUND ? D.text : D.msg;
}

/* The panel: in the half of the screen the word isn't in, as tall as its text needs. */
static void place_panel(void)
{
    const int text_w = PANEL_W - 2 * PAD;
    D.lines = D.state == ST_LOADING ? 1 : gfx_wrap(TEXT, 0, -1000, text_w, body(), GFX_INK, 1 << 20, 0);
    const int room = (MAX_PANEL_H - TEXT_TOP - BTN_H - 2 * PAD + LH) / LH; /* lines that fit */
    D.per_page = D.lines < room ? D.lines : room;
    if (D.per_page < MIN_LINES) {
        D.per_page = MIN_LINES;
    }
    const int ph = TEXT_TOP + (D.per_page - 1) * LH + PAD + BTN_H + PAD;
    const bool word_on_top = D.hit.y + D.hit.h / 2 < H / 2;
    const int py = word_on_top ? H - ph - 12 : 12;
    D.panel = (EpdRect){PANEL_X, py, PANEL_W, ph};
}

static void def_draw(void)
{
    place_panel();
    /* the word on the page */
    gfx_frame((EpdRect){D.hit.x - 3, D.hit.y - 1, D.hit.w + 6, D.hit.h + 2}, 0x00);
    const EpdRect p = D.panel;
    gfx_fill(p, 0xFF);
    gfx_frame(p, 0x00);
    gfx_frame((EpdRect){p.x + 2, p.y + 2, p.width - 4, p.height - 4}, 0x00);
    const char *title = D.state == ST_FOUND ? D.head : D.hit.word;
    gfx_text_fit(BIG, p.x + PAD, p.y + HEAD_Y, p.width - 2 * PAD, title, GFX_INK);
    const int text_y = p.y + TEXT_TOP;
    if (D.state == ST_LOADING) {
        gfx_text(TEXT, p.x + PAD, text_y, "Preparing the dictionary\xe2\x80\xa6", GFX_INK);
    } else {
        gfx_wrap(TEXT, p.x + PAD, text_y, p.width - 2 * PAD, body(), GFX_INK, D.skip, D.per_page);
    }
    /* Close on the right; ‹ and More when the text doesn't fit */
    const int by = p.y + p.height - PAD - BTN_H;
    const int bw = 150;
    ui_button((EpdRect){p.x + p.width - PAD - bw, by, bw, BTN_H}, "Close", D_CLOSE, 0, true);
    if (D.lines > D.per_page) {
        const int pages = (D.lines + D.per_page - 1) / D.per_page;
        const int page = D.skip / D.per_page + 1;
        char label[24];
        snprintf(label, sizeof(label), "More (%d/%d)", page, pages);
        if (D.skip + D.per_page < D.lines) {
            ui_button((EpdRect){p.x + PAD + 90, by, 180, BTN_H}, label, D_MORE, 0, false);
        }
        if (D.skip > 0) {
            ui_button((EpdRect){p.x + PAD, by, 80, BTN_H}, "\xe2\x80\xb9", D_PREV, 0, false);
        }
    } else if (D.state == ST_FOUND && D.dict) {
        /* the dictionary's name: its licence asks for credit */
        gfx_text_fit(TEXT, p.x + PAD, by + BTN_H / 2 + 8, p.width - 3 * PAD - bw, rd_dict_name(D.dict), GFX_INK);
    }
#if CONFIG_RD_TARGET_QEMU
    /* where to tap (tools/qemu/scenarios.py) */
    ESP_LOGI(TAG, "panel at y %d..%d, close at %d,%d, more at %d,%d", p.y, p.y + p.height,
             p.x + p.width - PAD - bw / 2, by + BTN_H / 2,
             D.skip + D.per_page < D.lines ? p.x + PAD + 90 + 90 : -1, by + BTN_H / 2);
#endif
}

static void more(int dir)
{
    const int skip = D.skip + dir * D.per_page;
    if (skip < 0 || skip >= D.lines) {
        return;
    }
    D.skip = skip;
    ESP_LOGI(TAG, "page %d of %d", skip / D.per_page + 1, (D.lines + D.per_page - 1) / D.per_page);
    ui_invalidate();
}

static void def_hit(int id, int arg, bool lng)
{
    (void)arg;
    (void)lng;
    if (id == D_MORE) {
        more(1);
    } else if (id == D_PREV) {
        more(-1);
    } else {
        close_overlay();
    }
}

static bool inside(EpdRect r, int x, int y)
{
    return x >= r.x && x < r.x + r.width && y >= r.y && y < r.y + r.height;
}

static bool def_gesture(gesture_kind_t k, int x, int y)
{
    switch (k) {
    case GESTURE_SWIPE_LEFT:
    case GESTURE_SWIPE_UP:
        more(1);
        break;
    case GESTURE_SWIPE_RIGHT:
        more(-1);
        break;
    case GESTURE_TAP:
    case GESTURE_LONG:
        if (!inside(D.panel, x, y)) {
            close_overlay();
        }
        break;
    case GESTURE_SWIPE_DOWN:
        close_overlay();
        break;
    default:
        break;
    }
    return true; /* nothing reaches the page below */
}

static bool def_back(void)
{
    close_overlay();
    return true;
}

/* The first open of a dictionary without its .rdx reads the whole .idx: the panel says so
 * first, the work runs on the next tick. */
static void def_tick(void)
{
    if (D.state == ST_LOADING) {
        look_up();
        ui_invalidate();
    } else if (D.state == ST_FETCHING) {
        int64_t done = 0;
        if (rd_net_dict_state(&done, NULL, 0) != RD_DICT_BUSY) {
            /* ended: the word is looked up in what arrived, or the panel says why not */
            D.fetch_ended = true;
            ESP_LOGI(TAG, "dictionary download ended (%s)", rd_dict_present(RD_DICT_DIR) ? "on the card" : "none");
            look_up();
            ui_invalidate();
            return;
        }
        /* every 2 MB a new count (a partial refresh of the panel) */
        const int mb = (int)(done >> 20) / 2 * 2;
        if (mb > D.fetch_mb) {
            D.fetch_mb = mb;
            snprintf(D.msg, sizeof(D.msg),
                     "Getting the dictionary over Wi-Fi: %d of about 10 MB. The definition shows here "
                     "when it's ready.", mb);
            ui_invalidate();
        }
    }
}

static const ui_screen_t s_define = {
    .name = "define",
    .draw = def_draw,
    .on_hit = def_hit,
    .on_gesture = def_gesture,
    .on_tick = def_tick,
    .on_back = def_back,
    .overlay = true,
};

void ui_define_open(const rd_word_hit_t *hit)
{
    D.hit = *hit;
    D.fetch_ended = false;
    if (!D.dict && rd_dict_needs_index(RD_DICT_DIR)) {
        D.state = ST_LOADING;
        ESP_LOGI(TAG, "%s -> preparing the dictionary", D.hit.word);
    } else {
        look_up();
    }
    if (ui_top() == &s_define) {
        ui_invalidate();
        return;
    }
    ui_push(&s_define);
}

