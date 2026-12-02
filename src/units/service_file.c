#define _POSIX_C_SOURCE 200809L

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <nx/unit.h>

typedef enum {
    NX_SECTION_NONE = 0,
    NX_SECTION_UNIT,
    NX_SECTION_SERVICE,
} nx_service_file_section;

static void nx_trim(char *text)
{
    size_t start = 0;
    while (text[start] == ' ' || text[start] == '\t') {
        start++;
    }
    if (start != 0) {
        size_t i = 0;
        for (; text[start + i] != '\0'; ++i) {
            text[i] = text[start + i];
        }
        text[i] = '\0';
    }
    size_t end = strlen(text);
    while (end > 0 && (text[end - 1] == ' ' || text[end - 1] == '\t')) {
        text[--end] = '\0';
    }
}

static bool nx_unit_name_from_path(const char *path, char *name, size_t cap)
{
    const char *base = strrchr(path, '/');
    base = base != NULL ? base + 1 : path;
    const size_t length = strlen(base);
    const size_t suffix = strlen(".service");
    if (length <= suffix || strcmp(base + length - suffix, ".service") != 0) {
        return false;
    }
    const size_t name_length = length - suffix;
    if (name_length == 0 || name_length >= cap) {
        return false;
    }
    memcpy(name, base, name_length);
    name[name_length] = '\0';
    return true;
}

