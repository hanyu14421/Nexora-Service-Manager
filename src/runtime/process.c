#undef _POSIX_C_SOURCE
#undef _DEFAULT_SOURCE
#define _GNU_SOURCE
#define _DEFAULT_SOURCE

#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <nx/capability.h>
#include <nx/runtime.h>

extern char **environ;

#define NX_SPAWN_EXEC_CONFIRM_MS 5000

static int64_t nx_spawn_now_ms(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return (int64_t)ts.tv_sec * 1000 + (int64_t)(ts.tv_nsec / 1000000);
}

static void nx_write_int(int fd, int value)
{
    ssize_t written = write(fd, &value, sizeof value);
    (void)written;
}

static bool nx_read_start_ticks(int pid, uint64_t *out)
{
    char path[64];
    if (snprintf(path, sizeof path, "/proc/%d/stat", pid) < 0) {
        return false;
    }

    FILE *file = fopen(path, "r");
    if (file == nullptr) {
        return false;
    }
    char buffer[1024];
    size_t count = fread(buffer, 1, sizeof buffer - 1, file);
    (void)fclose(file);
    if (count == 0) {
        return false;
    }
    buffer[count] = '\0';

    /* comm 字段可能含空格与括号，从最后一个 ')' 之后开始数 */
    char *last_paren = strrchr(buffer, ')');
    if (last_paren == nullptr) {
        return false;
    }

    const char *cursor = last_paren + 1;
    int field = 3;
    const int value_field = 22;
    while (field <= value_field) {
        while (*cursor == ' ' || *cursor == '\t') {
            cursor++;
        }
        if (*cursor == '\0' || *cursor == '\n') {
            return false;
        }
        const char *token = cursor;
        while (*cursor != ' ' && *cursor != '\t' && *cursor != '\n' && *cursor != '\0') {
            cursor++;
        }
        if (field == value_field) {
            char *end = nullptr;
            unsigned long long value = strtoull(token, &end, 10);
            if (end == token) {
                return false;
            }
            *out = (uint64_t)value;
            return true;
        }
        field++;
    }
    return false;
}

