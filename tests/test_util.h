#ifndef NX_TEST_UTIL_H
#define NX_TEST_UTIL_H

#include <stdio.h>

static int nx_test_failures;

#define NX_CHECK(condition)                                                            \
    do {                                                                               \
        if (!(condition)) {                                                            \
            (void)fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__,     \
                          #condition);                                                 \
            nx_test_failures++;                                                        \
        }                                                                              \
    } while (0)

#define NX_CHECK_STR(actual, expected)                                                 \
    do {                                                                               \
        const char *nx_actual_ = (actual);                                             \
        const char *nx_expected_ = (expected);                                         \
        if (nx_actual_ == nullptr || nx_expected_ == nullptr ||                        \
            strcmp(nx_actual_, nx_expected_) != 0) {                                   \
            (void)fprintf(stderr, "%s:%d: expected \"%s\", got \"%s\"\n", __FILE__,    \
                          __LINE__, nx_expected_ ? nx_expected_ : "(null)",            \
                          nx_actual_ ? nx_actual_ : "(null)");                         \
            nx_test_failures++;                                                        \
        }                                                                              \
    } while (0)

static int nx_test_result(void)
{
    if (nx_test_failures != 0) {
        (void)fprintf(stderr, "%d checks failed\n", nx_test_failures);
        return 1;
    }
    return 0;
}

#endif
