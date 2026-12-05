#ifndef NX_CTL_CLOCK_H
#define NX_CTL_CLOCK_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Monotonic milliseconds for CLI deadlines. Returns false without modifying
 * *out when the clock source is unavailable; callers must fail explicitly. */
[[nodiscard]] bool nx_ctl_now_ms(int64_t *out);

#ifdef __cplusplus
}
#endif

#endif
