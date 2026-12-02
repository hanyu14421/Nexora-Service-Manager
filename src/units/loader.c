#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <nx/unit.h>

nx_status nx_unit_load_file(nx_unit_registry *registry, const char *path,
                           char *error, size_t error_cap)
{
    if (registry == NULL || path == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }

    FILE *file = fopen(path, "r");
    if (file == NULL) {
        (void)snprintf(error, error_cap, "cannot open %s: %s", path, strerror(errno));
        return NX_ERR_INVALID_ARGUMENT;
    }

    char *line = NULL;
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
