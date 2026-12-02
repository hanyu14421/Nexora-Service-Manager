#define _GNU_SOURCE
#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include <nx/runtime.h>

#define NX_EXEC_DEFAULT_TIMEOUT_MS 60000
#define NX_NOTIFY_DRAIN_INTERVAL_MS 10

static int64_t nx_now_ms(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void nx_sleep_ms(int ms)
{
    struct timespec ts;
    ts.tv_sec = ms / 1000;
    ts.tv_nsec = (long)(ms % 1000) * 1000000L;
    (void)nanosleep(&ts, NULL);
}

nx_status nx_runtime_run_sync(const nx_spawn_config *cfg, uint64_t generation,
                              int timeout_ms, int32_t *exit_code)
{
    if (cfg == NULL || generation == 0) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (exit_code != NULL) {
        *exit_code = 0;
    }

    nx_process_handle handle;
    int32_t child_errno = 0;
    const nx_status spawned = nx_runtime_spawn(cfg, generation, &handle, &child_errno);
    if (spawned != NX_STATUS_OK) {
        return spawned;
    }

    const int limit = timeout_ms > 0 ? timeout_ms : NX_EXEC_DEFAULT_TIMEOUT_MS;
    const int64_t deadline = nx_now_ms() + limit;
    nx_reap_result result = NX_REAP_RUNNING;
    int32_t code = 0;

    for (;;) {
        const nx_status reaped = nx_runtime_reap(&handle, &result, &code);
        if (reaped == NX_ERR_NO_SUCH_PROCESS) {

            return NX_ERR_NO_SUCH_PROCESS;
        }
        if (reaped != NX_STATUS_OK) {
            return reaped;
        }
        if (result != NX_REAP_RUNNING) {
            if (exit_code != NULL) {
                *exit_code = code;
            }
            return NX_STATUS_OK;
        }
        if (nx_now_ms() >= deadline) {
            break;
        }
        nx_sleep_ms(2);
    }

    (void)nx_runtime_signal(&handle, SIGTERM);
    const int64_t kill_deadline = nx_now_ms() + 200;
    while (nx_now_ms() < kill_deadline) {
        const nx_status reaped = nx_runtime_reap(&handle, &result, &code);
        if (reaped != NX_STATUS_OK || result != NX_REAP_RUNNING) {
            return NX_ERR_TIMEOUT;
        }
        nx_sleep_ms(2);
    }
    (void)nx_runtime_signal(&handle, SIGKILL);
    for (int i = 0; i < 100; ++i) {
        const nx_status reaped = nx_runtime_reap(&handle, &result, &code);
        if (reaped != NX_STATUS_OK || result != NX_REAP_RUNNING) {
            break;
        }
        nx_sleep_ms(2);
    }
    return NX_ERR_TIMEOUT;
}

nx_status nx_runtime_read_pidfile(const char *path, int *pid)
{
    if (path == NULL || pid == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }

    FILE *file = fopen(path, "r");
    if (file == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    char buffer[64];
    const size_t count = fread(buffer, 1, sizeof buffer - 1, file);
    (void)fclose(file);
    if (count == 0) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    buffer[count] = '\0';

    errno = 0;
    char *end = NULL;
    const long parsed = strtol(buffer, &end, 10);
    if (errno != 0 || end == buffer || parsed <= 0) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    while (*end == '\n' || *end == '\r' || *end == ' ') {
        end++;
    }
    if (*end != '\0') {
        return NX_ERR_INVALID_ARGUMENT;
    }
    *pid = (int)parsed;
    return NX_STATUS_OK;
}

int nx_notify_open(const char *path)
{
    if (path == NULL || path[0] == '\0') {
        return -1;
    }

    int fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        return -1;
    }
    (void)unlink(path);

    struct sockaddr_un addr;
    memset(&addr, 0, sizeof addr);
    addr.sun_family = AF_UNIX;
    if (strlen(path) >= sizeof addr.sun_path) {
        (void)close(fd);
        return -1;
    }
    memcpy(addr.sun_path, path, strlen(path) + 1);
    if (bind(fd, (const struct sockaddr *)&addr, sizeof addr) != 0) {
        (void)close(fd);
        return -1;
    }
    (void)chmod(path, S_IRUSR | S_IWUSR | S_IRGRP | S_IWGRP);
    return fd;
}

void nx_notify_close(int fd, const char *path)
{
    if (fd >= 0) {
        (void)close(fd);
    }
    if (path != NULL && path[0] != '\0') {
        (void)unlink(path);
    }
}

static bool nx_notify_recv(int fd, int *sender_pid, char *text, size_t cap)
{
    struct msghdr msg;
    struct iovec iov;
    union {
        struct cmsghdr header;
        char buffer[CMSG_SPACE(sizeof(struct ucred))];
    } control;

    memset(&msg, 0, sizeof msg);
    memset(&control, 0, sizeof control);
    iov.iov_base = text;
    iov.iov_len = cap - 1;
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    msg.msg_control = control.buffer;
    msg.msg_controllen = sizeof control.buffer;

    const ssize_t got = recvmsg(fd, &msg, 0);
    if (got <= 0) {
        return false;
    }
    text[got] = '\0';

    *sender_pid = 0;
    for (struct cmsghdr *cmsg = CMSG_FIRSTHDR(&msg); cmsg != NULL;
         cmsg = CMSG_NXTHDR(&msg, cmsg)) {
        if (cmsg->cmsg_level == SOL_SOCKET && cmsg->cmsg_type == SCM_CREDENTIALS) {
            struct ucred cred;
            memcpy(&cred, CMSG_DATA(cmsg), sizeof cred);
            *sender_pid = (int)cred.pid;
            break;
        }
    }
    return true;
}

bool nx_notify_poll_ready(int fd, int pid)
{
    if (fd < 0 || pid <= 0) {
        return false;
    }
    (void)setsockopt(fd, SOL_SOCKET, SO_PASSCRED, &(int){1}, sizeof(int));
    char text[256];
    int sender = 0;
    while (nx_notify_recv(fd, &sender, text, sizeof text)) {
        if (sender == pid && strstr(text, "READY=1") != NULL) {
            return true;
        }
    }
    return false;
}

bool nx_notify_wait_ready(int fd, int pid, int timeout_ms)
{
    if (fd < 0 || pid <= 0) {
        return false;
    }
    (void)setsockopt(fd, SOL_SOCKET, SO_PASSCRED, &(int){1}, sizeof(int));

    const int64_t deadline = nx_now_ms() + (timeout_ms > 0 ? timeout_ms : NX_EXEC_DEFAULT_TIMEOUT_MS);
    char text[256];

    for (;;) {
        int sender = 0;
        while (nx_notify_recv(fd, &sender, text, sizeof text)) {
            if (sender == pid && strstr(text, "READY=1") != NULL) {
                return true;
            }
        }
        const int64_t remaining = deadline - nx_now_ms();
        if (remaining <= 0) {
            return false;
        }
        struct pollfd pfd;
        pfd.fd = fd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        const int wait_ms = remaining < NX_NOTIFY_DRAIN_INTERVAL_MS
                                ? (int)remaining
                                : NX_NOTIFY_DRAIN_INTERVAL_MS;
        (void)poll(&pfd, 1, wait_ms);
    }
}