static nx_status nx_parse_seconds(const char *value, int min, int max, int *out,
                                  char *error, size_t error_cap)
{
    errno = 0;
    char *end = NULL;
    const long parsed = strtol(value, &end, 10);
    if (errno != 0 || end == value || (*end != '\0' && *end != 's')) {
        (void)snprintf(error, error_cap, "invalid duration: %s", value);
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (*end == 's' && end[1] != '\0') {
        (void)snprintf(error, error_cap, "invalid duration: %s", value);
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (parsed < min || parsed > max) {
        (void)snprintf(error, error_cap, "duration out of range (%d..%ds): %s",
                       min, max, value);
        return NX_ERR_INVALID_ARGUMENT;
    }
    *out = (int)parsed; /* 秒；由调用方统一换算成毫秒 */
    return NX_STATUS_OK;
}

nx_status nx_unit_parse_service_file(nx_unit_registry *registry, const char *path,
                                    char *error, size_t error_cap)
{
    if (registry == NULL || path == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }

    nx_unit_definition definition;
    memset(&definition, 0, sizeof definition);
    definition.stop_timeout_ms = 2000;
    if (!nx_unit_name_from_path(path, definition.name, sizeof definition.name)) {
        (void)snprintf(error, error_cap, "%s: not a .service file", path);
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
    nx_service_file_section section = NX_SECTION_NONE;
    int ready_seconds = 0;
    int stop_seconds = 2;
    int restart_seconds = 1;
    nx_restart_policy restart = NX_RESTART_NONE;
    nx_status status = NX_STATUS_OK;

    while ((length = getline(&line, &capacity, file)) >= 0) {
        line_number++;
        while (length > 0 && (line[length - 1] == '\n' || line[length - 1] == '\r')) {
            line[--length] = '\0';
        }
        nx_trim(line);
        if (line[0] == '\0' || line[0] == '#' || line[0] == ';') {
            continue;
        }

        if (line[0] == '[') {
            const size_t line_length = strlen(line);
            if (line[line_length - 1] != ']') {
                (void)snprintf(error, error_cap, "%s:%u: malformed section header", path,
                               line_number);
                status = NX_ERR_INVALID_ARGUMENT;
                break;
            }
            line[line_length - 1] = '\0';
            const char *header = line + 1;
            if (strcmp(header, "Unit") == 0) {
                section = NX_SECTION_UNIT;
            } else if (strcmp(header, "Service") == 0) {
                section = NX_SECTION_SERVICE;
            } else {
                (void)snprintf(error, error_cap, "%s:%u: unsupported section [%s]", path,
                               line_number, header);
                status = NX_ERR_INVALID_ARGUMENT;
                break;
            }
            continue;
        }

        if (section == NX_SECTION_NONE) {
            (void)snprintf(error, error_cap, "%s:%u: setting outside any section", path,
                           line_number);
            status = NX_ERR_INVALID_ARGUMENT;
            break;
        }

        char *equals = strchr(line, '=');
        if (equals == NULL) {
            (void)snprintf(error, error_cap, "%s:%u: missing '='", path, line_number);
            status = NX_ERR_INVALID_ARGUMENT;
            break;
        }
        *equals = '\0';
        nx_trim(line);
        char *value = equals + 1;
        nx_trim(value);

        char detail[96];
        detail[0] = '\0';

        if (section == NX_SECTION_UNIT) {
            if (strcmp(line, "Description") == 0) {
                if (strlen(value) >= sizeof definition.description) {
                    (void)snprintf(error, error_cap, "%s:%u: Description too long", path,
                                   line_number);
                    status = NX_ERR_INVALID_ARGUMENT;
                    break;
                }
                memcpy(definition.description, value, strlen(value) + 1);
                continue;
            }
            (void)snprintf(error, error_cap, "%s:%u: unsupported [Unit] key: %s", path,
                           line_number, line);
            status = NX_ERR_INVALID_ARGUMENT;
            break;
        }

        if (strcmp(line, "ExecStart") == 0) {
            if (definition.argc != 0) {
                (void)snprintf(error, error_cap, "%s:%u: duplicate ExecStart", path,
                               line_number);
                status = NX_ERR_INVALID_ARGUMENT;
                break;
            }
            status = nx_unit_definition_set_command(&definition, value, detail, sizeof detail);
        } else if (strcmp(line, "TimeoutStartSec") == 0) {
            if (value[0] == '0' && value[1] == '\0') {
                ready_seconds = 0;
            } else {
                status = nx_parse_seconds(value, 1, 60, &ready_seconds, detail, sizeof detail);
            }
        } else if (strcmp(line, "TimeoutStopSec") == 0) {
            status = nx_parse_seconds(value, 1, 60, &stop_seconds, detail, sizeof detail);
        } else if (strcmp(line, "Restart") == 0) {
            if (strcmp(value, "none") == 0) {
                restart = NX_RESTART_NONE;
                status = NX_STATUS_OK;
            } else if (strcmp(value, "on-failure") == 0) {
                restart = NX_RESTART_ON_FAILURE;
                status = NX_STATUS_OK;
            } else if (strcmp(value, "always") == 0) {
                restart = NX_RESTART_ALWAYS;
                status = NX_STATUS_OK;
            } else {
                (void)snprintf(detail, sizeof detail, "unknown Restart policy: %s", value);
                status = NX_ERR_INVALID_ARGUMENT;
            }
        } else if (strcmp(line, "RestartSec") == 0) {
            status = nx_parse_seconds(value, 1, 60, &restart_seconds, detail, sizeof detail);
        } else if (strcmp(line, "WorkingDirectory") == 0) {
            if (value[0] != '/' || strlen(value) >= sizeof definition.working_dir) {
                (void)snprintf(detail, sizeof detail, "WorkingDirectory must be an absolute path");
                status = NX_ERR_INVALID_ARGUMENT;
            } else {
                memcpy(definition.working_dir, value, strlen(value) + 1);
                status = NX_STATUS_OK;
            }
        } else {
            (void)snprintf(detail, sizeof detail, "unsupported [Service] key: %s", line);
            status = NX_ERR_INVALID_ARGUMENT;
        }

        if (status != NX_STATUS_OK) {
            (void)snprintf(error, error_cap, "%s:%u: %s", path, line_number,
                           detail[0] != '\0' ? detail : "invalid setting");
            break;
        }
    }

    free(line);
    (void)fclose(file);

    if (status != NX_STATUS_OK) {
        return status;
    }
    if (definition.argc == 0) {
        (void)snprintf(error, error_cap, "%s: ExecStart is required", path);
        return NX_ERR_INVALID_ARGUMENT;
    }

    definition.ready_timeout_ms = ready_seconds * 1000;
    definition.stop_timeout_ms = stop_seconds * 1000;
    definition.restart_policy = restart;
    definition.restart_delay_ms = restart_seconds * 1000;
    return nx_unit_registry_add(registry, &definition, error, error_cap);
}
