#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <nx/ipc.h>

#include "test_util.h"

static int fail_next_fcntl_command = -1;
static bool fail_next_chmod;

static bool should_fail_fcntl(int command)
{
    if (command != fail_next_fcntl_command) {
        return false;
    }
    fail_next_fcntl_command = -1;
    errno = EIO;
    return true;
}

int __real_fcntl(int fd, int command, ...);
int __wrap_fcntl(int fd, int command, ...);
int __wrap_fcntl(int fd, int command, ...)
{
    if (should_fail_fcntl(command)) {
        return -1;
    }
    if (command == F_GETFD || command == F_GETFL) {
        return __real_fcntl(fd, command);
    }

    va_list args;
    va_start(args, command);
    const int argument = va_arg(args, int);
    va_end(args);
    return __real_fcntl(fd, command, argument);
}

#if defined(__GLIBC__)
/* _FILE_OFFSET_BITS=64 makes glibc headers emit fcntl64 for these calls. */
int __real_fcntl64(int fd, int command, ...);
int __wrap_fcntl64(int fd, int command, ...);
int __wrap_fcntl64(int fd, int command, ...)
{
    if (should_fail_fcntl(command)) {
        return -1;
    }
    if (command == F_GETFD || command == F_GETFL) {
        return __real_fcntl64(fd, command);
    }

    va_list args;
    va_start(args, command);
    const int argument = va_arg(args, int);
    va_end(args);
    return __real_fcntl64(fd, command, argument);
}
#endif

int __real_chmod(const char *path, mode_t mode);
int __wrap_chmod(const char *path, mode_t mode);
int __wrap_chmod(const char *path, mode_t mode)
{
    if (fail_next_chmod) {
        fail_next_chmod = false;
        errno = EIO;
        return -1;
    }
    return __real_chmod(path, mode);
}

static nx_ipc_response handle_request(const nx_ipc_request *request, void *context)
{
    int *calls = context;
    *calls += 1;

    nx_ipc_response response = {.code = NX_IPC_OK};
    (void)snprintf(response.payload, sizeof response.payload, "accepted:%s",
                   request->unit);
    return response;
}

static int connect_socket(const char *path)
{
    const int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) {
        return -1;
    }

    struct sockaddr_un address;
    memset(&address, 0, sizeof address);
    address.sun_family = AF_UNIX;
    (void)snprintf(address.sun_path, sizeof address.sun_path, "%s", path);
    if (connect(fd, (const struct sockaddr *)&address, sizeof address) != 0) {
        (void)close(fd);
        return -1;
    }
    return fd;
}

static bool read_line(int fd, char *buffer, size_t capacity)
{
    size_t used = 0;
    while (used + 1 < capacity) {
        const ssize_t count = recv(fd, buffer + used, capacity - used - 1, 0);
        if (count <= 0) {
            return false;
        }
        used += (size_t)count;
        if (memchr(buffer, '\n', used) != nullptr) {
            buffer[used] = '\0';
            return true;
        }
    }
    return false;
}

