#define _GNU_SOURCE
#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include <nx/ipc.h>

#define NX_IPC_READ_DEADLINE_MS 2000
#define NX_IPC_WRITE_DEADLINE_MS 1000
#define NX_IPC_BACKLOG 64

static int64_t nx_now_ms(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

nx_ipc_code nx_ipc_server_open(nx_ipc_server *server, const char *socket_path)
{
    if (server == nullptr || socket_path == nullptr || socket_path[0] == '\0') {
        return NX_IPC_ERR_BAD_REQUEST;
    }
    if (strlen(socket_path) >= sizeof server->path) {
        return NX_IPC_ERR_BAD_REQUEST;
    }

    server->fd = -1;
    server->path[0] = '\0';

    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) {
        return NX_IPC_ERR_IO;
    }
    (void)fcntl(fd, F_SETFD, FD_CLOEXEC);

    /* 监听 fd 必须非阻塞，否则 accept 可能卡死整个管理循环 */
    (void)fcntl(fd, F_SETFL, O_NONBLOCK);

    struct sockaddr_un addr;
    memset(&addr, 0, sizeof addr);
    addr.sun_family = AF_UNIX;
    memcpy(addr.sun_path, socket_path, strlen(socket_path) + 1);

    if (bind(fd, (const struct sockaddr *)&addr, sizeof addr) != 0) {
        (void)close(fd);
        return NX_IPC_ERR_IO;
    }
    (void)chmod(socket_path, S_IRUSR | S_IWUSR);

    if (listen(fd, NX_IPC_BACKLOG) != 0) {
        (void)close(fd);
        (void)unlink(socket_path);
        return NX_IPC_ERR_IO;
    }

    server->fd = fd;
    (void)snprintf(server->path, sizeof server->path, "%s", socket_path);
    return NX_IPC_OK;
}

void nx_ipc_server_close(nx_ipc_server *server)
{
    if (server == nullptr) {
        return;
    }
    if (server->fd >= 0) {
        (void)close(server->fd);
        server->fd = -1;
    }
    if (server->path[0] != '\0') {
        (void)unlink(server->path);
    }
}

static bool nx_read_request(int fd, char *buffer, size_t cap, size_t *length)
{
    const int64_t deadline = nx_now_ms() + NX_IPC_READ_DEADLINE_MS;
    *length = 0;
    while (*length < cap - 1) {
        const ssize_t got = recv(fd, buffer + *length, cap - 1 - *length, 0);
        if (got > 0) {
            const char *newline = memchr(buffer + *length, '\n', (size_t)got);
            *length += (size_t)got;
            if (newline != nullptr) {
                return true;
            }
            continue;
        }
        if (got == 0) {
            return false;
        }
        if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
            return false;
        }
        const int64_t remaining = deadline - nx_now_ms();
        if (remaining <= 0) {
            return false;
        }
        struct pollfd pfd;
        pfd.fd = fd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        const int ready = poll(&pfd, 1, (int)remaining);
        if (ready < 0 && errno == EINTR) {
            continue;
        }
        if (ready <= 0) {
            return false;
        }
    }
    return false;
}

static void nx_write_response(int fd, const nx_ipc_response *resp)
{
    char line[NX_IPC_MAX_LINE];
    const int length = nx_ipc_format_response(resp, line, sizeof line);
    if (length <= 0) {
        return;
    }

    const int64_t deadline = nx_now_ms() + NX_IPC_WRITE_DEADLINE_MS;
    size_t sent = 0;
    while (sent < (size_t)length) {

        /* MSG_NOSIGNAL：客户端断连不得以 SIGPIPE 打断核心循环 */
        const ssize_t written = send(fd, line + sent, (size_t)length - sent, MSG_NOSIGNAL);
        if (written > 0) {
            sent += (size_t)written;
            continue;
        }
        if (written < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
            return;
        }
        const int64_t remaining = deadline - nx_now_ms();
        if (remaining <= 0) {
            return;
        }
        struct pollfd pfd;
        pfd.fd = fd;
        pfd.events = POLLOUT;
        pfd.revents = 0;
        if (poll(&pfd, 1, (int)remaining) <= 0) {
            return;
        }
    }
}

static void nx_reject(int fd, nx_ipc_code code, const char *message)
{
    nx_ipc_response resp;
    memset(&resp, 0, sizeof resp);
    resp.code = code;
    (void)snprintf(resp.message, sizeof resp.message, "%s", message);
    nx_write_response(fd, &resp);
}

static void nx_serve_connection(int fd, nx_ipc_handler handler, void *context)
{
    struct ucred cred;
    socklen_t cred_len = sizeof cred;
    if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &cred_len) != 0 ||
        (cred.uid != getuid() && cred.uid != 0)) {
        nx_reject(fd, NX_IPC_ERR_PERMISSION, "peer uid not permitted");
        return;
    }

    char line[NX_IPC_MAX_LINE];
    size_t length = 0;
    if (!nx_read_request(fd, line, sizeof line, &length)) {
        nx_reject(fd, NX_IPC_ERR_BAD_REQUEST, "malformed or incomplete request");
        return;
    }

    nx_ipc_request request;
    memset(&request, 0, sizeof request);
    if (nx_ipc_parse_request(line, length, &request) != NX_IPC_OK) {
        nx_reject(fd, NX_IPC_ERR_BAD_REQUEST, "invalid request frame");
        return;
    }

    const nx_ipc_response response = handler(&request, context);
    nx_write_response(fd, &response);
}

nx_ipc_code nx_ipc_server_poll(nx_ipc_server *server, int timeout_ms, int max_connections,
                               nx_ipc_handler handler, void *context, int *handled)
{
    if (server == nullptr || server->fd < 0 || handler == nullptr) {
        return NX_IPC_ERR_BAD_REQUEST;
    }
    if (handled != nullptr) {
        *handled = 0;
    }

    int count = 0;
    const int limit = max_connections > 0 ? max_connections : 1;
    const int64_t deadline = timeout_ms < 0 ? -1 : nx_now_ms() + timeout_ms;
    while (count < limit) {
        int wait_ms = -1;
        if (deadline >= 0) {
            const int64_t remaining = deadline - nx_now_ms();
            if (remaining <= 0) {
                break;
            }
            wait_ms = (int)(remaining > 60000 ? 60000 : remaining);
        }

        struct pollfd pfd;
        pfd.fd = server->fd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        const int ready = poll(&pfd, 1, wait_ms);
        if (ready < 0) {
            if (errno == EINTR) {
                continue;
            }
            return NX_IPC_ERR_IO;
        }
        if (ready == 0) {
            break;
        }

        bool accepted_any = false;
        while (count < limit) {
            const int client_fd = accept(server->fd, nullptr, nullptr);
            if (client_fd < 0) {
                break;
            }
            accepted_any = true;
            (void)fcntl(client_fd, F_SETFD, FD_CLOEXEC);
            nx_serve_connection(client_fd, handler, context);
            (void)close(client_fd);
            count++;
        }
        if (!accepted_any && deadline >= 0 && nx_now_ms() >= deadline) {
            break;
        }
    }

    if (handled != nullptr) {
        *handled = count;
    }
    return NX_IPC_OK;
}
