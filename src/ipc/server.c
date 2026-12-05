#define _GNU_SOURCE
#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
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

static bool nx_set_required_fd_flags(int fd)
{
    const int descriptor_flags = fcntl(fd, F_GETFD);
    if (descriptor_flags < 0 ||
        fcntl(fd, F_SETFD, descriptor_flags | FD_CLOEXEC) < 0) {
        return false;
    }

    const int status_flags = fcntl(fd, F_GETFL);
    if (status_flags < 0 ||
        fcntl(fd, F_SETFL, status_flags | O_NONBLOCK) < 0) {
        return false;
    }
    return true;
}

static int64_t nx_now_ms(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* A manager crash leaves the socket inode behind, so a blind bind() would make
 * every later start fail until an operator removes it. Reclaim it only when it
 * is a socket owned by this user and no live peer answers: a socket that still
 * accepts connections belongs to another manager and must not be unlinked. */
static nx_ipc_code nx_reclaim_stale_socket(const char *path,
                                           const struct sockaddr_un *addr)
{
    struct stat st;
    if (lstat(path, &st) != 0) {
        return errno == ENOENT ? NX_IPC_OK : NX_IPC_ERR_IO;
    }
    if (!S_ISSOCK(st.st_mode) || st.st_uid != geteuid()) {
        return NX_IPC_ERR_IO;
    }

    const int probe = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (probe < 0) {
        return NX_IPC_ERR_IO;
    }
    errno = 0;
    const int connected = connect(probe, (const struct sockaddr *)addr, sizeof *addr);
    const int connect_errno = errno;
    (void)close(probe);
    if (connected == 0 || connect_errno == EINPROGRESS) {
        return NX_IPC_ERR_IO;
    }
    if (connect_errno != ECONNREFUSED && connect_errno != ENOENT) {
        return NX_IPC_ERR_IO;
    }
    if (unlink(path) != 0 && errno != ENOENT) {
        return NX_IPC_ERR_IO;
    }
    return NX_IPC_OK;
}

nx_ipc_code nx_ipc_server_open(nx_ipc_server *server, const char *socket_path)
{
    if (server == nullptr || socket_path == nullptr || socket_path[0] == '\0') {
        return NX_IPC_ERR_BAD_REQUEST;
    }
    if (strlen(socket_path) >= sizeof server->path) {
        return NX_IPC_ERR_BAD_REQUEST;
    }
    /* sun_path 只有 108 字节（平台相关），超长路径必须在 memcpy 之前拒绝 */
    if (strlen(socket_path) > sizeof(((struct sockaddr_un *)0)->sun_path) - 1) {
        return NX_IPC_ERR_BAD_REQUEST;
    }

    server->fd = -1;
    server->path[0] = '\0';
    server->pending_count = 0;

    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) {
        return NX_IPC_ERR_IO;
    }
    /* Both flags are correctness requirements, not best-effort hints. */
    if (!nx_set_required_fd_flags(fd)) {
        (void)close(fd);
        return NX_IPC_ERR_IO;
    }

    struct sockaddr_un addr;
    memset(&addr, 0, sizeof addr);
    addr.sun_family = AF_UNIX;
    memcpy(addr.sun_path, socket_path, strlen(socket_path) + 1);

    const nx_ipc_code prepared = nx_reclaim_stale_socket(socket_path, &addr);
    if (prepared != NX_IPC_OK) {
        (void)close(fd);
        return prepared;
    }

    if (bind(fd, (const struct sockaddr *)&addr, sizeof addr) != 0) {
        (void)close(fd);
        return NX_IPC_ERR_IO;
    }
    if (chmod(socket_path, S_IRUSR | S_IWUSR) != 0) {
        (void)close(fd);
        (void)unlink(socket_path);
        return NX_IPC_ERR_IO;
    }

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
    for (int i = 0; i < server->pending_count; ++i) {
        if (server->pending_fds[i] >= 0) {
            (void)close(server->pending_fds[i]);
            server->pending_fds[i] = -1;
        }
    }
    server->pending_count = 0;
    if (server->fd >= 0) {
        (void)close(server->fd);
        server->fd = -1;
    }
    if (server->path[0] != '\0') {
        (void)unlink(server->path);
    }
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

static bool nx_peer_allowed(int fd)
{
    struct ucred cred;
    socklen_t cred_len = sizeof cred;
    return getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &cred_len) == 0 &&
           (cred.uid == getuid() || cred.uid == 0);
}

static void nx_handle_frame(int fd, const char *line, size_t length, nx_ipc_handler handler,
                            void *context)
{
    nx_ipc_request request;
    memset(&request, 0, sizeof request);
    if (nx_ipc_parse_request(line, length, &request) != NX_IPC_OK) {
        nx_reject(fd, NX_IPC_ERR_BAD_REQUEST, "invalid request frame");
        return;
    }

    nx_ipc_response response = handler(&request, context);
    response.request_id = request.request_id;
    if (request.request_id != 0 && getenv("NX_IPC_TRACE") != nullptr) {
        (void)fprintf(stderr, "nx-manager: ipc id=%llu op=%s unit=%s code=%d\n",
                      (unsigned long long)request.request_id,
                      nx_ipc_op_name(request.op),
                      request.unit[0] != '\0' ? request.unit : "-",
                      (int)response.code);
        (void)fflush(stderr);
    }
    nx_write_response(fd, &response);
}

