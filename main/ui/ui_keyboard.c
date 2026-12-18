/* An on-screen keyboard for typing a line of text (a Wi-Fi password or network name): the
 * field at the top, letters, digits and the symbols a password needs below. Black and white,
 * big keys, no pop-ups.
 *
 *   Shift: the next letter is a capital; hold it for caps lock.
 *   ?123 / abc: symbols (the shift key's "1/2" turns to the second page of them).
 *   Del: one character; hold it to clear the field.
 *   Show / Hide: a password is shown as stars until you ask.
 *
 * The keys are not hit regions: a tap on a letter must only repaint the field (a partial
 * update of that strip, which is what makes typing bearable on e-ink), and the hit-region path
 * repaints the whole screen after every tap. So the taps arrive in on_gesture and are matched
 * against the keys drawn last. */
#include <stdio.h>
#include <string.h>

#include "gfx.h"
#include "ui_layout.h"
#include "ui_screens.h"
#include "ui_widgets.h"

#define KB_M 6
#define KGAP 6
#define KH 88
#define KB_ROWS 5
#define KB_Y (H - KB_ROWS * (KH + KGAP) - 6)
#define KW ((W - 2 * KB_M - 9 * KGAP) / 10)
#define KB_X0 ((W - (10 * KW + 9 * KGAP)) / 2)
#define KB_W (10 * KW + 9 * KGAP)
#define SIDE_W ((3 * KW + KGAP) / 2) /* shift and backspace */
#define FIELD_Y 270
#define FIELD_H 84
#define SHOW_W 120
#define MAX_KEYS 52
#define TEXT_MAX 72

enum { K_CHAR = 1, K_SHIFT, K_BKSP, K_MODE, K_SHOW, K_DONE };

typedef struct {
    EpdRect r;
    int id, arg;
} kb_key_t;

static const char NUMS[] = "1234567890";
static const char LET1[] = "qwertyuiop", LET2[] = "asdfghjkl", LET3[] = "zxcvbnm";
/* every printable ASCII symbol is on one of the two pages */
static const char SYM1[] = "@#$%&*-+()", SYM2[] = "!\"':;/?_=~", SYM3[] = ".,<>^|\\";
static const char SYM_MORE[] = "[]{}`";

static struct {
    char title[48], prompt[160];
    char text[TEXT_MAX];
    int len, maxlen;
    bool secret, show, allow_empty;
    bool shift, caps, sym;
    int sym_page;
    ui_text_cb_t cb;
    void *ctx;
    kb_key_t keys[MAX_KEYS];
    int nkeys;
} K;

static const EpdRect FIELD_AREA = {0, FIELD_Y - 6, W, FIELD_H + 56};

static void add_key(EpdRect r, int id, int arg, const char *label, bool inverted)
{
    gfx_button(r, label, inverted);
    if (K.nkeys < MAX_KEYS) {
        K.keys[K.nkeys++] = (kb_key_t){r, id, arg};
    }
}

/* chars of one row, centred (n < 10) or from x_start (x_start >= 0) */
static void char_row(const char *chars, int row, int x_start)
{
    const int n = (int)strlen(chars);
    const int y = KB_Y + row * (KH + KGAP);
    const int x0 = x_start >= 0 ? x_start : KB_X0 + (10 - n) * (KW + KGAP) / 2;
    const bool upper = !K.sym && (K.shift || K.caps);
    for (int i = 0; i < n; i++) {
        char c = chars[i];
        if (upper && c >= 'a' && c <= 'z') {
            c = (char)(c - 'a' + 'A');
        }
        const char label[2] = {c, '\0'};
        add_key((EpdRect){x0 + i * (KW + KGAP), y, KW, KH}, K_CHAR, c, label, false);
    }
}

static void kb_draw(void)
{
    ui_header(K.title, NULL);
    ui_paragraph(TEXT, TOP + 34, K.prompt, 3);

    /* the field, with the end of what was typed in view and a cursor after it */
    const EpdRect fr = {MARGIN, FIELD_Y, K.secret ? LIST_W - SHOW_W - 10 : LIST_W, FIELD_H};
    gfx_fill(fr, 0xFF);
    gfx_frame(fr, 0x00);
    char disp[TEXT_MAX];
    if (K.secret && !K.show) {
        memset(disp, '*', (size_t)K.len);
        disp[K.len] = '\0';
    } else {
        snprintf(disp, sizeof(disp), "%s", K.text);
    }
    const char *p = disp;
    while (*p && gfx_text_width(TEXT_B, p) > fr.width - 40) {
        p++;
        while ((*p & 0xC0) == 0x80) {
            p++;
        }
    }
    const int tx = fr.x + 16;
    const int end = gfx_text(TEXT_B, tx, fr.y + 54, p, GFX_INK);
    gfx_fill((EpdRect){end + 3, fr.y + 18, 3, FIELD_H - 36}, 0x00);
    char count[48];
    snprintf(count, sizeof(count), "%d of %d characters", K.len, K.maxlen);
    gfx_text(TEXT, MARGIN, FIELD_Y + FIELD_H + 38, count, GFX_INK);

    K.nkeys = 0;
    if (K.secret) {
        add_key((EpdRect){W - MARGIN - SHOW_W, FIELD_Y, SHOW_W, FIELD_H}, K_SHOW, 0, K.show ? "Hide" : "Show",
                false);
    }

    const char *r1 = LET1, *r2 = LET2, *r3 = LET3;
    if (K.sym) {
        r1 = K.sym_page == 0 ? SYM1 : SYM_MORE;
        r2 = K.sym_page == 0 ? SYM2 : "";
        r3 = K.sym_page == 0 ? SYM3 : "";
    }
    char_row(NUMS, 0, -1);
    char_row(r1, 1, -1);
    char_row(r2, 2, -1);
    const int y3 = KB_Y + 3 * (KH + KGAP);
    if (K.sym) {
        add_key((EpdRect){KB_X0, y3, SIDE_W, KH}, K_SHIFT, 0, K.sym_page == 0 ? "1/2" : "2/2", K.sym_page == 1);
    } else {
        add_key((EpdRect){KB_X0, y3, SIDE_W, KH}, K_SHIFT, 0, K.caps ? "CAPS" : "Shift", K.shift || K.caps);
    }
    char_row(r3, 3, KB_X0 + SIDE_W + KGAP);
    add_key((EpdRect){KB_X0 + KB_W - SIDE_W, y3, SIDE_W, KH}, K_BKSP, 0, "Del", false);

    const int y4 = KB_Y + 4 * (KH + KGAP);
    const int mode_w = 110, done_w = 130;
    add_key((EpdRect){KB_X0, y4, mode_w, KH}, K_MODE, 0, K.sym ? "abc" : "?123", false);
    add_key((EpdRect){KB_X0 + mode_w + KGAP, y4, KB_W - mode_w - done_w - 2 * KGAP, KH}, K_CHAR, ' ', "space",
            false);
    add_key((EpdRect){KB_X0 + KB_W - done_w, y4, done_w, KH}, K_DONE, 0, "Done", true);
}

