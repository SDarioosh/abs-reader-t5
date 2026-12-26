/* Dictionary lookups for the reading page (docs/DESIGN.md "Dictionary"). Pure C over stdio and
 * miniz's tinfl; host-tested (test/book/test_dict.c).
 *
 * The dictionary is a StarDict dictionary in /sdcard/abs-reader/dict/: <name>.ifo, <name>.idx,
 * <name>.dict or <name>.dict.dz (dictzip), and an optional <name>.syn (other forms of a word).
 * tools/make_dict.py makes one from WordNet; KOReader's StarDict dictionaries work too.
 *
 * Memory: the .idx and .syn stay on the card. Opening keeps one file offset for every
 * RD_DICT_STRIDE-th entry (about 13 KB for WordNet's 210 000 entries, from PSRAM), read from
 * <name>.rdx or, when that is missing or doesn't match, by one pass over the files (then saved
 * there). A lookup is a binary search over those offsets (a dozen small reads) and a scan of
 * at most RD_DICT_STRIDE entries; files are opened per lookup, so none stays open. A dictzip
 * chunk (about 58 KB) is inflated into a PSRAM buffer, kept for the next lookup. */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define RD_DICT_STRIDE 64
#define RD_DICT_WORD_MAX 64       /* bytes of a looked-up word, NUL included */
#define RD_DICT_MAX_CANDIDATES 24 /* forms tried for one touched word */

typedef struct rd_dict rd_dict_t;

/* Opens the first dictionary (by .ifo file name) in dir. NULL with a one-line reason in err:
 * "no dictionary" when the folder has no .ifo, else what is wrong with it. */
rd_dict_t *rd_dict_open(const char *dir, char *err, size_t err_len);
void rd_dict_close(rd_dict_t *d);
/* True when the dictionary in dir has no .rdx yet, so rd_dict_open will read its whole .idx
 * (seconds on the card). A stale .rdx isn't seen here (open rebuilds it). */
bool rd_dict_needs_index(const char *dir);
/* dir holds a dictionary (an .ifo): rd_dict_open would try it. */
bool rd_dict_present(const char *dir);

const char *rd_dict_name(const rd_dict_t *d); /* the .ifo's bookname (or its file name) */
uint32_t rd_dict_word_count(const rd_dict_t *d);
/* True when open had to read the whole .idx (no usable .rdx): the first open of a new
 * dictionary, which takes a few seconds on the card. */
bool rd_dict_index_built(const rd_dict_t *d);

typedef struct {
    char head[RD_DICT_WORD_MAX]; /* the entry's headword ("run" for "ran") */
    char *text;                  /* the definition, plain text with '\n' line breaks */
    size_t len;
    bool cut;                    /* longer than the buffer: ends with "…" */
} rd_dict_result_t;

/* Looks up a word as it stands in a book (cleaned with rd_dict_clean_word first). Its own
 * forms come first (as written, lower case, without a possessive 's), each giving the entries
 * with that headword (exact case first, then other cases) and the entries the .syn file points
 * to from it ("ran" -> run, "saw" -> saw and see). When none is in the dictionary, the
 * inflections are undone in the order of rd_dict_candidates and the first form found is the
 * answer ("houses" -> house). At most RD_DICT_MAX_HEADS headwords; out->head is the first, and
 * a later one starts its part of the text with its name on a line of its own.
 * Returns 1 found, 0 not in the dictionary, -1 a read error (err filled). */
#define RD_DICT_MAX_HEADS 3
int rd_dict_lookup(rd_dict_t *d, const char *word, char *text, size_t text_cap, rd_dict_result_t *out,
                   char *err, size_t err_len);

/* The same for exactly this form (case-insensitive, exact case first), no other forms tried. */
int rd_dict_lookup_exact(rd_dict_t *d, const char *key, char *text, size_t text_cap, rd_dict_result_t *out,
                         char *err, size_t err_len);

/* A word from a book's text, ready to look up: curly apostrophes become ', the hyphens U+2010
 * and U+2011 become -, soft hyphens and zero-width characters go, ligatures (U+FB00..FB04)
 * are spelt out, leading and trailing apostrophes and dots are dropped. len bytes of in; out gets at most cap-1 bytes. */
void rd_dict_clean_word(const char *in, size_t len, char *out, size_t cap);

/* The forms of a cleaned word to try, in order: itself, lower case, without a possessive 's,
 * with æ and œ spelt out (ae, oe: "œuvre" -> oeuvre), a hyphenated compound open ("ice-cream"
 * -> ice cream), then English inflections undone (WordNet's morphy rules: houses -> house, carried -> carry,
 * running -> run, bigger -> big, happily -> happy ...). Returns how many (at most max), no
 * form twice; *own (may be NULL) gets how many of them are the word's own forms (the rest are
 * inflections undone). */
int rd_dict_candidates(const char *word, char out[][RD_DICT_WORD_MAX], int max, int *own);

/* StarDict's order: ASCII case-insensitive, then byte order (g_ascii_strcasecmp, strcmp). */
int rd_dict_cmp(const char *a, const char *b);

#ifdef __cplusplus
}
#endif