static void nx_pending_compact(nx_ipc_server *server)
{
    int kept = 0;
    for (int i = 0; i < server->pending_count; ++i) {
        if (server->pending_fds[i] < 0) {
            continue;
        }
        if (kept != i) {
            server->pending_fds[kept] = server->pending_fds[i];
            server->pending_lengths[kept] = server->pending_lengths[i];
            server->pending_since[kept] = server->pending_since[i];
            if (server->pending_lengths[i] > 0) {
                memcpy(server->pending_lines[kept], server->pending_lines[i],
                       server->pending_lengths[i]);
            }
        }
        kept++;
    }
    server->pending_count = kept;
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

    int accepted = 0;
    int completed = 0;
    const int limit = max_connections > 0 ? max_connections : 1;
    const int64_t deadline = timeout_ms < 0 ? -1 : nx_now_ms() + timeout_ms;

    for (;;) {
        while (accepted < limit) {
            const int client_fd = accept(server->fd, nullptr, nullptr);
            if (client_fd < 0) {
                break;
            }
            accepted++;
            if (!nx_set_required_fd_flags(client_fd)) {
                (void)close(client_fd);
                completed++;
                continue;
            }
            if (!nx_peer_allowed(client_fd)) {
                nx_reject(client_fd, NX_IPC_ERR_PERMISSION, "peer uid not permitted");
                (void)close(client_fd);
                completed++;
                continue;
            }
            if (server->pending_count >= NX_IPC_MAX_PENDING) {
                nx_reject(client_fd, NX_IPC_ERR_BUSY, "too many pending clients");
                (void)close(client_fd);
                completed++;
                continue;
            }
            const int slot = server->pending_count++;
            server->pending_fds[slot] = client_fd;
            server->pending_lengths[slot] = 0;
            server->pending_since[slot] = nx_now_ms();
        }

        if (server->pending_count == 0) {
            if (accepted >= limit) {
                break;
            }
            int wait_ms = 20;
            if (deadline >= 0) {
                const int64_t remaining = deadline - nx_now_ms();
                if (remaining <= 0) {
                    break;
                }
                if (remaining < wait_ms) {
                    wait_ms = (int)remaining;
                }
            }
            struct pollfd listen_poll;
            listen_poll.fd = server->fd;
            listen_poll.events = POLLIN;
            listen_poll.revents = 0;
            const int ready = poll(&listen_poll, 1, wait_ms);
            if (ready < 0 && errno != EINTR) {
                return NX_IPC_ERR_IO;
            }
            continue;
        }

        struct pollfd fds[NX_IPC_MAX_PENDING + 1];
        int fd_count = 0;
        if (accepted < limit) {
            fds[fd_count].fd = server->fd;
            fds[fd_count].events = POLLIN;
            fds[fd_count].revents = 0;
            fd_count++;
        }
        const int base = fd_count;
        for (int i = 0; i < server->pending_count; ++i) {
            fds[fd_count].fd = server->pending_fds[i];
            fds[fd_count].events = POLLIN;
            fds[fd_count].revents = 0;
            fd_count++;
        }
        int wait_ms = 20;
        if (deadline >= 0) {
            const int64_t remaining = deadline - nx_now_ms();
            if (remaining <= 0) {
                wait_ms = 0;
            } else {
                wait_ms = (int)(remaining > 60000 ? 60000 : remaining);
            }
        }
        const int ready = poll(fds, (nfds_t)fd_count, wait_ms);
        if (ready < 0) {
            if (errno == EINTR) {
                continue;
            }
            return NX_IPC_ERR_IO;
        }

        for (int i = 0; i < server->pending_count; ++i) {
            if (fds[base + i].revents == 0) {
                continue;
            }
            ssize_t got = recv(server->pending_fds[i],
                               server->pending_lines[i] + server->pending_lengths[i],
                               sizeof server->pending_lines[i] - 1 - server->pending_lengths[i], 0);
            bool finished = false;
            if (got > 0) {
                server->pending_lengths[i] += (size_t)got;
                if (memchr(server->pending_lines[i], '\n', server->pending_lengths[i]) !=
                    nullptr) {
                    nx_handle_frame(server->pending_fds[i], server->pending_lines[i],
                                    server->pending_lengths[i], handler, context);
                    finished = true;
                } else if (server->pending_lengths[i] >=
                           sizeof server->pending_lines[i] - 1) {
                    nx_reject(server->pending_fds[i], NX_IPC_ERR_BAD_REQUEST,
                              "request frame too long");
                    finished = true;
                }
            } else if (got == 0 ||
                       (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) {
                nx_reject(server->pending_fds[i], NX_IPC_ERR_BAD_REQUEST,
                          "malformed or incomplete request");
                finished = true;
            }
            if (finished) {
                (void)close(server->pending_fds[i]);
                server->pending_fds[i] = -1;
                completed++;
            }
        }

        nx_pending_compact(server);

        const int64_t now = nx_now_ms();
        for (int i = server->pending_count - 1; i >= 0; --i) {
            if (now - server->pending_since[i] >= NX_IPC_READ_DEADLINE_MS) {
                nx_reject(server->pending_fds[i], NX_IPC_ERR_TIMEOUT, "request timed out");
                (void)close(server->pending_fds[i]);
                server->pending_fds[i] = -1;
                completed++;
            }
        }
        nx_pending_compact(server);

        if (deadline >= 0 && nx_now_ms() >= deadline) {
            break;
        }
    }

    if (handled != nullptr) {
        *handled = completed;
    }
    return NX_IPC_OK;
}