nx_status nx_runtime_spawn(const nx_spawn_config *cfg, uint64_t generation,
                           nx_process_handle *out, int32_t *child_errno)
{
    if (cfg == nullptr || cfg->argv == nullptr || cfg->argv[0] == nullptr || out == nullptr) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (generation == 0) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (child_errno != nullptr) {
        *child_errno = 0;
    }

    int fds[2];
    if (pipe(fds) != 0) {
        return NX_ERR_SPAWN_FAILED;
    }
    if (fcntl(fds[1], F_SETFD, FD_CLOEXEC) != 0) {
        (void)close(fds[0]);
        (void)close(fds[1]);
        return NX_ERR_SPAWN_FAILED;
    }

    pid_t pid = fork();
    if (pid < 0) {
        (void)close(fds[0]);
        (void)close(fds[1]);
        return NX_ERR_SPAWN_FAILED;
    }

    if (pid == 0) {
        (void)close(fds[0]);
        if (cfg->new_process_group && setpgid(0, 0) != 0) {
            nx_write_int(fds[1], errno);
            _exit(127);
        }
        if (cfg->working_dir != nullptr && chdir(cfg->working_dir) != 0) {
            nx_write_int(fds[1], errno);
            _exit(127);
        }
        if (cfg->target_gid >= 0 || cfg->target_uid >= 0) {
            const gid_t gid = cfg->target_gid >= 0 ? (gid_t)cfg->target_gid : getgid();
            const uid_t uid = cfg->target_uid >= 0 ? (uid_t)cfg->target_uid : getuid();
            if (geteuid() == 0 && cfg->target_user != nullptr) {
                if (initgroups(cfg->target_user, gid) != 0) {
                    nx_write_int(fds[1], errno);
                    _exit(127);
                }
            } else if (geteuid() == 0) {
                if (setgroups(0, nullptr) != 0) {
                    nx_write_int(fds[1], errno);
                    _exit(127);
                }
            }
            if (setgid(gid) != 0) {
                nx_write_int(fds[1], errno);
                _exit(127);
            }
            if (setuid(uid) != 0) {
                nx_write_int(fds[1], errno);
                _exit(127);
            }
        }
        execve(cfg->argv[0], (char *const *)cfg->argv,
               (char *const *)(cfg->envp != nullptr ? cfg->envp : (const char *const *)environ));
        nx_write_int(fds[1], errno);
        _exit(127);
    }

    (void)close(fds[1]);
    (void)fcntl(fds[0], F_SETFL, O_NONBLOCK);

    int32_t exec_error = 0;
    ssize_t got = 0;
    bool confirm_timeout = false;
    bool confirm_error = false;
    const int64_t deadline = nx_spawn_now_ms() + NX_SPAWN_EXEC_CONFIRM_MS;
    for (;;) {
        const int64_t remaining = deadline - nx_spawn_now_ms();
        if (remaining <= 0) {
            confirm_timeout = true;
            break;
        }
        struct pollfd pfd;
        pfd.fd = fds[0];
        pfd.events = POLLIN;
        pfd.revents = 0;
        const int ready = poll(&pfd, 1, (int)remaining);
        if (ready < 0) {
            if (errno == EINTR) {
                continue;
            }
            confirm_error = true;
            break;
        }
        if (ready == 0) {
            confirm_timeout = true;
            break;
        }
        got = read(fds[0], &exec_error, sizeof exec_error);
        if (got > 0 || got == 0) {
            break;
        }
        if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) {
            continue;
        }
        break;
    }
    (void)close(fds[0]);

    if (confirm_timeout || confirm_error) {
        /* A child that never reaches exec must not hold the manager loop in a
         * blocking read (NSS/initgroups or a stuck pre-exec hook). Kill it and
         * return an explicit spawn failure. */
        (void)kill(pid, SIGKILL);
        int status = 0;
        (void)waitpid(pid, &status, 0);
        if (child_errno != nullptr) {
            *child_errno = confirm_timeout ? ETIMEDOUT : EIO;
        }
        return NX_ERR_SPAWN_FAILED;
    }
    if (got > 0) {
        int status = 0;
        (void)waitpid(pid, &status, 0);
        if (child_errno != nullptr) {
            *child_errno = exec_error;
        }
        return NX_ERR_EXEC_FAILED;
    }
    if (got < 0) {
        (void)kill(pid, SIGKILL);
        int status = 0;
        (void)waitpid(pid, &status, 0);
        return NX_ERR_SPAWN_FAILED;
    }

    uint64_t start_ticks = 0;
    if (!nx_read_start_ticks((int)pid, &start_ticks) &&
        nx_capabilities_get()->proc_starttime) {
        (void)kill(pid, SIGKILL);
        int status = 0;
        (void)waitpid(pid, &status, 0);
        return NX_ERR_SPAWN_FAILED;
    }

    out->pid = (int)pid;
    out->start_ticks = start_ticks;
    out->generation = generation;
    return NX_STATUS_OK;
}

static bool nx_pid_alive(int pid)
{
    if (kill(pid, 0) == 0) {
        return true;
    }
    return errno == EPERM;
}

static nx_status nx_check_starttime(const nx_process_handle *handle,
                                      bool *process_missing)
{
    *process_missing = false;
    if (!nx_capabilities_get()->proc_starttime) {
        return NX_STATUS_OK;
    }
    if (handle->start_ticks == 0) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    uint64_t current = 0;
    if (!nx_read_start_ticks(handle->pid, &current)) {
        *process_missing = true;
        return NX_STATUS_OK;
    }
    return current == handle->start_ticks ? NX_STATUS_OK : NX_ERR_STALE_INSTANCE;
}

bool nx_runtime_is_alive(const nx_process_handle *handle)
{
    if (handle == nullptr || handle->pid <= 0) {
        return false;
    }
    if (!nx_capabilities_get()->proc_starttime) {
        return nx_pid_alive(handle->pid);
    }
    if (handle->start_ticks == 0) {
        return false;
    }
    uint64_t current = 0;
    if (!nx_read_start_ticks(handle->pid, &current)) {
        return false;
    }
    return current == handle->start_ticks;
}

