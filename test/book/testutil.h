/* Shared helpers for the book host tests: checks, temp dirs, converting a test EPUB, PNG. */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "rd_book.h"
#include "rd_layout.h"

extern int t_failures;

#define CHECK(cond)                                                                    \
    do {                                                                               \
        if (!(cond)) {                                                                 \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond);   \
            t_failures++;                                                              \
        }                                                                              \
    } while (0)

#define CHECK_EQ_INT(a, b)                                                             \
    do {                                                                               \
        long long va_ = (long long)(a), vb_ = (long long)(b);                          \
        if (va_ != vb_) {                                                              \
            fprintf(stderr, "%s:%d: %s == %s failed: %lld != %lld\n", __FILE__,        \
                    __LINE__, #a, #b, va_, vb_);                                       \
            t_failures++;                                                              \
        }                                                                              \
    } while (0)

#define CHECK_EQ_STR(a, b)                                                             \
    do {                                                                               \
        const char *sa_ = (a), *sb_ = (b);                                             \
        if (!sa_ || !sb_ || strcmp(sa_, sb_) != 0) {                                   \
            fprintf(stderr, "%s:%d: %s == %s failed: \"%s\" != \"%s\"\n", __FILE__,    \
                    __LINE__, #a, #b, sa_ ? sa_ : "(null)", sb_ ? sb_ : "(null)");     \
            t_failures++;                                                              \
        }                                                                              \
    } while (0)

#define CHECK_CONTAINS(hay, needle)                                                    \
    do {                                                                               \
        const char *h_ = (hay);                                                        \
        if (!h_ || !strstr(h_, (needle))) {                                            \
            fprintf(stderr, "%s:%d: \"%s\" does not contain \"%s\"\n", __FILE__,       \
                    __LINE__, h_ ? h_ : "(null)", (needle));                           \
            t_failures++;                                                              \
        }                                                                              \
    } while (0)

#define T_DONE()                                                                       \
    do {                                                                               \
        if (t_failures) {                                                              \
            fprintf(stderr, "%d check(s) failed\n", t_failures);                       \
        }                                                                              \
        return t_failures ? 1 : 0;                                                     \
    } while (0)

/* argv[1] = EPUB dir, argv[2] = work dir (emptied). */
void t_setup(int argc, char **argv);
extern const char *t_epubs, *t_work;
void t_rm_rf(const char *path);
void t_mkdir_p(const char *path);
/* Converts <t_epubs>/<name> into <t_work>/<name>.cache; returns 0 or -1 (err filled). */
int t_convert(const char *name, char *cache_dir, size_t cap, char *err, size_t err_len);
rd_book_t *t_open(const char *name, char *cache_dir, size_t cap);
double t_now(void);
/* 8-bit grey portrait image -> PNG. */
int t_write_png(const char *path, const uint8_t *img, int w, int h);
/* Default geometry: 540 x 960 portrait with a 36 px footer. */
rd_page_geom_t t_geom(void);
