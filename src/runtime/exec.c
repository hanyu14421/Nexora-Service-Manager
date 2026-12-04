#define _GNU_SOURCE
#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include <nx/capability.h>
#include <nx/runtime.h>

nx_status nx_runtime_read_pidfile(const char *path, int *pid)
{
    if (path == nullptr || pid == nullptr) {
        return NX_ERR_INVALID_ARGUMENT;
    }

    /* PIDFile is an adoption input, not a trusted one: refuse symlinks and
     * world-writable files so a tampered path cannot redirect adopt() at an
     * arbitrary live PID. */
    const int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || (st.st_mode & S_IWOTH) != 0 ||
        st.st_size > 63) {
        (void)close(fd);
        return NX_ERR_INVALID_ARGUMENT;
    }
    FILE *file = fdopen(fd, "r");
    if (file == nullptr) {
        (void)close(fd);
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
    char *end = nullptr;
    const long parsed = strtol(buffer, &end, 10);
    if (errno != 0 || end == buffer || parsed <= 0 || parsed > INT_MAX) {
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
    if (path == nullptr || path[0] == '\0') {
        return -1;
    }
    if (strlen(path) >= sizeof(((struct sockaddr_un *)0)->sun_path)) {
        return -1;
    }

    int fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        return -1;
    }
    const bool abstract = path[0] == '@';
    if (!abstract) {
        (void)unlink(path);
    }
    (void)setsockopt(fd, SOL_SOCKET, SO_PASSCRED, &(int){1}, sizeof(int));

    struct sockaddr_un addr;
    memset(&addr, 0, sizeof addr);
    addr.sun_family = AF_UNIX;
    if (strlen(path) >= sizeof addr.sun_path) {
        (void)close(fd);
        return -1;
    }
    memcpy(addr.sun_path, path, strlen(path) + 1);
    if (abstract) {
        addr.sun_path[0] = '\0';
    }
    if (bind(fd, (const struct sockaddr *)&addr, sizeof addr) != 0) {
        (void)close(fd);
        return -1;
    }
    if (!abstract) {
        (void)chmod(path, S_IRUSR | S_IWUSR | S_IRGRP | S_IWGRP);
    }
    return fd;
}

void nx_notify_close(int fd, const char *path)
{
    if (fd >= 0) {
        (void)close(fd);
    }
    if (path != nullptr && path[0] != '\0' && path[0] != '@') {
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
#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wsign-compare"
#endif
    for (struct cmsghdr *cmsg = CMSG_FIRSTHDR(&msg); cmsg != nullptr;
         cmsg = CMSG_NXTHDR(&msg, cmsg)) {
        if (cmsg->cmsg_level == SOL_SOCKET && cmsg->cmsg_type == SCM_CREDENTIALS) {
            struct ucred cred;
            memcpy(&cred, CMSG_DATA(cmsg), sizeof cred);
            *sender_pid = (int)cred.pid;
            break;
        }
    }
#if defined(__clang__)
#pragma clang diagnostic pop
#endif
    return true;
}

static bool nx_notify_has_ready_field(const char *text)
{
    const char *line = text;
    while (*line != '\0') {
        const char *end = strchr(line, '\n');
        const size_t length = end != nullptr ? (size_t)(end - line) : strlen(line);
        if (length == sizeof("READY=1") - 1 && memcmp(line, "READY=1", length) == 0) {
            return true;
        }
        if (end == nullptr) {
            break;
        }
        line = end + 1;
    }
    return false;
}

bool nx_notify_poll_ready(int fd, int pid)
{
    if (fd < 0 || pid <= 0) {
        return false;
    }
    char text[256];
    int sender = 0;
    while (nx_notify_recv(fd, &sender, text, sizeof text)) {
        const bool trusted = sender == pid ||
                             (sender == 0 && !nx_capabilities_get()->peer_credentials);
        if (trusted && nx_notify_has_ready_field(text)) {
            return true;
        }
    }
    return false;
}