/* Leave the keyboard, handing the text (or NULL: cancelled) to the caller after it is gone. */
static void finish(bool done)
{
    const ui_text_cb_t cb = K.cb;
    void *ctx = K.ctx;
    char out[TEXT_MAX];
    snprintf(out, sizeof(out), "%s", K.text);
    K.cb = NULL;
    ui_pop();
    memset(K.text, 0, sizeof(K.text));
    K.len = 0;
    if (cb) {
        cb(done ? out : NULL, ctx);
    }
    memset(out, 0, sizeof(out));
}

static bool kb_gesture(gesture_kind_t g, int x, int y)
{
    if (g != GESTURE_TAP && g != GESTURE_LONG) {
        return false;
    }
    const kb_key_t *k = NULL;
    for (int i = 0; i < K.nkeys && !k; i++) {
        const EpdRect *r = &K.keys[i].r;
        /* the gaps between keys belong to the nearest, so a finger landing between two still
         * types something: widen each by half a gap */
        if (x >= r->x - KGAP / 2 && x < r->x + r->width + KGAP / 2 && y >= r->y - KGAP / 2 &&
            y < r->y + r->height + KGAP / 2) {
            k = &K.keys[i];
        }
    }
    if (!k) {
        return false;
    }
    const bool lng = g == GESTURE_LONG;
    switch (k->id) {
    case K_CHAR:
        if (lng) {
            return true;
        }
        if (K.len < K.maxlen && K.len < TEXT_MAX - 1) {
            K.text[K.len++] = (char)k->arg;
            K.text[K.len] = '\0';
        }
        if (K.shift && !K.caps) {
            K.shift = false;
            ui_invalidate(); /* the keys go back to lower case */
        } else {
            ui_invalidate_area(FIELD_AREA);
        }
        return true;
    case K_BKSP:
        if (lng) {
            memset(K.text, 0, sizeof(K.text));
            K.len = 0;
        } else if (K.len > 0) {
            K.text[--K.len] = '\0';
        }
        ui_invalidate_area(FIELD_AREA);
        return true;
    case K_SHIFT:
        if (K.sym) {
            K.sym_page = !K.sym_page;
        } else if (lng) {
            K.caps = !K.caps;
            K.shift = false;
        } else {
            K.caps = false;
            K.shift = !K.shift;
        }
        ui_invalidate();
        return true;
    case K_MODE:
        K.sym = !K.sym;
        K.sym_page = 0;
        ui_invalidate();
        return true;
    case K_SHOW:
        K.show = !K.show;
        ui_invalidate_area(FIELD_AREA);
        return true;
    case K_DONE:
        if (K.len == 0 && !K.allow_empty) {
            ui_toast("Type something first");
        } else {
            finish(true);
        }
        return true;
    default: return false;
    }
}

static bool kb_back(void)
{
    finish(false);
    return true; /* popped here */
}

static void kb_leave(void)
{
    /* a password doesn't stay in memory when the screen goes (by Back, Done or a reset) */
    memset(K.text, 0, sizeof(K.text));
    K.len = 0;
}

static const ui_screen_t ui_keyboard_screen = {
    .name = "keyboard",
    .leave = kb_leave,
    .draw = kb_draw,
    .on_gesture = kb_gesture,
    .on_back = kb_back,
};

void ui_text_input(const char *title, const char *prompt, const char *initial, bool secret, int maxlen,
                   bool allow_empty, ui_text_cb_t cb, void *ctx)
{
    if (ui_top() == &ui_keyboard_screen) {
        return;
    }
    memset(&K, 0, sizeof(K));
    snprintf(K.title, sizeof(K.title), "%s", title ? title : "");
    snprintf(K.prompt, sizeof(K.prompt), "%s", prompt ? prompt : "");
    K.maxlen = maxlen < 1 ? 1 : maxlen > TEXT_MAX - 1 ? TEXT_MAX - 1 : maxlen;
    snprintf(K.text, sizeof(K.text), "%.*s", K.maxlen, initial ? initial : "");
    K.len = (int)strlen(K.text);
    K.secret = secret;
    K.allow_empty = allow_empty;
    K.cb = cb;
    K.ctx = ctx;
    ui_push(&ui_keyboard_screen);
}
