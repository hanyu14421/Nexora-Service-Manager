#define _POSIX_C_SOURCE 200809L

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include <nx/control.h>
#include <nx/unit.h>

#define NX_BOOT_DEFAULT_DIR "/etc/nexora/boot"

static const char *nx_boot_dir(void)
{
    const char *path = getenv("NX_BOOT_DIR");
    if (path != nullptr && path[0] != '\0') {
        return path;
    }
    return NX_BOOT_DEFAULT_DIR;
}

static bool nx_boot_path(const nx_unit *unit, char *out, size_t cap)
{
    const int written = snprintf(out, cap, "%s/%s", nx_boot_dir(), unit->definition.name);
    return written > 0 && (size_t)written < cap;
}

bool nx_manager_is_enabled(const nx_unit *unit)
{
    if (unit == nullptr) {
        return false;
    }
    char path[NX_UNIT_ARG_MAX + 64];
    if (!nx_boot_path(unit, path, sizeof path)) {
        return false;
    }
    return access(path, F_OK) == 0;
}

nx_status nx_manager_set_enabled(nx_manager_control *control, nx_unit *unit, bool enabled,
                                 char *error, size_t error_cap)
{
    if (control == nullptr || unit == nullptr) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    char path[NX_UNIT_ARG_MAX + 64];
    if (!nx_boot_path(unit, path, sizeof path)) {
        (void)snprintf(error, error_cap, "boot path too long");
        return NX_ERR_INVALID_ARGUMENT;
    }

    if (enabled) {
        if (mkdir(nx_boot_dir(), 0755) != 0 && errno != EEXIST) {
            (void)snprintf(error, error_cap, "cannot create boot directory %s: %s",
                           nx_boot_dir(), strerror(errno));
            return NX_ERR_EXEC_FAILED;
        }
        FILE *marker = fopen(path, "w");
        if (marker == nullptr) {
            (void)snprintf(error, error_cap, "cannot write %s: %s", path, strerror(errno));
            return NX_ERR_EXEC_FAILED;
        }
        (void)fclose(marker);
        return NX_STATUS_OK;
    }

    if (unlink(path) != 0 && errno != ENOENT) {
        (void)snprintf(error, error_cap, "cannot remove %s: %s", path, strerror(errno));
        return NX_ERR_EXEC_FAILED;
    }
    return NX_STATUS_OK;
}

nx_status nx_manager_start_enabled(nx_manager_control *control, char *error, size_t error_cap)
{
    if (control == nullptr) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    DIR *dir = opendir(nx_boot_dir());
    if (dir == nullptr) {
        if (errno == ENOENT) {
            return NX_STATUS_OK;
        }
        (void)snprintf(error, error_cap, "cannot read boot directory %s: %s", nx_boot_dir(),
                       strerror(errno));
        return NX_ERR_EXEC_FAILED;
    }

    unsigned started = 0;
    struct dirent *entry = nullptr;
    while ((entry = readdir(dir)) != nullptr) {
        if (entry->d_name[0] == '.') {
            continue;
        }
        nx_unit *unit = nx_unit_find(&control->registry, entry->d_name);
        if (unit == nullptr) {
            fprintf(stderr, "nx-manager: boot entry %s: unknown unit\n", entry->d_name);
            (void)fflush(stderr);
            continue;
        }
        if (unit->service.current == NX_SERVICE_RUNNING) {
            continue;
        }
        /* Boot entries are dependency-style activations: no human operator and no
         * socket/timer identity, so they enter through the shared scheduler. */
        const nx_status status =
            nx_manager_activate(control, unit, NX_ACTIVATION_DEPENDENCY, 0, 0);
        if (status != NX_STATUS_OK) {
            fprintf(stderr, "nx-manager: boot start %s failed: %s\n", unit->definition.name,
                    nx_service_status_name(status));
            (void)fflush(stderr);
            continue;
        }
        started += 1;
    }
    (void)closedir(dir);
    if (started > 0) {
        fprintf(stderr, "nx-manager: started %u enabled unit(s)\n", started);
        (void)fflush(stderr);
    }
    return NX_STATUS_OK;
}