static bool wait_child_success(pid_t child)
{
    int status = 0;
    if (waitpid(child, &status, 0) != child) {
        return false;
    }
    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

static pid_t spawn_valid_client(const char *path)
{
    const pid_t child = fork();
    if (child != 0) {
        return child;
    }

    nx_ipc_request request = {
        .op = NX_IPC_OP_START,
        .unit = "demo",
        .timeout_ms = 500,
    };
    nx_ipc_response response;
    const nx_ipc_code code = nx_ipc_client_call(path, &request, &response, 2000);
    if (code != NX_IPC_OK || response.code != NX_IPC_OK ||
        strcmp(response.payload, "accepted:demo") != 0) {
        _exit(1);
    }
    _exit(0);
}

static pid_t spawn_slow_partial_client(const char *path, int event_fd)
{
    if (event_fd < 0) {
        return -1;
    }
    const int fd = connect_socket(path);
    if (fd < 0) {
        return -1;
    }
    static const char partial[] = "NXIP/1 start";
    if (send(fd, partial, sizeof partial - 1, MSG_NOSIGNAL) !=
        (ssize_t)(sizeof partial - 1)) {
        (void)close(fd);
        return -1;
    }

    const pid_t child = fork();
    if (child == 0) {
        const struct timespec pause = {0, 600 * 1000000L};
        (void)nanosleep(&pause, nullptr);
        const char event = 'S';
        if (write(event_fd, &event, 1) != 1) {
            (void)close(fd);
            _exit(1);
        }
        (void)close(fd);
        _exit(0);
    }
    (void)close(fd);
    return child;
}

static pid_t spawn_valid_client_with_event(const char *path, int event_fd)
{
    if (event_fd < 0) {
        return -1;
    }
    const pid_t child = fork();
    if (child != 0) {
        return child;
    }

    nx_ipc_request request = {
        .op = NX_IPC_OP_START,
        .unit = "fast",
        .timeout_ms = 500,
    };
    nx_ipc_response response;
    const nx_ipc_code code = nx_ipc_client_call(path, &request, &response, 2000);
    if (code != NX_IPC_OK || response.code != NX_IPC_OK ||
        strcmp(response.payload, "accepted:fast") != 0) {
        _exit(1);
    }
    const char event = 'V';
    if (write(event_fd, &event, 1) != 1) {
        _exit(1);
    }
    _exit(0);
}

static pid_t spawn_malformed_client(const char *path)
{
    const pid_t child = fork();
    if (child != 0) {
        return child;
    }

    const int fd = connect_socket(path);
    if (fd < 0) {
        _exit(1);
    }
    static const char request[] = "NXIP/1 unknown demo 500\n";
    if (send(fd, request, sizeof request - 1, MSG_NOSIGNAL) !=
        (ssize_t)(sizeof request - 1)) {
        (void)close(fd);
        _exit(1);
    }

    char response[256];
    const bool received = read_line(fd, response, sizeof response);
    (void)close(fd);
    if (!received || strncmp(response, "NXIP/1 ERR 1 ", 13) != 0) {
        _exit(1);
    }
    _exit(0);
}

static pid_t spawn_half_frame_client(const char *path)
{
    const pid_t child = fork();
    if (child != 0) {
        return child;
    }

    const int fd = connect_socket(path);
    if (fd < 0) {
        _exit(1);
    }
    static const char partial[] = "NXIP/1 start";
    const ssize_t sent = send(fd, partial, sizeof partial - 1, MSG_NOSIGNAL);
    (void)close(fd);
    _exit(sent == (ssize_t)(sizeof partial - 1) ? 0 : 1);
}

static void test_server_client_roundtrip(void)
{
    char root[] = "/tmp/nx-ipc-server-XXXXXX";
    NX_CHECK(mkdtemp(root) != nullptr);

    char path[128];
    (void)snprintf(path, sizeof path, "%s/control.sock", root);

    nx_ipc_server server = {.fd = -1};
    NX_CHECK(nx_ipc_server_open(&server, path) == NX_IPC_OK);

    /* The server's deadline and accept-loop guarantees require both flags. */
    const int status_flags = fcntl(server.fd, F_GETFL);
    const int descriptor_flags = fcntl(server.fd, F_GETFD);
    NX_CHECK(status_flags >= 0);
    NX_CHECK(descriptor_flags >= 0);
    if (status_flags >= 0) {
        NX_CHECK((status_flags & O_NONBLOCK) != 0);
    }
    if (descriptor_flags >= 0) {
        NX_CHECK((descriptor_flags & FD_CLOEXEC) != 0);
    }

    struct stat metadata;
    NX_CHECK(stat(path, &metadata) == 0);
    NX_CHECK((metadata.st_mode & 0777) == 0600);

    int calls = 0;
    const pid_t child = spawn_valid_client(path);
    NX_CHECK(child > 0);

    int handled = 0;
    NX_CHECK(nx_ipc_server_poll(&server, 2000, 1, handle_request, &calls, &handled) ==
             NX_IPC_OK);
    NX_CHECK(handled == 1);
    NX_CHECK(calls == 1);
    NX_CHECK(wait_child_success(child));

    nx_ipc_server_close(&server);
    NX_CHECK(access(path, F_OK) != 0);
    NX_CHECK(rmdir(root) == 0);
}

static void test_server_handles_multiple_clients_in_one_poll(void)
{
    char root[] = "/tmp/nx-ipc-multi-XXXXXX";
    NX_CHECK(mkdtemp(root) != nullptr);

    char path[128];
    (void)snprintf(path, sizeof path, "%s/control.sock", root);
    nx_ipc_server server = {.fd = -1};
    NX_CHECK(nx_ipc_server_open(&server, path) == NX_IPC_OK);

    int calls = 0;
    const pid_t first = spawn_valid_client(path);
    const pid_t second = spawn_valid_client(path);
    NX_CHECK(first > 0);
    NX_CHECK(second > 0);

    int handled = 0;
    NX_CHECK(nx_ipc_server_poll(&server, 2000, 2, handle_request, &calls, &handled) ==
             NX_IPC_OK);
    NX_CHECK(handled == 2);
    NX_CHECK(calls == 2);
    NX_CHECK(wait_child_success(first));
    NX_CHECK(wait_child_success(second));

    nx_ipc_server_close(&server);
    NX_CHECK(access(path, F_OK) != 0);
    NX_CHECK(rmdir(root) == 0);
}

static void test_slow_client_does_not_block_ready_client(void)
{
    char root[] = "/tmp/nx-ipc-slow-XXXXXX";
    NX_CHECK(mkdtemp(root) != nullptr);

    char path[128];
    (void)snprintf(path, sizeof path, "%s/control.sock", root);
    nx_ipc_server server = {.fd = -1};
    NX_CHECK(nx_ipc_server_open(&server, path) == NX_IPC_OK);

    int events[2] = {0, 0};
    NX_CHECK(pipe(events) == 0);
    const pid_t slow = spawn_slow_partial_client(path, events[1]);
    const pid_t fast = spawn_valid_client_with_event(path, events[1]);
    NX_CHECK(slow > 0);
    NX_CHECK(fast > 0);
    (void)close(events[1]);

    int calls = 0;
    int handled = 0;
    NX_CHECK(nx_ipc_server_poll(&server, 2000, 2, handle_request, &calls, &handled) ==
             NX_IPC_OK);
    NX_CHECK(wait_child_success(slow));
    NX_CHECK(wait_child_success(fast));

    char order[3] = {0};
    const ssize_t received = read(events[0], order, sizeof order - 1);
    NX_CHECK(received == 2);
    if (received == 2) {
        NX_CHECK(order[0] == 'V');
        NX_CHECK(order[1] == 'S');
    }
    NX_CHECK(calls == 1);
    NX_CHECK(handled == 2);

    (void)close(events[0]);
    nx_ipc_server_close(&server);
    NX_CHECK(rmdir(root) == 0);
}

static void test_server_does_not_replace_existing_socket(void)
{
    char root[] = "/tmp/nx-ipc-existing-XXXXXX";
    NX_CHECK(mkdtemp(root) != nullptr);

    char path[128];
    (void)snprintf(path, sizeof path, "%s/control.sock", root);
    nx_ipc_server first = {.fd = -1};
    nx_ipc_server second = {.fd = -1};
    NX_CHECK(nx_ipc_server_open(&first, path) == NX_IPC_OK);
    NX_CHECK(nx_ipc_server_open(&second, path) == NX_IPC_ERR_IO);
    NX_CHECK(first.fd >= 0);
    NX_CHECK(access(path, F_OK) == 0);

    nx_ipc_server_close(&first);
    NX_CHECK(access(path, F_OK) != 0);
    NX_CHECK(rmdir(root) == 0);
}

static void test_server_rejects_malformed_frame(void)
{
    char root[] = "/tmp/nx-ipc-bad-XXXXXX";
    NX_CHECK(mkdtemp(root) != nullptr);

    char path[128];
    (void)snprintf(path, sizeof path, "%s/control.sock", root);

    nx_ipc_server server = {.fd = -1};
    NX_CHECK(nx_ipc_server_open(&server, path) == NX_IPC_OK);

    int calls = 0;
    const pid_t child = spawn_malformed_client(path);
    NX_CHECK(child > 0);

    int handled = 0;
    NX_CHECK(nx_ipc_server_poll(&server, 2000, 1, handle_request, &calls, &handled) ==
             NX_IPC_OK);
    NX_CHECK(handled == 1);
    NX_CHECK(calls == 0);
    NX_CHECK(wait_child_success(child));

    nx_ipc_server_close(&server);
    NX_CHECK(rmdir(root) == 0);
}

static void test_server_descriptor_flag_failures_are_fatal(void)
{
    char root[] = "/tmp/nx-ipc-fd-failure-XXXXXX";
    NX_CHECK(mkdtemp(root) != nullptr);
    char path[128];
    (void)snprintf(path, sizeof path, "%s/control.sock", root);

    nx_ipc_server server = {.fd = -1};
    const int failing_commands[] = {F_GETFD, F_SETFD, F_GETFL, F_SETFL};
    for (size_t i = 0; i < sizeof failing_commands / sizeof failing_commands[0]; ++i) {
        fail_next_fcntl_command = failing_commands[i];
        NX_CHECK(nx_ipc_server_open(&server, path) == NX_IPC_ERR_IO);
        NX_CHECK(server.fd == -1);
        NX_CHECK(access(path, F_OK) != 0);
    }

    fail_next_chmod = true;
    NX_CHECK(nx_ipc_server_open(&server, path) == NX_IPC_ERR_IO);
    NX_CHECK(server.fd == -1);
    NX_CHECK(access(path, F_OK) != 0);

    NX_CHECK(nx_ipc_server_open(&server, path) == NX_IPC_OK);
    const int client = connect_socket(path);
    NX_CHECK(client >= 0);
    fail_next_fcntl_command = F_SETFL;

    int calls = 0;
    int handled = 0;
    NX_CHECK(nx_ipc_server_poll(&server, 0, 1, handle_request, &calls, &handled) ==
             NX_IPC_OK);
    NX_CHECK(server.pending_count == 0);
    NX_CHECK(calls == 0);
    NX_CHECK(handled == 1);
    if (client >= 0) {
        char byte;
        NX_CHECK(recv(client, &byte, 1, 0) == 0);
        (void)close(client);
    }

    nx_ipc_server_close(&server);
    NX_CHECK(access(path, F_OK) != 0);
    NX_CHECK(rmdir(root) == 0);
}

static void test_server_rejects_multiple_frames_on_one_connection(void)
{
    char root[] = "/tmp/nx-ipc-multiframe-XXXXXX";
    NX_CHECK(mkdtemp(root) != nullptr);

    char path[128];
    (void)snprintf(path, sizeof path, "%s/control.sock", root);
    nx_ipc_server server = {.fd = -1};
    NX_CHECK(nx_ipc_server_open(&server, path) == NX_IPC_OK);

    const int client = connect_socket(path);
    NX_CHECK(client >= 0);
    static const char frames[] =
        "NXIP/1 ping - 100\nNXIP/1 ping - 100\n";
    if (client >= 0) {
        NX_CHECK(send(client, frames, sizeof frames - 1, MSG_NOSIGNAL) ==
                 (ssize_t)(sizeof frames - 1));
    }

    int calls = 0;
    int handled = 0;
    NX_CHECK(nx_ipc_server_poll(&server, 1000, 1, handle_request, &calls, &handled) ==
             NX_IPC_OK);
    NX_CHECK(calls == 0);
    NX_CHECK(handled == 1);
    if (client >= 0) {
        char response[256];
        NX_CHECK(read_line(client, response, sizeof response));
        NX_CHECK(strncmp(response, "NXIP/1 ERR 1 ", 13) == 0);
        (void)close(client);
    }

    nx_ipc_server_close(&server);
    NX_CHECK(access(path, F_OK) != 0);
    NX_CHECK(rmdir(root) == 0);
}

static void test_server_ignores_disconnected_partial_frame(void)
{
    char root[] = "/tmp/nx-ipc-half-XXXXXX";
    NX_CHECK(mkdtemp(root) != nullptr);

    char path[128];
    (void)snprintf(path, sizeof path, "%s/control.sock", root);

    nx_ipc_server server = {.fd = -1};
    NX_CHECK(nx_ipc_server_open(&server, path) == NX_IPC_OK);

    int calls = 0;
    const pid_t child = spawn_half_frame_client(path);
    NX_CHECK(child > 0);

    int handled = 0;
    NX_CHECK(nx_ipc_server_poll(&server, 2000, 1, handle_request, &calls, &handled) ==
             NX_IPC_OK);
    NX_CHECK(handled == 1);
    NX_CHECK(calls == 0);
    NX_CHECK(wait_child_success(child));

    nx_ipc_server_close(&server);
    NX_CHECK(rmdir(root) == 0);
}


static void test_server_accepted_client_flags(void)
{
    char root[] = "/tmp/nx-ipc-client-flags-XXXXXX";
    NX_CHECK(mkdtemp(root) != nullptr);

    char path[128];
    (void)snprintf(path, sizeof path, "%s/control.sock", root);
    nx_ipc_server server = {.fd = -1};
    NX_CHECK(nx_ipc_server_open(&server, path) == NX_IPC_OK);

    const int client = connect_socket(path);
    NX_CHECK(client >= 0);
    static const char partial[] = "NXIP/1 start";
    if (client >= 0) {
        NX_CHECK(send(client, partial, sizeof partial - 1, MSG_NOSIGNAL) ==
                 (ssize_t)(sizeof partial - 1));
    }

    int calls = 0;
    int handled = 0;
    NX_CHECK(nx_ipc_server_poll(&server, 0, 1, handle_request, &calls, &handled) ==
             NX_IPC_OK);
    NX_CHECK(server.pending_count == 1);
    if (server.pending_count == 1) {
        const int fd = server.pending_fds[0];
        const int status_flags = fcntl(fd, F_GETFL);
        const int descriptor_flags = fcntl(fd, F_GETFD);
        NX_CHECK(status_flags >= 0);
        NX_CHECK(descriptor_flags >= 0);
        if (status_flags >= 0) {
            NX_CHECK((status_flags & O_NONBLOCK) != 0);
        }
        if (descriptor_flags >= 0) {
            NX_CHECK((descriptor_flags & FD_CLOEXEC) != 0);
        }
    }
    NX_CHECK(calls == 0);
    NX_CHECK(handled == 0);

    if (client >= 0) {
        (void)close(client);
    }
    nx_ipc_server_close(&server);
    NX_CHECK(access(path, F_OK) != 0);
    NX_CHECK(rmdir(root) == 0);
}

static void test_server_argument_validation(void)
{
    nx_ipc_server server = {.fd = -1};
    NX_CHECK(nx_ipc_server_open(nullptr, "/tmp/nx-invalid.sock") ==
             NX_IPC_ERR_BAD_REQUEST);
    NX_CHECK(nx_ipc_server_open(&server, nullptr) == NX_IPC_ERR_BAD_REQUEST);
    NX_CHECK(nx_ipc_server_open(&server, "") == NX_IPC_ERR_BAD_REQUEST);

    char too_long[160];
    memset(too_long, 'x', sizeof too_long);
    too_long[sizeof too_long - 1] = '\0';
    NX_CHECK(nx_ipc_server_open(&server, too_long) == NX_IPC_ERR_BAD_REQUEST);
    NX_CHECK(nx_ipc_server_poll(nullptr, 0, 1, handle_request, nullptr, nullptr) ==
             NX_IPC_ERR_BAD_REQUEST);
}


static void test_server_reclaims_stale_socket_inode(void)
{
    char root[] = "/tmp/nx-ipc-stale-socket-XXXXXX";
    NX_CHECK(mkdtemp(root) != nullptr);

    char path[sizeof(((struct sockaddr_un *)0)->sun_path)];
    const int path_len = snprintf(path, sizeof path, "%s/control.sock", root);
    NX_CHECK(path_len > 0 && (size_t)path_len < sizeof path);
    if (path_len <= 0 || (size_t)path_len >= sizeof path) {
        return;
    }

    const int stale = socket(AF_UNIX, SOCK_STREAM, 0);
    NX_CHECK(stale >= 0);
    if (stale >= 0) {
        struct sockaddr_un addr;
        memset(&addr, 0, sizeof addr);
        addr.sun_family = AF_UNIX;
        memcpy(addr.sun_path, path, (size_t)path_len + 1);
        NX_CHECK(bind(stale, (const struct sockaddr *)&addr, sizeof addr) == 0);
        (void)close(stale);
    }

    struct stat st;
    NX_CHECK(lstat(path, &st) == 0);
    NX_CHECK(S_ISSOCK(st.st_mode));

    nx_ipc_server server = {.fd = -1};
    NX_CHECK(nx_ipc_server_open(&server, path) == NX_IPC_OK);
    NX_CHECK(server.fd >= 0);
    NX_CHECK(lstat(path, &st) == 0);
    NX_CHECK(S_ISSOCK(st.st_mode));

    nx_ipc_server_close(&server);
    NX_CHECK(access(path, F_OK) != 0);
    NX_CHECK(rmdir(root) == 0);
}

int main(void)
{
    test_server_client_roundtrip();
    test_server_handles_multiple_clients_in_one_poll();
    test_slow_client_does_not_block_ready_client();
    test_server_does_not_replace_existing_socket();
    test_server_reclaims_stale_socket_inode();
    test_server_rejects_malformed_frame();
    test_server_ignores_disconnected_partial_frame();
    test_server_rejects_multiple_frames_on_one_connection();
    test_server_descriptor_flag_failures_are_fatal();
    test_server_accepted_client_flags();
    test_server_argument_validation();
    return nx_test_result();
}