nx_status nx_runtime_signal(const nx_process_handle *handle, int sig)
{
    if (handle == nullptr || handle->pid <= 0 || sig < 0) {
        return NX_ERR_INVALID_ARGUMENT;
    }

    const nx_capabilities *caps = nx_capabilities_get();
    int pidfd = -1;
#ifdef SYS_pidfd_open
    if (caps->pidfd) {
        pidfd = (int)syscall(SYS_pidfd_open, handle->pid, 0);
        if (pidfd < 0 && errno == ESRCH) {
            return NX_ERR_NO_SUCH_PROCESS;
        }
        /* ENOSYS / any other failure falls back to the starttime check and
         * kill(pid), preserving the degraded contract. */
    }
#endif

    bool process_missing = false;
    nx_status status = nx_check_starttime(handle, &process_missing);
    if (status != NX_STATUS_OK || process_missing) {
        if (pidfd >= 0) {
            (void)close(pidfd);
        }
        return process_missing ? NX_ERR_NO_SUCH_PROCESS : status;
    }

    int sent;
#ifdef SYS_pidfd_send_signal
    if (pidfd >= 0) {
        sent = (int)syscall(SYS_pidfd_send_signal, pidfd, sig, NULL, 0);
        (void)close(pidfd);
    } else {
        sent = kill(handle->pid, sig);
    }
#else
    if (pidfd >= 0) {
        (void)close(pidfd);
    }
    sent = kill(handle->pid, sig);
#endif
    if (sent != 0) {
        return errno == ESRCH ? NX_ERR_NO_SUCH_PROCESS : NX_ERR_SIGNAL_FAILED;
    }
    return NX_STATUS_OK;
}

nx_status nx_runtime_kill_group(int pgid, int sig)
{
    if (pgid <= 1) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (kill(-pgid, sig) != 0) {
        return errno == ESRCH ? NX_ERR_NO_SUCH_PROCESS : NX_ERR_SIGNAL_FAILED;
    }
    return NX_STATUS_OK;
}

bool nx_runtime_group_alive(int pgid)
{
    if (pgid <= 1) {
        return false;
    }
    if (kill(-pgid, 0) == 0) {
        return true;
    }
    return errno == EPERM;
}

nx_status nx_runtime_adopt(int pid, uint64_t generation, nx_process_handle *out)
{
    if (out == nullptr || pid <= 0 || generation == 0) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    uint64_t start_ticks = 0;
    if (!nx_read_start_ticks(pid, &start_ticks) &&
        nx_capabilities_get()->proc_starttime) {
        return NX_ERR_NO_SUCH_PROCESS;
    }
    if (!nx_capabilities_get()->proc_starttime && !nx_pid_alive(pid)) {
        return NX_ERR_NO_SUCH_PROCESS;
    }
    out->pid = pid;
    out->start_ticks = start_ticks;
    out->generation = generation;
    return NX_STATUS_OK;
}

nx_status nx_runtime_reap(const nx_process_handle *handle, nx_reap_result *result, int32_t *exit_code)
{
    if (handle == nullptr || result == nullptr) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    /* waitpid(0, ...) 会回收调用者进程组内任意子进程，必须显式拒绝 */
    if (handle->pid <= 0) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    bool process_missing = false;
    const nx_status identity = nx_check_starttime(handle, &process_missing);
    if (identity != NX_STATUS_OK) {
        return identity;
    }
    if (process_missing) {
        return NX_ERR_NO_SUCH_PROCESS;
    }

    int status = 0;
    pid_t reaped = waitpid(handle->pid, &status, WNOHANG);
    if (reaped == 0) {
        *result = NX_REAP_RUNNING;
        return NX_STATUS_OK;
    }
    if (reaped < 0) {
        return errno == ECHILD ? NX_ERR_NO_SUCH_PROCESS : NX_ERR_REAP_FAILED;
    }

    if (WIFEXITED(status)) {
        *result = NX_REAP_EXITED;
        if (exit_code != nullptr) {
            *exit_code = WEXITSTATUS(status);
        }
        return NX_STATUS_OK;
    }
    if (WIFSIGNALED(status)) {
        *result = NX_REAP_SIGNALED;
        if (exit_code != nullptr) {
            *exit_code = WTERMSIG(status);
        }
        return NX_STATUS_OK;
    }

    *result = NX_REAP_RUNNING;
    return NX_STATUS_OK;
}
