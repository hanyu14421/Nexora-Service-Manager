#ifndef NX_ACTIVATION_H
#define NX_ACTIVATION_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NX_ACTIVATION_CAP 32
#define NX_ACTIVATION_UNIT_MAX 64

typedef enum {
    NX_ACTIVATION_MANUAL = 0,
    NX_ACTIVATION_DEPENDENCY,
    NX_ACTIVATION_SOCKET,
    NX_ACTIVATION_TIMER,
    NX_ACTIVATION_SOURCE_COUNT
} nx_activation_source;

typedef struct {
    nx_activation_source source;
    char unit[NX_ACTIVATION_UNIT_MAX];
    /* Opaque trigger identity: socket descriptor/unit, timer id, or the parent
     * generation that requested a dependency activation. */
    uint64_t trigger_id;
    uint64_t parent_generation;
    /* Absolute monotonic deadline; only TIMER is deadline-gated. */
    uint64_t deadline_ms;
    /* Non-zero requests the caller to resubmit after each successful run. */
    uint32_t repeat_ms;
} nx_activation_request;

typedef enum {
    NX_ACTIVATION_NONE = 0,
    NX_ACTIVATION_READY,
    NX_ACTIVATION_COALESCED,
    NX_ACTIVATION_FULL,
    NX_ACTIVATION_INVALID,
    NX_ACTIVATION_EXHAUSTED
} nx_activation_decision;

typedef struct {
    bool coalesce_unit;
    bool coalesce_trigger;
    bool deadline_gated;
    bool repeatable;
    uint8_t priority;
} nx_activation_policy;

typedef struct {
    nx_activation_request request;
    uint64_t token;
    uint64_t sequence;
    bool occupied;
} nx_activation_slot;

typedef struct {
    nx_activation_slot slots[NX_ACTIVATION_CAP];
    uint64_t next_token;
    uint64_t next_sequence;
    size_t pending;
} nx_activation_scheduler;

const nx_activation_policy *nx_activation_policy_for(nx_activation_source source);
const char *nx_activation_source_name(nx_activation_source source);
bool nx_activation_request_valid(const nx_activation_request *request);

void nx_activation_scheduler_init(nx_activation_scheduler *scheduler);

/* Admission only. Coalesced means an existing slot was updated by the source
 * policy; READY means a new slot was created. */
[[nodiscard]] nx_activation_decision nx_activation_submit(nx_activation_scheduler *scheduler,
                                                          const nx_activation_request *request,
                                                          uint64_t *out_token);

/* Remove the highest-priority ready activation. TIMER slots are invisible
 * until their deadline. Returns NONE without mutation when nothing is ready. */
[[nodiscard]] nx_activation_decision nx_activation_take(nx_activation_scheduler *scheduler,
                                                        uint64_t now_ms,
                                                        nx_activation_request *out,
                                                        uint64_t *out_token);

bool nx_activation_contains(const nx_activation_scheduler *scheduler, const char *unit,
                            nx_activation_source source);
size_t nx_activation_pending(const nx_activation_scheduler *scheduler);
bool nx_activation_scheduler_valid(const nx_activation_scheduler *scheduler);

#ifdef __cplusplus
}
#endif

#endif
