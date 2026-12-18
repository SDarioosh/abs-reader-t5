/* Shared drawing for the screens: the header, buttons, the pager, a progress bar and a
 * two-button dialog. All black and white: grey doesn't show on the owner's panel (Athena
 * README "Not verified yet"), so things are told apart by weight, labels and frames. */
#pragma once

#include <stdbool.h>

#include "epdiy.h"
#include "ui.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Title (SemiBold 20), the battery on the right; sub: a second line on the left (or NULL).
 * Over a 2 px rule. */
void ui_header(const char *title, const char *sub);

/* A tappable list row (label left, optional value and a chevron right) starting at y; returns
 * the y of the next row. */
#define LIST_ROW_H 84
int ui_list_row(int y, const char *label, const char *value, int id, int arg);

/* A framed button with its hit region. */
void ui_button(EpdRect r, const char *label, int id, int arg, bool inverted);
/* n buttons spread over the bottom row; labels[i] NULL = gap. ids[i] for each. */
void ui_button_row(const char *const *labels, const int *ids, int n);

/* "‹  3 / 12  ›" centred in the bottom row's middle third, with hits id_prev / id_next. */
void ui_pager(int page, int pages, int id_prev, int id_next);

/* A framed bar filled done/total (total <= 0: an empty frame). */
void ui_progress_bar(EpdRect r, long done, long total);

/* Text wrapped in the content width from baseline y; returns the baseline after it. */
int ui_paragraph(const EpdFont *f, int y, const char *text, int max_lines);

/* Battery as "87%" (cached 30 s: every read is an I2C transaction). */
int ui_battery_percent(bool *charging);

/* A dialog over the current screen: title, text, one or two buttons. choice: 0 = first,
 * 1 = second, -1 = dismissed with BOOT. The callback runs after the dialog is gone. */
typedef void (*ui_dialog_cb_t)(int choice, void *ctx);
void ui_dialog(const char *title, const char *text, const char *first, const char *second,
               ui_dialog_cb_t cb, void *ctx);

/* "1.2 MB" */
void ui_fmt_size(long long bytes, char *out, size_t len);

#ifdef __cplusplus
}
#endif
