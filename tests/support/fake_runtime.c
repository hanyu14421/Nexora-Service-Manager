#include <stdbool.h>
#include <stddef.h>
#include <string.h>

#include <nx/runtime.h>

#include "fake_runtime.h"

#define NX_FAKE_PROCESS_MAX 64

typedef struct {
    bool used;
    bool alive;
    bool auto_exit;
    bool reaped;
    int pid;
    int pgid;
    int signal_number;
    int32_t exit_code;
    unsigned running_polls;
    uint64_t start_ticks;
    uint64_t generation;
} nx_fake_process;

static nx_fake_process processes[NX_FAKE_PROCESS_MAX];
static int next_pid;
static bool fail_spawn;
static int32_t spawn_errno;
static bool next_auto_exit;
static int32_t next_exit_code;
static unsigned next_running_polls;
static int pidfile_value;
static int notify_pid;
static bool notify_ready;
static bool hold_reap_after_signal;
static int last_signal;
static unsigned spawn_count;

static nx_fake_process *find_process(int pid)
{
    for (size_t i = 0; i < NX_FAKE_PROCESS_MAX; ++i) {
        if (processes[i].used && processes[i].pid == pid) {
            return &processes[i];
        }
    }
    return nullptr;
}

void nx_fake_runtime_reset(void)
{
    memset(processes, 0, sizeof processes);
    next_pid = 1000;
    fail_spawn = false;
    spawn_errno = 0;
    next_auto_exit = false;
    next_exit_code = 0;
    next_running_polls = 0;
    pidfile_value = 0;
    notify_pid = 0;
    notify_ready = false;
    hold_reap_after_signal = false;
    last_signal = 0;
    spawn_count = 0;
}

void nx_fake_runtime_fail_next_spawn(int32_t child_errno)
{
    fail_spawn = true;
    spawn_errno = child_errno;
}

void nx_fake_runtime_next_spawn_exit(int32_t exit_code, unsigned running_polls)
{
    next_auto_exit = true;
    next_exit_code = exit_code;
    next_running_polls = running_polls;
}

void nx_fake_runtime_set_pidfile(int pid)
{
    pidfile_value = pid;
}

void nx_fake_runtime_set_notify_ready(int pid)
{
    notify_pid = pid;
    notify_ready = true;
}

void nx_fake_runtime_hold_reap_after_signal(bool hold)
{
    hold_reap_after_signal = hold;
}

int nx_fake_runtime_last_signal(void)
{
    return last_signal;
}

unsigned nx_fake_runtime_spawn_count(void)
{
    return spawn_count;
}

nx_status nx_runtime_spawn(const nx_spawn_config *cfg, uint64_t generation,
                           nx_process_handle *out, int32_t *child_errno)
{
    if (cfg == nullptr || cfg->argv == nullptr || cfg->argv[0] == nullptr ||
        out == nullptr || generation == 0) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (child_errno != nullptr) {
        *child_errno = 0;
    }
    if (fail_spawn) {
        fail_spawn = false;
        if (child_errno != nullptr) {
            *child_errno = spawn_errno;
        }
        return NX_ERR_EXEC_FAILED;
    }

    nx_fake_process *process = nullptr;
    for (size_t i = 0; i < NX_FAKE_PROCESS_MAX; ++i) {
        if (!processes[i].used) {
            process = &processes[i];
            break;
        }
    }
    if (process == nullptr) {
        return NX_ERR_SPAWN_FAILED;
    }

    memset(process, 0, sizeof *process);
    process->used = true;
    process->alive = true;
    process->pid = next_pid++;
    process->pgid = cfg->new_process_group ? process->pid : 0;
    process->start_ticks = (uint64_t)process->pid + 100;
    process->generation = generation;
    process->auto_exit = next_auto_exit;
    process->exit_code = next_exit_code;
    process->running_polls = next_running_polls;
    next_auto_exit = false;
    next_exit_code = 0;
    next_running_polls = 0;
    spawn_count += 1;

    out->pid = process->pid;
    out->start_ticks = process->start_ticks;
    out->generation = generation;
    return NX_STATUS_OK;
}

