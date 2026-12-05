#define _POSIX_C_SOURCE 200809L

#include <stdbool.h>
#include <stdint.h>
#include <time.h>

#include "../src/ctl/clock.h"
#include "test_util.h"

static bool nx_fail_clock;

int __wrap_clock_gettime(clockid_t clock_id, struct timespec *tp);

int __wrap_clock_gettime(clockid_t clock_id, struct timespec *tp)
{
    (void)clock_id;
    if (nx_fail_clock) {
        return -1;
    }
    tp->tv_sec = 3;
    tp->tv_nsec = 250000000L;
    return 0;
}

int main(void)
{
    int64_t now = 77;
    nx_fail_clock = true;
    NX_CHECK(!nx_ctl_now_ms(&now));
    NX_CHECK(now == 77);

    nx_fail_clock = false;
    NX_CHECK(nx_ctl_now_ms(&now));
    NX_CHECK(now == 3250);
    NX_CHECK(!nx_ctl_now_ms(nullptr));
    return nx_test_result();
}
