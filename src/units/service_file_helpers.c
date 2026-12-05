#define _POSIX_C_SOURCE 200809L

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <grp.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "service_file_internal.h"

void nx_service_file_trim(char *text)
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

static const char *nx_unit_suffix(const char *base, bool *is_target)
{
    const size_t length = strlen(base);
    const char *service = ".service";
    const char *target = ".target";
    const size_t service_len = strlen(service);
    const size_t target_len = strlen(target);
    if (length > target_len && strcmp(base + length - target_len, target) == 0) {
        *is_target = true;
        return target;
    }
    if (length > service_len && strcmp(base + length - service_len, service) == 0) {
        *is_target = false;
        return service;
    }
    return nullptr;
}

bool nx_service_file_is_target_path(const char *path)
{
    const char *base = strrchr(path, '/');
    base = base != nullptr ? base + 1 : path;
    bool is_target = false;
    return nx_unit_suffix(base, &is_target) != nullptr && is_target;
}

bool nx_service_file_name_from_path(const char *path, char *name, size_t cap)
{
    const char *base = strrchr(path, '/');
    base = base != nullptr ? base + 1 : path;
    bool is_target = false;
    const char *suffix = nx_unit_suffix(base, &is_target);
    (void)is_target;
    if (suffix == nullptr) {
        return false;
    }
    const size_t length = strlen(base) - strlen(suffix);
    if (length == 0 || length >= cap) {
        return false;
    }
    memcpy(name, base, length);
    name[length] = '\0';
    return true;
}