bool nx_runtime_is_alive(const nx_process_handle *handle)
{
    if (handle == nullptr || handle->pid <= 0) {
        return false;
    }
    nx_fake_process *process = find_process(handle->pid);
    if (process == nullptr || process->start_ticks != handle->start_ticks) {
        return false;
    }
    if (process->auto_exit && process->running_polls == 0) {
        return false;
    }
    return process->alive;
}

nx_status nx_runtime_signal(const nx_process_handle *handle, int sig)
{
    if (handle == nullptr || handle->pid <= 0) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    nx_fake_process *process = find_process(handle->pid);
    if (process == nullptr || !process->alive) {
        return NX_ERR_NO_SUCH_PROCESS;
    }
    if (process->start_ticks != handle->start_ticks) {
        return NX_ERR_STALE_INSTANCE;
    }
    process->alive = false;
    process->signal_number = sig;
    last_signal = sig;
    return NX_STATUS_OK;
}

nx_status nx_runtime_reap(const nx_process_handle *handle, nx_reap_result *result,
                          int32_t *exit_code)
{
    if (handle == nullptr || result == nullptr) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    nx_fake_process *process = find_process(handle->pid);
    if (process == nullptr || process->start_ticks != handle->start_ticks ||
        process->reaped) {
        return NX_ERR_NO_SUCH_PROCESS;
    }

    if (hold_reap_after_signal && process->signal_number != 0) {
        *result = NX_REAP_RUNNING;
        return NX_STATUS_OK;
    }
    if (process->auto_exit && process->running_polls > 0) {
        process->running_polls -= 1;
        *result = NX_REAP_RUNNING;
        return NX_STATUS_OK;
    }
    if (process->alive && !process->auto_exit) {
        *result = NX_REAP_RUNNING;
        return NX_STATUS_OK;
    }

    process->alive = false;
    process->reaped = true;
    if (process->signal_number != 0) {
        *result = NX_REAP_SIGNALED;
        if (exit_code != nullptr) {
            *exit_code = process->signal_number;
        }
        return NX_STATUS_OK;
    }

    *result = NX_REAP_EXITED;
    if (exit_code != nullptr) {
        *exit_code = process->exit_code;
    }
    return NX_STATUS_OK;
}

nx_status nx_runtime_adopt(int pid, uint64_t generation, nx_process_handle *out)
{
    if (pid <= 0 || generation == 0 || out == nullptr) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    nx_fake_process *process = find_process(pid);
    if (process == nullptr || !process->alive) {
        return NX_ERR_NO_SUCH_PROCESS;
    }
    out->pid = process->pid;
    out->start_ticks = process->start_ticks;
    out->generation = generation;
    return NX_STATUS_OK;
}

nx_status nx_runtime_kill_group(int pgid, int sig)
{
    if (pgid <= 1) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    bool found = false;
    for (size_t i = 0; i < NX_FAKE_PROCESS_MAX; ++i) {
        nx_fake_process *process = &processes[i];
        if (!process->used || !process->alive || process->pgid != pgid) {
            continue;
        }
        process->alive = false;
        process->signal_number = sig;
        found = true;
    }
    if (!found) {
        return NX_ERR_NO_SUCH_PROCESS;
    }
    last_signal = sig;
    return NX_STATUS_OK;
}

bool nx_runtime_group_alive(int pgid)
{
    if (pgid <= 1) {
        return false;
    }
    for (size_t i = 0; i < NX_FAKE_PROCESS_MAX; ++i) {
        if (processes[i].used && processes[i].alive && processes[i].pgid == pgid) {
            return true;
        }
    }
    return false;
}

nx_status nx_runtime_read_pidfile(const char *path, int *pid)
{
    if (path == nullptr || pid == nullptr || pidfile_value <= 0) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    *pid = pidfile_value;
    return NX_STATUS_OK;
}

int nx_notify_open(const char *path)
{
    return path != nullptr && path[0] != '\0' ? 77 : -1;
}

void nx_notify_close(int fd, const char *path)
{
    (void)fd;
    (void)path;
}

bool nx_notify_wait_ready(int fd, int pid, int timeout_ms)
{
    (void)fd;
    (void)timeout_ms;
    if (!notify_ready || (notify_pid != 0 && notify_pid != pid)) {
        return false;
    }
    notify_ready = false;
    return true;
}

bool nx_notify_poll_ready(int fd, int pid)
{
    return nx_notify_wait_ready(fd, pid, 0);
}
