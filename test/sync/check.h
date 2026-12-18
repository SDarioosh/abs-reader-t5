/* Minimal test macros for the sync/ABS host tests: each failed check prints where and
 * counts; main() returns the failure count through CHECK_DONE(). */
#pragma once

#include <math.h>
#include <stdio.h>
#include <string.h>

static int check_failures;

#define CHECK(cond)                                                                    \
    do {                                                                               \
        if (!(cond)) {                                                                 \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond);   \
            check_failures++;                                                          \
        }                                                                              \
    } while (0)

#define CHECK_EQ_INT(a, b)                                                             \
    do {                                                                               \
        long long va_ = (long long)(a), vb_ = (long long)(b);                          \
        if (va_ != vb_) {                                                              \
            fprintf(stderr, "%s:%d: %s == %s failed: %lld != %lld\n", __FILE__,        \
                    __LINE__, #a, #b, va_, vb_);                                       \
            check_failures++;                                                          \
        }                                                                              \
    } while (0)

#define CHECK_EQ_STR(a, b)                                                             \
    do {                                                                               \
        const char *sa_ = (a), *sb_ = (b);                                             \
        if (!sa_ || !sb_ || strcmp(sa_, sb_) != 0) {                                   \
            fprintf(stderr, "%s:%d: %s == %s failed: \"%s\" != \"%s\"\n", __FILE__,    \
                    __LINE__, #a, #b, sa_ ? sa_ : "(null)", sb_ ? sb_ : "(null)");     \
            check_failures++;                                                          \
        }                                                                              \
    } while (0)

#define CHECK_NEAR(a, b, eps)                                                          \
    do {                                                                               \
        double da_ = (a), db_ = (b);                                                   \
        if (fabs(da_ - db_) > (eps)) {                                                 \
            fprintf(stderr, "%s:%d: %s ~= %s failed: %g != %g\n", __FILE__, __LINE__,  \
                    #a, #b, da_, db_);                                                 \
            check_failures++;                                                          \
        }                                                                              \
    } while (0)

#define CHECK_CONTAINS(hay, needle)                                                    \
    do {                                                                               \
        const char *h_ = (hay);                                                        \
        if (!h_ || !strstr(h_, (needle))) {                                            \
            fprintf(stderr, "%s:%d: \"%s\" does not contain \"%s\"\n", __FILE__,       \
                    __LINE__, h_ ? h_ : "(null)", (needle));                           \
            check_failures++;                                                          \
        }                                                                              \
    } while (0)

#define RUN(test)                                                                      \
    do {                                                                               \
        int before_ = check_failures;                                                  \
        test();                                                                        \
        printf("%s %s\n", check_failures == before_ ? "ok  " : "FAIL", #test);         \
    } while (0)

#define CHECK_DONE()                                                                   \
    do {                                                                               \
        if (check_failures) fprintf(stderr, "%d check(s) failed\n", check_failures);   \
        return check_failures ? 1 : 0;                                                 \
    } while (0)
