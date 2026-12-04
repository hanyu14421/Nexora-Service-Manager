#include <time.h>

#include <nx/service.h>

#include "../src/manager/orchestrate_internal.h"
#include "test_util.h"

int __wrap_clock_gettime(clockid_t clock_id, struct timespec *tp);

/* Linker seam: every clock_gettime() in this executable fails, so the Manager
 * clock helper must report its explicit fallback instead of reading an
 * uninitialized timespec. */
int __wrap_clock_gettime(clockid_t clock_id, struct timespec *tp)
{
    (void)clock_id;
    (void)tp;
    return -1;
}

int main(void)
{
    NX_CHECK(nx_orch_now_ms() == 0);
    return nx_test_result();
}
