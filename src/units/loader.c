#define _POSIX_C_SOURCE 200809L

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include <nx/unit.h>

nx_status nx_unit_load_file(nx_unit_registry *registry, const char *path,
                           char *error, size_t error_cap)
{
    if (registry == nullptr || path == nullptr) {
        return NX_ERR_INVALID_ARGUMENT;
    }

    FILE *file = fopen(path, "r");
    if (file == nullptr) {
        (void)snprintf(error, error_cap, "cannot open %s: %s", path, strerror(errno));
        return NX_ERR_INVALID_ARGUMENT;
    }

    char *line = nullptr;
    size_t capacity = 0;
    ssize_t length = 0;
    unsigned line_number = 0;
    nx_status status = NX_STATUS_OK;

    while ((length = getline(&line, &capacity, file)) >= 0) {
        line_number++;

        while (length > 0 && (line[length - 1] == '\n' || line[length - 1] == '\r')) {
            line[--length] = '\0';
        }
        if (line[0] == '\0' || line[0] == '#') {
            continue;
        }

        char detail[96];
        detail[0] = '\0';
        status = nx_unit_registry_add_line(registry, line, detail, sizeof detail);
        if (status != NX_STATUS_OK) {
            (void)snprintf(error, error_cap, "%s:%u: %s", path, line_number,
                           detail[0] != '\0' ? detail : "invalid unit");
            break;
        }
    }

    free(line);
    (void)fclose(file);
    return status;
}

static bool nx_has_unit_suffix(const char *name)
{
    const size_t length = strlen(name);
    const size_t service = strlen(".service");
    const size_t target = strlen(".target");
    return (length > service && strcmp(name + length - service, ".service") == 0) ||
           (length > target && strcmp(name + length - target, ".target") == 0);
}

static nx_status nx_load_directory(nx_unit_registry *registry, const char *path,
                                   char *error, size_t error_cap)
{

    struct dirent **entries = nullptr;
    const int count = scandir(path, &entries, nullptr, alphasort);
    if (count < 0) {
        (void)snprintf(error, error_cap, "cannot scan %s: %s", path, strerror(errno));
        return NX_ERR_INVALID_ARGUMENT;
    }

    nx_unit_registry staging;
    nx_unit_registry_init(&staging);
    nx_status status = NX_STATUS_OK;
    unsigned parsed = 0;

    for (int i = 0; i < count; ++i) {
        const char *name = entries[i]->d_name;
        if (!nx_has_unit_suffix(name)) {
            continue;
        }

        char file_path[256];
        const int written = snprintf(file_path, sizeof file_path, "%s/%s", path, name);
        if (written < 0 || (size_t)written >= sizeof file_path) {
            (void)snprintf(error, error_cap, "path too long: %s/%s", path, name);
            status = NX_ERR_INVALID_ARGUMENT;
            break;
        }

        status = nx_unit_parse_service_file(&staging, file_path, error, error_cap);
        if (status != NX_STATUS_OK) {
            break;
        }
        parsed += 1;
    }

    for (int i = 0; i < count; ++i) {
        free(entries[i]);
    }
    free(entries);

    if (status != NX_STATUS_OK) {
        return status;
    }
    if (parsed == 0) {
        (void)snprintf(error, error_cap, "%s: no *.service or *.target files", path);
        return NX_ERR_INVALID_ARGUMENT;
    }
    return nx_unit_registry_merge(registry, &staging, error, error_cap);
}

nx_status nx_unit_load_path(nx_unit_registry *registry, const char *path,
                            char *error, size_t error_cap)
{
    if (registry == nullptr || path == nullptr) {
        return NX_ERR_INVALID_ARGUMENT;
    }

    struct stat info;
    if (stat(path, &info) != 0) {
        (void)snprintf(error, error_cap, "cannot stat %s: %s", path, strerror(errno));
        return NX_ERR_INVALID_ARGUMENT;
    }

    if (S_ISDIR(info.st_mode)) {
        return nx_load_directory(registry, path, error, error_cap);
    }
    if (nx_has_unit_suffix(path)) {
        return nx_unit_parse_service_file(registry, path, error, error_cap);
    }
    return nx_unit_load_file(registry, path, error, error_cap);
}
