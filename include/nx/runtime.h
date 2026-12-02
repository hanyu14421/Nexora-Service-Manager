#ifndef NX_RUNTIME_H
#define NX_RUNTIME_H

/* 最小进程运行时：只做创建、身份校验、信号与回收，不含状态机与依赖。
 * 进程身份以 (pid, /proc/pid/stat starttime) 为准，不单凭 PID 数值判断。 */

#include <stdbool.h>
#include <stdint.h>

#include <nx/service.h>

typedef struct {
    const char *const *argv;    /* 以 NULL 结尾，argv[0] 必需 */
    const char *const *envp;    /* NULL 表示继承当前环境 */
    const char *working_dir;    /* NULL 表示不改变工作目录 */
    bool new_process_group;     /* 启动时 setpgid(0, 0) */
} nx_spawn_config;

typedef struct {
    int pid;
    uint64_t start_ticks;
    uint64_t generation;        /* 创建该实例的操作代次 */
} nx_process_handle;

typedef enum {
    NX_REAP_RUNNING = 0,
    NX_REAP_EXITED,
    NX_REAP_SIGNALED
} nx_reap_result;

/* 创建进程并同步确认 execve 成功；失败时子进程已被回收。
 * child_errno 返回 execve 失败的真实 errno。 */
nx_status nx_runtime_spawn(const nx_spawn_config *cfg, uint64_t generation,
                           nx_process_handle *out, int32_t *child_errno);

/* 身份校验 + 存在性检查；PID 被复用时返回 false。 */
bool nx_runtime_is_alive(const nx_process_handle *handle);

/* 发信号前先校验身份；进程已不存在返回 NX_ERR_NO_SUCH_PROCESS，
 * PID 已被复用返回 NX_ERR_STALE_INSTANCE。 */
nx_status nx_runtime_signal(const nx_process_handle *handle, int sig);

/* 非阻塞回收：仍存活返回 NX_REAP_RUNNING。 */
nx_status nx_runtime_reap(const nx_process_handle *handle, nx_reap_result *result, int32_t *exit_code);

#endif /* NX_RUNTIME_H */
