#define _GNU_SOURCE

#include <errno.h>
#include <fcntl.h>
#include <stddef.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <nx/capability.h>

static nx_capabilities nx_caps;
static bool nx_caps_probed;

static bool nx_path_readable(const char *path)
{
    return access(path, R_OK) == 0;
}

static bool nx_dir_writable(const char *path)
{
    return access(path, W_OK | X_OK) == 0;
}

static bool nx_probe_pidfd(void)
{
#ifdef SYS_pidfd_open
    const int fd = (int)syscall(SYS_pidfd_open, getpid(), 0);
    if (fd < 0) {
        return false;
    }
#ifdef SYS_pidfd_send_signal
    const bool usable =
        syscall(SYS_pidfd_send_signal, fd, 0, NULL, 0) == 0;
#else
    const bool usable = false;
#endif
    (void)close(fd);
    return usable;
#else
    return false;
#endif
}

static bool nx_probe_peer_credentials(void)
{
    int pair[2] = {-1, -1};
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair) != 0) {
        return false;
    }
    struct ucred cred;
    socklen_t length = sizeof cred;
    const bool ok = getsockopt(pair[0], SOL_SOCKET, SO_PEERCRED, &cred, &length) == 0;
    (void)close(pair[0]);
    (void)close(pair[1]);
    return ok;
}

static bool nx_try_notify_dir(const char *path)
{
    if (path == nullptr || path[0] == '\0') {
        return false;
    }
    if (mkdir(path, 0700) != 0 && errno != EEXIST) {
        return false;
    }
    return nx_dir_writable(path);
}

static const char *nx_probe_notify_dir(void)
{
    static const char *candidates[] = {"/run/nx-notify", "/tmp/nexora-notify"};
    const char *transport = getenv("NX_NOTIFY_TRANSPORT");
    if (transport != nullptr && strcmp(transport, "abstract") == 0) {
        return nullptr;
    }
    const char *override = getenv("NX_NOTIFY_DIR");
    if (override != nullptr && override[0] != '\0') {
        return nx_try_notify_dir(override) ? override : nullptr;
    }
    for (size_t i = 0; i < sizeof candidates / sizeof candidates[0]; ++i) {
        if (mkdir(candidates[i], 0700) == 0 || errno == EEXIST) {
            if (nx_dir_writable(candidates[i])) {
                return candidates[i];
            }
        }
    }
    return nullptr;
}

static const char *nx_cgroup_root(void)
{
    const char *override = getenv("NX_CGROUP_ROOT");
    return override != nullptr && override[0] != '\0' ? override : "/sys/fs/cgroup";
}

static void nx_probe_cgroup(nx_capabilities *caps)
{
    const char *root = nx_cgroup_root();
    char path[192];
    snprintf(path, sizeof path, "%s/cgroup.controllers", root);
    caps->cgroup_v2 = nx_path_readable(path);
    if (!caps->cgroup_v2) {
        return;
    }
    caps->cgroup_writable = nx_dir_writable(root);
    snprintf(path, sizeof path, "%s/cgroup.kill", root);
    caps->cgroup_kill = nx_path_readable(path);
}

const nx_capabilities *nx_capabilities_get(void)
{
    if (nx_caps_probed) {
        return &nx_caps;
    }
    memset(&nx_caps, 0, sizeof nx_caps);
    nx_probe_cgroup(&nx_caps);
    const char *identity = getenv("NX_PROC_IDENTITY");
    nx_caps.proc_starttime = nx_path_readable("/proc/self/stat") &&
                             !(identity != nullptr && strcmp(identity, "pid") == 0);
    const char *pidfd = getenv("NX_PIDFD");
    nx_caps.pidfd = !(pidfd != nullptr && strcmp(pidfd, "off") == 0) && nx_probe_pidfd();
    nx_caps.peer_credentials = nx_probe_peer_credentials();
    nx_caps.notify_dir = nx_probe_notify_dir();
    nx_caps.notify_abstract = !nx_caps.notify_dir;
    nx_caps_probed = true;
    return &nx_caps;
}

const char *nx_capabilities_cgroup_level(void)
{
    const nx_capabilities *caps = nx_capabilities_get();
    if (caps->cgroup_v2 && caps->cgroup_writable) {
        return caps->cgroup_kill ? "full" : "partial";
    }
    return "none";
}
