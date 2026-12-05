#ifndef NX_OPERATION_H
#define NX_OPERATION_H

#include <stdbool.h>
#include <stdint.h>

#include <nx/service.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    NX_OP_KIND_NONE = 0,
    NX_OP_KIND_START,
    NX_OP_KIND_STOP,
    /* Control-plane intent only. nx_operation_begin() rejects RESTART because
     * the scheduler implements it as a STOP operation followed by START. */
    NX_OP_KIND_RESTART,
    NX_OP_KIND_RELOAD
} nx_operation_kind;

typedef enum {
    NX_PHASE_NONE = 0,
    NX_PHASE_VALIDATE,
    NX_PHASE_WAIT_DEPS,
    NX_PHASE_PREPARE,
    NX_PHASE_EXEC_START,
    NX_PHASE_WAIT_READY,
    NX_PHASE_START_COMPLETE,
    NX_PHASE_QUIESCE,
    NX_PHASE_EXEC_STOP,
    NX_PHASE_SEND_TERM,
    NX_PHASE_WAIT_EXIT,
    NX_PHASE_SEND_KILL,
    NX_PHASE_REAP,
    NX_PHASE_RELEASE,
    NX_PHASE_STOP_COMPLETE,
    NX_PHASE_RELOAD_EXEC,
    NX_PHASE_RELOAD_COMPLETE,
    NX_PHASE_FAILED
} nx_operation_phase;

typedef struct {
    nx_operation_kind kind;
    nx_operation_phase phase;
    uint64_t generation;
} nx_operation;

void nx_operation_init(nx_operation *op);

nx_status nx_operation_begin(nx_operation *op, nx_operation_kind kind, uint64_t *generation_counter);

nx_status nx_operation_advance(nx_operation *op, nx_operation_phase next);

nx_status nx_operation_charge(nx_operation *op, uint64_t generation);

nx_status nx_operation_fail(nx_operation *op);

bool nx_operation_is_terminal(const nx_operation *op);

const char *nx_operation_kind_name(nx_operation_kind kind);
const char *nx_operation_phase_name(nx_operation_phase phase);

#ifdef __cplusplus
}
#endif

#endif
