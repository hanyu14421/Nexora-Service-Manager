#define _GNU_SOURCE
#define _POSIX_C_SOURCE 200809L

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <nx/capability.h>
#include <nx/cgroup.h>

#define NX_CGROUP_BASE_NAME "nexora"

static int64_t nx_now_ms(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static const char *nx_cgroup_root(void)
{
    const char *override = getenv("NX_CGROUP_ROOT");
    return override != nullptr && override[0] != '\0' ? override : "/sys/fs/cgroup";
}

static int nx_cgroup_base(char *buffer, size_t cap)
{
    const int written = snprintf(buffer, cap, "%s/" NX_CGROUP_BASE_NAME, nx_cgroup_root());
    if (written < 0 || (size_t)written >= cap) {
        return -1;
    }
    return 0;
}

static bool nx_write_file(const char *path, const char *text)
{
    const int fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0) {
        return false;
    }
    const size_t length = strlen(text);
    const ssize_t written = write(fd, text, length);
    (void)close(fd);
    return written == (ssize_t)length;
}

bool nx_cgroup_available(void)
{
    if (strcmp(nx_capabilities_cgroup_level(), "none") == 0) {
        return false;
    }
    char base[192];
    if (nx_cgroup_base(base, sizeof base) != 0) {
        return false;
    }
    if (mkdir(base, 0755) == 0 || errno == EEXIST) {
        return access(base, W_OK) == 0;
    }
    return false;
}

static bool nx_cgroup_name_ok(const char *name)
{
    if (name == nullptr || name[0] == '\0' || strcmp(name, ".") == 0 ||
        strcmp(name, "..") == 0) {
        return false;
    }
    for (const char *p = name; *p != '\0'; ++p) {
        const char c = *p;
        const bool allowed = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                             (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.';
        if (!allowed) {
            return false;
        }
    }
    return true;
}

nx_status nx_cgroup_create(const char *name, char *path, size_t cap)
{
    if (path == nullptr || !nx_cgroup_name_ok(name)) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    char base[192];
    if (nx_cgroup_base(base, sizeof base) != 0) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (mkdir(base, 0755) != 0 && errno != EEXIST) {
        return NX_ERR_SIGNAL_FAILED;
    }
    const int written = snprintf(path, cap, "%s/%s", base, name);
    if (written < 0 || (size_t)written >= cap) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (mkdir(path, 0755) != 0) {
        if (errno != EEXIST) {
            path[0] = '\0';
            return NX_ERR_SIGNAL_FAILED;
        }
        /* A manager crash can leave an empty per-unit cgroup behind. Reuse only
         * an empty directory: attaching to a stale cgroup that still contains
         * processes would silently take ownership of strangers. */
        if (!nx_cgroup_empty(path)) {
            path[0] = '\0';
            return NX_ERR_SIGNAL_FAILED;
        }
    }
    return NX_STATUS_OK;
}

nx_status nx_cgroup_attach(const char *path, int pid)
{
    if (path == nullptr || path[0] == '\0' || pid <= 0) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    char file[224];
    const int written = snprintf(file, sizeof file, "%s/cgroup.procs", path);
    if (written < 0 || (size_t)written >= sizeof file) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    char text[24];
    (void)snprintf(text, sizeof text, "%d", pid);
    if (!nx_write_file(file, text)) {
        return NX_ERR_SIGNAL_FAILED;
    }
    return NX_STATUS_OK;
}

static int nx_read_pids(const char *path, int *pids, int max)
{
    char file[224];
    const int written = snprintf(file, sizeof file, "%s/cgroup.procs", path);
    if (written < 0 || (size_t)written >= sizeof file) {
        return -1;
    }
    FILE *stream = fopen(file, "r");
    if (stream == nullptr) {
        return -1;
    }
    int count = 0;
    char line[64];
    while (count < max && fgets(line, sizeof line, stream) != nullptr) {
        char *end = nullptr;
        const long pid = strtol(line, &end, 10);
        if (end != line && pid > 0) {
            pids[count++] = (int)pid;
        }
    }
    (void)fclose(stream);
    return count;
}

/* Non-blocking variant for the manager's IPC/event-loop path: write the
 * cgroup-wide kill file, or signal the currently visible members once. The
 * caller re-checks emptiness and retries on a later tick instead of spinning
 * here for up to two seconds. */
nx_status nx_cgroup_kill_once(const char *path)
{
    if (path == nullptr || path[0] == '\0') {
        return NX_ERR_INVALID_ARGUMENT;
    }
    char kill_file[224];
    const int written = snprintf(kill_file, sizeof kill_file, "%s/cgroup.kill", path);
    if (written > 0 && (size_t)written < sizeof kill_file && nx_write_file(kill_file, "1")) {
        return NX_STATUS_OK;
    }
    int pids[64];
    const int count = nx_read_pids(path, pids, 64);
    if (count < 0) {
        return NX_ERR_SIGNAL_FAILED;
    }
    for (int i = 0; i < count; ++i) {
        (void)kill(pids[i], SIGKILL);
    }
    return NX_STATUS_OK;
}

nx_status nx_cgroup_kill(const char *path)
{
    if (path == nullptr || path[0] == '\0') {
        return NX_ERR_INVALID_ARGUMENT;
    }
    char kill_file[224];
    const int written = snprintf(kill_file, sizeof kill_file, "%s/cgroup.kill", path);
    if (written > 0 && (size_t)written < sizeof kill_file && nx_write_file(kill_file, "1")) {
        return NX_STATUS_OK;
    }
    const int64_t deadline_ms = nx_now_ms() + 2000;
    int pids[64];
    for (;;) {
        const int count = nx_read_pids(path, pids, 64);
        if (count < 0) {
            return NX_ERR_SIGNAL_FAILED;
        }
        if (count == 0) {
            return NX_STATUS_OK;
        }
        for (int i = 0; i < count; ++i) {
            (void)kill(pids[i], SIGKILL);
        }
        if (nx_now_ms() >= deadline_ms) {
            return NX_ERR_SIGNAL_FAILED;
        }
        const struct timespec pause = {0, 5 * 1000000L};
        (void)nanosleep(&pause, nullptr);
    }
}

bool nx_cgroup_empty(const char *path)
{
    if (path == nullptr || path[0] == '\0') {
        return true;
    }
    int pids[8];
    return nx_read_pids(path, pids, 8) == 0;
}

nx_status nx_cgroup_destroy(const char *path)
{
    if (path == nullptr || path[0] == '\0') {
        return NX_STATUS_OK;
    }
    if (rmdir(path) == 0 || errno == ENOENT) {
        return NX_STATUS_OK;
    }
    return NX_ERR_REAP_FAILED;
}
