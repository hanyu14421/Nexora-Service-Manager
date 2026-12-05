#define _POSIX_C_SOURCE 200809L

#include <stddef.h>
#include <unistd.h>

#include "request_id.h"

bool nx_ctl_request_id_next(uint32_t *sequence, uint64_t *out)
{
    if (sequence == nullptr || out == nullptr || *sequence == UINT32_MAX) {
        return false;
    }
    (*sequence)++;
    *out = ((uint64_t)(uint32_t)getpid() << 32u) | *sequence;
    return *out != 0;
}
