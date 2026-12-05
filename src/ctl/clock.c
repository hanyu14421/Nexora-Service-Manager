#define _POSIX_C_SOURCE 200809L

#include <stddef.h>
#include <time.h>

#include "clock.h"

bool nx_ctl_now_ms(int64_t *out)
{
    if (out == nullptr) {
        return false;
    }
    struct timespec ts = {0};
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return false;
    }
    *out = (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
    return true;
}
