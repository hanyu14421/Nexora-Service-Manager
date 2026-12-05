#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdint.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include <nx/ipc.h>

static int64_t nx_now_ms(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static bool nx_wait_fd(int fd, short events, int64_t deadline)
{
    for (;;) {
        const int64_t remaining = deadline - nx_now_ms();
        if (remaining <= 0) {
            return false;
        }
        struct pollfd pfd;
        pfd.fd = fd;
        pfd.events = events;
        pfd.revents = 0;
        const int ready = poll(&pfd, 1, (int)remaining);
        if (ready < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
        if (ready == 0) {
            return false;
        }
        if ((pfd.revents & events) == 0) {
            return false;
        }
        return true;
    }
}

static bool nx_send_all(int fd, const char *data, size_t length, int64_t deadline)
{
    size_t sent = 0;
    while (sent < length) {
        const ssize_t written = send(fd, data + sent, length - sent, MSG_NOSIGNAL);
        if (written > 0) {
            sent += (size_t)written;
            continue;
        }
        if (written < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
            return false;
        }
        if (!nx_wait_fd(fd, POLLOUT, deadline)) {
            return false;
        }
    }
    return true;
}

nx_ipc_code nx_ipc_client_call(const char *socket_path, const nx_ipc_request *req,
                               nx_ipc_response *out, int timeout_ms)
{
    if (socket_path == nullptr || req == nullptr || out == nullptr || timeout_ms <= 0) {
        return NX_IPC_ERR_BAD_REQUEST;
    }
    /* 与 server 一致：路径必须装得进 sun_path，否则 memcpy 直接越界 */
    if (socket_path[0] == '\0' ||
        strlen(socket_path) > sizeof(((struct sockaddr_un *)0)->sun_path) - 1) {
        return NX_IPC_ERR_BAD_REQUEST;
    }

    char line[NX_IPC_MAX_LINE];
    const int length = nx_ipc_format_request(req, line, sizeof line);
    if (length <= 0) {
        return NX_IPC_ERR_BAD_REQUEST;
    }
    const int64_t deadline = nx_now_ms() + timeout_ms;

    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) {
        return NX_IPC_ERR_CONNECT;
    }
    (void)fcntl(fd, F_SETFD, FD_CLOEXEC);
    (void)fcntl(fd, F_SETFL, O_NONBLOCK);

    struct sockaddr_un addr;
    memset(&addr, 0, sizeof addr);
    addr.sun_family = AF_UNIX;
    memcpy(addr.sun_path, socket_path, strlen(socket_path) + 1);

    if (connect(fd, (const struct sockaddr *)&addr, sizeof addr) != 0) {
        if (errno != EINPROGRESS && errno != EAGAIN && errno != EINTR) {
            (void)close(fd);
            return NX_IPC_ERR_CONNECT;
        }
        if (!nx_wait_fd(fd, POLLOUT, deadline)) {
            (void)close(fd);
            return NX_IPC_ERR_TIMEOUT;
        }
        int socket_error = 0;
        socklen_t optlen = sizeof socket_error;
        if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &socket_error, &optlen) != 0 ||
            socket_error != 0) {
            (void)close(fd);
            return NX_IPC_ERR_CONNECT;
        }
    }

    if (!nx_send_all(fd, line, (size_t)length, deadline)) {
        (void)close(fd);
        return NX_IPC_ERR_TIMEOUT;
    }

    char response[NX_IPC_MAX_LINE];
    size_t received = 0;
    bool saw_newline = false;
    while (received < sizeof response - 1) {
        const ssize_t got = recv(fd, response + received, sizeof response - 1 - received, 0);
        if (got > 0) {
            if (memchr(response + received, '\n', (size_t)got) != nullptr) {
                received += (size_t)got;
                saw_newline = true;
                break;
            }
            received += (size_t)got;
            continue;
        }
        if (got == 0) {
            break;
        }
        if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
            (void)close(fd);
            return NX_IPC_ERR_IO;
        }
        if (!nx_wait_fd(fd, POLLIN, deadline)) {
            (void)close(fd);
            return NX_IPC_ERR_TIMEOUT;
        }
    }
    (void)close(fd);

    if (!saw_newline || received == 0) {
        return NX_IPC_ERR_IO;
    }
    if (nx_ipc_parse_response(response, received, out) != NX_IPC_OK) {
        return NX_IPC_ERR_PROTOCOL;
    }
    if (req->request_id != 0 && out->request_id != req->request_id) {
        return NX_IPC_ERR_PROTOCOL;
    }
    return NX_IPC_OK;
}
