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

/* 收养一个非本进程子进程（Type=forking）：只校验身份，不建立 waitpid 关系。
 * 退出检测依靠 is_alive() 与 starttime 校验。 */
nx_status nx_runtime_adopt(int pid, uint64_t generation, nx_process_handle *out);

/* 同步执行一条短命令（ExecStartPre/ExecStartPost/ExecStop 等），等待其退出。
 * 超时先 TERM 再 KILL；返回 NX_ERR_TIMEOUT 时不报告退出码。 */
nx_status nx_runtime_run_sync(const nx_spawn_config *cfg, uint64_t generation,
                              int timeout_ms, int32_t *exit_code);

/* 读取 PIDFile 中的 PID（仅接受单个十进制整数）。 */
nx_status nx_runtime_read_pidfile(const char *path, int *pid);

/* NOTIFY_SOCKET 服务端：返回 fd，失败返回 -1。 */
int nx_notify_open(const char *path);
void nx_notify_close(int fd, const char *path);

/* 在 timeout_ms 内等待来自 pid 的 READY=1；其他进程消息被丢弃。 */
bool nx_notify_wait_ready(int fd, int pid, int timeout_ms);

#endif /* NX_RUNTIME_H */
