#ifndef NX_OPERATION_H
#define NX_OPERATION_H

/* Operation / Phase 模型（Issue #1 §4）：主状态、操作、相位三者分离。
 * 每个操作携带单调递增的 generation，所有异步结果必须回带该代次。 */

#include <stdbool.h>
#include <stdint.h>

#include <nx/service.h>

typedef enum {
    NX_OP_KIND_NONE = 0,
    NX_OP_KIND_START,
    NX_OP_KIND_STOP,
    NX_OP_KIND_RESTART,
    NX_OP_KIND_RELOAD
} nx_operation_kind;

typedef enum {
    NX_PHASE_NONE = 0,
    /* Start */
    NX_PHASE_VALIDATE,
    NX_PHASE_WAIT_DEPS,
    NX_PHASE_PREPARE,
    NX_PHASE_EXEC_START,
    NX_PHASE_WAIT_READY,
    NX_PHASE_START_COMPLETE,
    /* Stop */
    NX_PHASE_QUIESCE,
    NX_PHASE_EXEC_STOP,
    NX_PHASE_SEND_TERM,
    NX_PHASE_WAIT_EXIT,
    NX_PHASE_SEND_KILL,
    NX_PHASE_REAP,
    NX_PHASE_RELEASE,
    NX_PHASE_STOP_COMPLETE,
    NX_PHASE_FAILED
} nx_operation_phase;

typedef struct {
    nx_operation_kind kind;
    nx_operation_phase phase;
    uint64_t generation;
} nx_operation;

void nx_operation_init(nx_operation *op);

/* 开一个新操作：代次由调用方持有的计数器递增生成（不能依赖进程内存计数器）。 */
nx_status nx_operation_begin(nx_operation *op, nx_operation_kind kind, uint64_t *generation_counter);

/* 严格按序列推进，不允许跳相位；非法相位返回 NX_ERR_ILLEGAL_PHASE。 */
nx_status nx_operation_advance(nx_operation *op, nx_operation_phase next);

/* 异步结果回带代次时必须先校验，不匹配即 NX_ERR_STALE_GENERATION。 */
nx_status nx_operation_charge(nx_operation *op, uint64_t generation);

nx_status nx_operation_fail(nx_operation *op);

bool nx_operation_is_terminal(const nx_operation *op);

const char *nx_operation_kind_name(nx_operation_kind kind);
const char *nx_operation_phase_name(nx_operation_phase phase);

#endif /* NX_OPERATION_H */
