#define _POSIX_C_SOURCE 200809L

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#include <nx/capability.h>
#include <nx/runtime.h>

#include "test_util.h"

static pid_t send_notify(const char *path, const char *message)
{
    const pid_t child = fork();
    if (child != 0) {
        return child;
    }

    const int fd = socket(AF_UNIX, SOCK_DGRAM, 0);
    if (fd < 0) {
        _exit(1);
    }

    struct sockaddr_un address;
    memset(&address, 0, sizeof address);
    address.sun_family = AF_UNIX;
    (void)snprintf(address.sun_path, sizeof address.sun_path, "%s", path);
    const ssize_t sent = sendto(fd, message, strlen(message), 0,
                                (const struct sockaddr *)&address, sizeof address);
    (void)close(fd);
    _exit(sent == (ssize_t)strlen(message) ? 0 : 1);
}

static bool wait_child(pid_t child)
{
    int status = 0;
    if (waitpid(child, &status, 0) != child) {
        return false;
    }
    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

static void test_notify_socket_permissions_and_cleanup(void)
{
    char root[] = "/tmp/nx-notify-XXXXXX";
    NX_CHECK(mkdtemp(root) != nullptr);

    char path[128];
    (void)snprintf(path, sizeof path, "%s/service.sock", root);
    const int fd = nx_notify_open(path);
    NX_CHECK(fd >= 0);

    struct stat metadata;
    NX_CHECK(stat(path, &metadata) == 0);
    NX_CHECK((metadata.st_mode & 0777) == 0660);

    nx_notify_close(fd, path);
    NX_CHECK(access(path, F_OK) != 0);
    NX_CHECK(rmdir(root) == 0);
}

static void test_notify_accepts_ready_from_expected_pid(void)
{
    char root[] = "/tmp/nx-notify-ready-XXXXXX";
    NX_CHECK(mkdtemp(root) != nullptr);

    char path[128];
    (void)snprintf(path, sizeof path, "%s/service.sock", root);
    const int fd = nx_notify_open(path);
    NX_CHECK(fd >= 0);
    if (fd < 0) {
        (void)rmdir(root);
        return;
    }

    const pid_t child = send_notify(path, "READY=1");
    NX_CHECK(child > 0);
    NX_CHECK(wait_child(child));
    NX_CHECK(nx_notify_poll_ready(fd, (int)child));

    nx_notify_close(fd, path);
    NX_CHECK(rmdir(root) == 0);
}

static void test_notify_rejects_other_sender(void)
{
    char root[] = "/tmp/nx-notify-sender-XXXXXX";
    NX_CHECK(mkdtemp(root) != nullptr);

    char path[128];
    (void)snprintf(path, sizeof path, "%s/service.sock", root);
    const int fd = nx_notify_open(path);
    NX_CHECK(fd >= 0);
    if (fd < 0) {
        (void)rmdir(root);
        return;
    }

    const pid_t child = send_notify(path, "READY=1");
    NX_CHECK(child > 0);
    NX_CHECK(wait_child(child));

    if (nx_capabilities_get()->peer_credentials) {
        NX_CHECK(!nx_notify_poll_ready(fd, (int)getpid()));
    } else {
        NX_CHECK(nx_notify_poll_ready(fd, (int)getpid()));
    }

    nx_notify_close(fd, path);
    NX_CHECK(rmdir(root) == 0);
}

static void test_notify_requires_exact_ready_field(void)
{
    char root[] = "/tmp/nx-notify-token-XXXXXX";
    NX_CHECK(mkdtemp(root) != nullptr);

    char path[128];
    (void)snprintf(path, sizeof path, "%s/service.sock", root);
    const int fd = nx_notify_open(path);
    NX_CHECK(fd >= 0);
    if (fd < 0) {
        (void)rmdir(root);
        return;
    }

    const pid_t child = send_notify(path, "NOT_READY=1");
    NX_CHECK(child > 0);
    NX_CHECK(wait_child(child));
    NX_CHECK(!nx_notify_poll_ready(fd, (int)child));

    nx_notify_close(fd, path);
    NX_CHECK(rmdir(root) == 0);
}

static void test_notify_ready_field_boundaries_and_multiline(void)
{
    char root[] = "/tmp/nx-notify-fields-XXXXXX";
    NX_CHECK(mkdtemp(root) != nullptr);

    char path[128];
    (void)snprintf(path, sizeof path, "%s/service.sock", root);
    const int fd = nx_notify_open(path);
    NX_CHECK(fd >= 0);
    if (fd < 0) {
        (void)rmdir(root);
        return;
    }

    const pid_t almost_ready = send_notify(path, "READY=10");
    NX_CHECK(almost_ready > 0);
    NX_CHECK(wait_child(almost_ready));
    NX_CHECK(!nx_notify_poll_ready(fd, (int)almost_ready));

    const pid_t prefixed = send_notify(path, "XREADY=1");
    NX_CHECK(prefixed > 0);
    NX_CHECK(wait_child(prefixed));
    NX_CHECK(!nx_notify_poll_ready(fd, (int)prefixed));

    const pid_t multiline = send_notify(path, "STATUS=starting\nREADY=1\n");
    NX_CHECK(multiline > 0);
    NX_CHECK(wait_child(multiline));
    NX_CHECK(nx_notify_poll_ready(fd, (int)multiline));

    nx_notify_close(fd, path);
    NX_CHECK(rmdir(root) == 0);
}

static void test_abstract_notify_socket_and_invalid_arguments(void)
{
    char path[96];
    (void)snprintf(path, sizeof path, "@nx-test-notify-%d", (int)getpid());
    const int fd = nx_notify_open(path);
    NX_CHECK(fd >= 0);
    nx_notify_close(fd, path);

    char too_long[160];
    memset(too_long, 'x', sizeof too_long);
    too_long[sizeof too_long - 1] = '\0';
    NX_CHECK(nx_notify_open(nullptr) == -1);
    NX_CHECK(nx_notify_open("") == -1);
    NX_CHECK(nx_notify_open(too_long) == -1);
    nx_notify_close(-1, nullptr);
}

int main(void)
{
    test_notify_socket_permissions_and_cleanup();
    test_notify_accepts_ready_from_expected_pid();
    test_notify_rejects_other_sender();
    test_notify_requires_exact_ready_field();
    test_notify_ready_field_boundaries_and_multiline();
    test_abstract_notify_socket_and_invalid_arguments();
    return nx_test_result();
}