nx_status nx_service_file_parse_seconds_ms(const char *value, int min_ms, int max_ms, int *out_ms,
                                     char *error, size_t error_cap)
{
    /* Accepts what systemd accepts for these keys: an optional decimal
     * fraction and an optional "s" suffix, e.g. 0 / 0.5 / 1.25s / 10. */
    if (value[0] == '\0' || value[0] == '-') {
        (void)snprintf(error, error_cap, "invalid duration: %s", value);
        return NX_ERR_INVALID_ARGUMENT;
    }
    long whole = 0;
    long fraction = 0;
    unsigned fraction_digits = 0;
    const char *cursor = value;
    while (*cursor >= '0' && *cursor <= '9') {
        whole = whole * 10 + (*cursor - '0');
        if (whole > 100000) {
            (void)snprintf(error, error_cap, "duration out of range: %s", value);
            return NX_ERR_INVALID_ARGUMENT;
        }
        cursor++;
    }
    if (whole == 0 && cursor == value) {
        (void)snprintf(error, error_cap, "invalid duration: %s", value);
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (*cursor == '.') {
        cursor++;
        const char *digits = cursor;
        while (*cursor >= '0' && *cursor <= '9') {
            if (fraction_digits < 3) {
                fraction = fraction * 10 + (*cursor - '0');
                fraction_digits++;
            }
            cursor++;
        }
        if (cursor == digits) {
            (void)snprintf(error, error_cap, "invalid duration: %s", value);
            return NX_ERR_INVALID_ARGUMENT;
        }
        while (fraction_digits < 3) {
            fraction *= 10;
            fraction_digits++;
        }
    }
    if (*cursor == 's') {
        cursor++;
    }
    if (*cursor != '\0') {
        (void)snprintf(error, error_cap, "invalid duration: %s", value);
        return NX_ERR_INVALID_ARGUMENT;
    }
    const long ms = whole * 1000 + fraction;
    if (ms < min_ms || ms > max_ms) {
        (void)snprintf(error, error_cap, "duration out of range (%d..%dms): %s", min_ms, max_ms,
                       value);
        return NX_ERR_INVALID_ARGUMENT;
    }
    *out_ms = (int)ms;
    return NX_STATUS_OK;
}

nx_status nx_service_file_add_dep(char (*list)[NX_UNIT_NAME_MAX], int *count, const char *value,
                            char *error, size_t error_cap)
{
    char buffer[NX_UNIT_LINE_MAX];
    const size_t length = strlen(value);
    if (length == 0 || length >= sizeof buffer) {
        (void)snprintf(error, error_cap, "dependency list empty or too long");
        return NX_ERR_INVALID_ARGUMENT;
    }
    memcpy(buffer, value, length + 1);

    char *cursor = buffer;
    while (*cursor != '\0') {
        while (*cursor == ' ' || *cursor == '\t') {
            cursor++;
        }
        if (*cursor == '\0') {
            break;
        }
        char *token = cursor;
        while (*cursor != '\0' && *cursor != ' ' && *cursor != '\t') {
            cursor++;
        }
        if (*cursor != '\0') {
            *cursor = '\0';
            cursor++;
        }
        if (strlen(token) >= NX_UNIT_NAME_MAX) {
            (void)snprintf(error, error_cap, "dependency name too long");
            return NX_ERR_INVALID_ARGUMENT;
        }
        bool duplicate = false;
        for (int i = 0; i < *count; ++i) {
            duplicate = strcmp(list[i], token) == 0;
            if (duplicate) {
                break;
            }
        }
        if (duplicate) {
            continue;
        }
        if (*count >= NX_UNIT_DEPS_MAX) {
            (void)snprintf(error, error_cap, "too many dependencies (max %d)", NX_UNIT_DEPS_MAX);
            return NX_ERR_INVALID_ARGUMENT;
        }
        memcpy(list[*count], token, strlen(token) + 1);
        *count += 1;
    }
    return NX_STATUS_OK;
}

nx_status nx_service_file_add_environment(nx_unit_definition *definition, const char *value,
                                    char *error, size_t error_cap)
{
    char buffer[NX_UNIT_LINE_MAX];
    const size_t length = strlen(value);
    if (length == 0 || length >= sizeof buffer) {
        (void)snprintf(error, error_cap, "Environment empty or too long");
        return NX_ERR_INVALID_ARGUMENT;
    }
    memcpy(buffer, value, length + 1);

    char *cursor = buffer;
    while (*cursor != '\0') {
        while (*cursor == ' ' || *cursor == '\t') {
            cursor++;
        }
        if (*cursor == '\0') {
            break;
        }
        char *token = cursor;
        while (*cursor != '\0' && *cursor != ' ' && *cursor != '\t') {
            cursor++;
        }
        if (*cursor != '\0') {
            *cursor = '\0';
            cursor++;
        }
        if (definition->envc >= NX_UNIT_ENV_MAX) {
            (void)snprintf(error, error_cap, "too many Environment entries (max %d)",
                           NX_UNIT_ENV_MAX);
            return NX_ERR_INVALID_ARGUMENT;
        }
        if (strlen(token) >= NX_UNIT_ARG_MAX) {
            (void)snprintf(error, error_cap, "Environment entry too long");
            return NX_ERR_INVALID_ARGUMENT;
        }
        if (strchr(token, '=') == nullptr || token[0] == '=') {
            (void)snprintf(error, error_cap, "Environment entry must be KEY=VALUE: %s", token);
            return NX_ERR_INVALID_ARGUMENT;
        }
        memcpy(definition->env[definition->envc], token, strlen(token) + 1);
        definition->envc += 1;
    }
    return NX_STATUS_OK;
}

nx_status nx_service_file_parse_signal(const char *value, int *out, char *detail, size_t detail_cap)
{
    static const struct {
        const char *name;
        int signal;
    } signals[] = {
        {"HUP", 1}, {"INT", 2}, {"QUIT", 3}, {"TERM", 15}, {"KILL", 9}, {"USR1", 10}, {"USR2", 12},
    };
    const char *name = value;
    if (strncmp(name, "SIG", 3) == 0) {
        name += 3;
    }
    for (size_t i = 0; i < sizeof signals / sizeof signals[0]; ++i) {
        if (strcmp(name, signals[i].name) == 0) {
            *out = signals[i].signal;
            return NX_STATUS_OK;
        }
    }
    (void)snprintf(detail, detail_cap, "unsupported KillSignal: %s", value);
    return NX_ERR_INVALID_ARGUMENT;
}

nx_status nx_service_file_parse_type(const char *value, nx_service_type *type,
                               char *error, size_t error_cap)
{
    if (strcmp(value, "simple") == 0) {
        *type = NX_SVC_TYPE_SIMPLE;
    } else if (strcmp(value, "exec") == 0) {
        *type = NX_SVC_TYPE_EXEC;
    } else if (strcmp(value, "oneshot") == 0) {
        *type = NX_SVC_TYPE_ONESHOT;
    } else if (strcmp(value, "forking") == 0) {
        *type = NX_SVC_TYPE_FORKING;
    } else if (strcmp(value, "notify") == 0) {
        *type = NX_SVC_TYPE_NOTIFY;
    } else {
        (void)snprintf(error, error_cap, "unsupported Type: %s", value);
        return NX_ERR_UNSUPPORTED;
    }
    return NX_STATUS_OK;
}

nx_status nx_service_file_env_assign(nx_unit_definition *definition, const char *token,
                               char *error, size_t error_cap)
{
    const char *equals = strchr(token, '=');
    if (equals == nullptr || equals == token) {
        (void)snprintf(error, error_cap, "EnvironmentFile entry must be KEY=VALUE: %s", token);
        return NX_ERR_INVALID_ARGUMENT;
    }
    const size_t key_length = (size_t)(equals - token);
    for (int i = 0; i < definition->envc; ++i) {
        if (strncmp(definition->env[i], token, key_length) == 0 &&
            definition->env[i][key_length] == '=') {
            if (strlen(token) >= NX_UNIT_ARG_MAX) {
                (void)snprintf(error, error_cap, "Environment entry too long");
                return NX_ERR_INVALID_ARGUMENT;
            }
            memcpy(definition->env[i], token, strlen(token) + 1);
            return NX_STATUS_OK;
        }
    }
    if (definition->envc >= NX_UNIT_ENV_MAX) {
        (void)snprintf(error, error_cap, "too many Environment entries (max %d)",
                       NX_UNIT_ENV_MAX);
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (strlen(token) >= NX_UNIT_ARG_MAX) {
        (void)snprintf(error, error_cap, "Environment entry too long");
        return NX_ERR_INVALID_ARGUMENT;
    }
    memcpy(definition->env[definition->envc], token, strlen(token) + 1);
    definition->envc += 1;
    return NX_STATUS_OK;
}

nx_status nx_service_file_load_environment_file(nx_unit_definition *definition, const char *path,
                                          char *error, size_t error_cap)
{
    FILE *file = fopen(path, "r");
    if (file == nullptr) {
        (void)snprintf(error, error_cap, "cannot open EnvironmentFile %s: %s", path,
                       strerror(errno));
        return NX_ERR_INVALID_ARGUMENT;
    }
    char *line = nullptr;
    size_t capacity = 0;
    ssize_t length = 0;
    nx_status status = NX_STATUS_OK;
    while ((length = getline(&line, &capacity, file)) >= 0) {
        while (length > 0 && (line[length - 1] == '\n' || line[length - 1] == '\r')) {
            line[--length] = '\0';
        }
        nx_service_file_trim(line);
        if (line[0] == '\0' || line[0] == '#' || line[0] == ';') {
            continue;
        }
        status = nx_service_file_env_assign(definition, line, error, error_cap);
        if (status != NX_STATUS_OK) {
            break;
        }
    }
    free(line);
    (void)fclose(file);
    return status;
}

