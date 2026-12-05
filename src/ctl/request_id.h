#ifndef NX_CTL_REQUEST_ID_H
#define NX_CTL_REQUEST_ID_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Allocate the next CLI correlation ID. The low 32 bits are a process-local
 * sequence; the high 32 bits carry the PID. A zero sequence would make the ID
 * indistinguishable from "legacy/no ID", and UINT32_MAX is the last usable
 * value. Returns false without touching either output after exhaustion. */
[[nodiscard]] bool nx_ctl_request_id_next(uint32_t *sequence, uint64_t *out);

#ifdef __cplusplus
}
#endif

#endif
