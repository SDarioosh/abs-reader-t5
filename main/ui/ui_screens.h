/* The screens and how to open them (one file each in ui/). */
#pragma once

#include <stdbool.h>

#include "abs_client.h"
#include "rd_book.h"
#include "rd_layout.h"
#include "ui.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ui_main.c: the start-up decision (card, config.json, tokens), also Retry's. resume: reopen
 * the last book (a wake from deep sleep while reading). */
void ui_flow_start(bool resume);
/* After a sign-in succeeded. */
void ui_flow_signed_in(void);

/* ui_setup.c: what's missing (card, config.json, sign-in), with Retry. */
extern const ui_screen_t ui_setup_screen;
void ui_setup_show(void);
/* Signing in (a job is queued): a progress note until the result. */
void ui_setup_signing_in(void);

/* ui_library.c */
extern const ui_screen_t ui_library_screen;
/* offline: open on the Downloaded tab (no server work). */
void ui_library_show(bool offline);
void ui_library_show_behind(void); /* under a book about to open: no sync until it is closed */
/* A book was downloaded or deleted: rescan the card on the next draw. */
void ui_library_card_changed(void);
/* A book's folder was removed from the card (its page's Remove): forgotten at once, and the
 * card rescanned on the next draw. */
void ui_library_book_removed(const char *item_id);

/* ui_detail.c: from a server listing, or a downloaded book's meta.json. */
void ui_detail_open(const abs_item_t *item);

/* ui_reader.c */
extern const ui_screen_t ui_reader_screen;
void ui_reader_open(const char *item_id);
bool ui_reader_is_open(void);
const char *ui_reader_title(void);
/* Reader menu, contents, go to %, text settings (ui_reader_menu.c). */
void ui_reader_menu_open(void);
/* For the menu screens (ui_reader.c). */
void ui_reader_goto_progress(double p);
void ui_reader_goto_toc(int index);
void ui_reader_relayout(void);
/* The layout was saved while another screen was on top: the reader paginates again when it
 * is drawn next. */
void ui_reader_layout_changed(void);
/* Text settings changed but not yet applied (the page left by sleep or a reset): saved now. */
void ui_text_settings_flush(void);
void ui_reader_mark_finished(void);
void ui_reader_sync_now(void);
void ui_reader_close(void);
double ui_reader_progress(void);
int ui_reader_toc(const rd_toc_entry_t **out); /* the open book's contents */
int ui_reader_toc_here(void);                   /* the contents entry of the page, -1 none */
/* "Back to where I was" after a jump: the place's percent while it is offered, else -1; and
 * going there. */
int ui_reader_back_pct(void);
void ui_reader_go_back_place(void);
/* The side button on the reading page: true when it turned a page (Screen and sleep > Side
 * button), false to let it do what it does elsewhere. held: the 1 s press. */
bool ui_reader_side_button(bool held);

/* ui_define.c: the definition of the word held on the reading page, over the page (the word
 * framed, the definition in the other half of the screen). */
void ui_define_open(const rd_word_hit_t *hit);

/* ui_keyboard.c: an on-screen keyboard over the whole screen. cb runs once the keyboard is
 * gone: text = what was typed, or NULL when it was cancelled (Back, BOOT). The text is only
 * valid during the call. maxlen: at most 71 characters. A password: secret (shown as stars
 * until "Show"). allow_empty: Done with nothing typed is an answer. */
typedef void (*ui_text_cb_t)(const char *text, void *ctx);
void ui_text_input(const char *title, const char *prompt, const char *initial, bool secret, int maxlen,
                   bool allow_empty, ui_text_cb_t cb, void *ctx);

/* ui_wifi.c: Settings > Wi-Fi: the networks the reader knows, and adding one (look for
 * networks, pick one, type its password, check it works, keep it). */
void ui_wifi_open(void);

/* ui_phone_setup.c: set the reader up from a phone (a setup page on the home network, its
 * address as a QR code); signs in once the phone has saved the key. */
void ui_phone_setup_open(void);

/* ui_status.c */
void ui_status_open(void); /* the Settings list */
/* ui_light.c: brightness and how long the light stays on. */
void ui_light_open(void);

#ifdef __cplusplus
}
#endif
