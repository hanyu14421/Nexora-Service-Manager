#ifndef NX_SERVICE_H
#define NX_SERVICE_H

/* Nexora 服务管理器五态生命周期核心。
 * 设计基线见 Issue #1 第 1-3 节；状态机本身不创建进程、不碰资源。
 * 调用约定：所有被拒绝的事件不改变任何字段，返回明确错误码。 */

#include <stdbool.h>
#include <stdint.h>

/* 主生命周期状态。一个服务同时只能有一个。 */
typedef enum {
    NX_SERVICE_STOPPED = 0,
    NX_SERVICE_STARTING,
    NX_SERVICE_RUNNING,
    NX_SERVICE_STOPPING,
    NX_SERVICE_FAILED,
    NX_SERVICE_STATE_COUNT
} nx_service_state;

/* 期望状态。更新它不意味着当前状态立即改变。 */
typedef enum {
    NX_DESIRED_STOPPED = 0,
    NX_DESIRED_RUNNING,
    NX_DESIRED_COUNT
} nx_desired_state;

/* FAILED 必须保留失败阶段；其余状态该字段为 NONE。 */
typedef enum {
    NX_FAILURE_NONE = 0,
    NX_FAILURE_START,
    NX_FAILURE_RUNTIME,
    NX_FAILURE_DEPENDENCY,
    NX_FAILURE_STOP_CLEANUP,
    NX_FAILURE_STAGE_COUNT
} nx_failure_stage;

/* 生命周期事件。操作相位细分见 include/nx/operation.h。 */
typedef enum {
    NX_EVENT_START_REQUESTED = 0,
    NX_EVENT_STOP_REQUESTED,
    NX_EVENT_READY_CONFIRMED,
    NX_EVENT_START_FAILED,
    NX_EVENT_START_TIMEOUT,
    NX_EVENT_DEPENDENCY_FAILED,
    NX_EVENT_RUNTIME_EXIT,
    NX_EVENT_STOP_COMPLETED,
    NX_EVENT_CLEANUP_FAILED,
    NX_EVENT_CLEANUP_COMPLETED,
    NX_EVENT_RETRY_REQUESTED,
    NX_EVENT_RESET_REQUESTED,
    NX_EVENT_COUNT
} nx_service_event;

typedef enum {
    NX_STATUS_OK = 0,
    NX_ERR_INVALID_ARGUMENT,
    NX_ERR_ILLEGAL_TRANSITION,
    NX_ERR_CLEANUP_PENDING,
    NX_ERR_ILLEGAL_PHASE,
    NX_ERR_STALE_GENERATION,
    NX_ERR_STALE_INSTANCE,
    NX_ERR_NO_SUCH_PROCESS,
    NX_ERR_SPAWN_FAILED,
    NX_ERR_EXEC_FAILED,
    NX_ERR_SIGNAL_FAILED,
    NX_ERR_REAP_FAILED,
    NX_ERR_TIMEOUT,
    NX_ERR_UNSUPPORTED
} nx_status;

typedef struct {
    nx_service_state current;
    nx_desired_state desired;
    nx_failure_stage failure_stage;
    int32_t failure_code;      /* 诊断数据；非失败状态为 0 */
    bool cleanup_pending;      /* FAILED 且可能仍有未回收资源 */
    bool restart_after_stop;   /* STOPPING 期间收到启动需求 */
    uint64_t transition_count; /* 被接受的转换次数；不是 operation generation */
} nx_service;

void nx_service_init(nx_service *svc);

/* 提交事件；成功返回 NX_STATUS_OK 并更新状态，否则返回错误且对象不变。
 * 幂等约定：RUNNING/STARTING 再收 START_REQUESTED 只刷新期望状态；
 * STOPPED/STOPPING 再收 STOP_REQUESTED 同理。 */
nx_status nx_service_apply(nx_service *svc, nx_service_event event, int32_t error_code);

/* 不变量自检，仅用于断言/诊断，不修正任何字段。 */
bool nx_service_invariant_holds(const nx_service *svc);

const char *nx_service_state_name(nx_service_state state);
const char *nx_service_desired_name(nx_desired_state state);
const char *nx_service_failure_stage_name(nx_failure_stage stage);
const char *nx_service_event_name(nx_service_event event);
const char *nx_service_status_name(nx_status status);

#endif /* NX_SERVICE_H */
