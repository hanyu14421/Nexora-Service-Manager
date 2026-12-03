#define _POSIX_C_SOURCE 200809L

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <grp.h>
#include <pwd.h>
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
    base = base != nullptr ? base + 1 : path;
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

static nx_status nx_parse_seconds_ms(const char *value, int min_ms, int max_ms, int *out_ms,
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

static nx_status nx_add_dep(char (*list)[NX_UNIT_NAME_MAX], int *count, const char *value,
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
        if (*count >= NX_UNIT_DEPS_MAX) {
            (void)snprintf(error, error_cap, "too many dependencies (max %d)", NX_UNIT_DEPS_MAX);
            return NX_ERR_INVALID_ARGUMENT;
        }
        if (strlen(token) >= NX_UNIT_NAME_MAX) {
            (void)snprintf(error, error_cap, "dependency name too long");
            return NX_ERR_INVALID_ARGUMENT;
        }
        memcpy(list[*count], token, strlen(token) + 1);
        *count += 1;
    }
    return NX_STATUS_OK;
}

static nx_status nx_add_environment(nx_unit_definition *definition, const char *value,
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

static nx_status nx_parse_signal(const char *value, int *out, char *detail, size_t detail_cap)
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

static nx_status nx_parse_type(const char *value, nx_service_type *type,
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

static nx_status nx_env_assign(nx_unit_definition *definition, const char *token,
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

static nx_status nx_load_environment_file(nx_unit_definition *definition, const char *path,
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
        nx_trim(line);
        if (line[0] == '\0' || line[0] == '#' || line[0] == ';') {
            continue;
        }
        status = nx_env_assign(definition, line, error, error_cap);
        if (status != NX_STATUS_OK) {
            break;
        }
    }
    free(line);
    (void)fclose(file);
    return status;
}

nx_status nx_unit_parse_service_file(nx_unit_registry *registry, const char *path,
                                    char *error, size_t error_cap)
{
    if (registry == nullptr || path == nullptr) {
        return NX_ERR_INVALID_ARGUMENT;
    }

    nx_unit_definition definition;
    memset(&definition, 0, sizeof definition);
    definition.stop_timeout_ms = 2000;
    definition.kill_signal = 15;
    definition.start_limit_burst = NX_UNIT_DEFAULT_START_LIMIT_BURST;
    definition.start_limit_interval_ms = NX_UNIT_DEFAULT_START_LIMIT_INTERVAL_MS;
    definition.type = NX_SVC_TYPE_SIMPLE;
    if (!nx_unit_name_from_path(path, definition.name, sizeof definition.name)) {
        (void)snprintf(error, error_cap, "%s: not a .service file", path);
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
    nx_service_file_section section = NX_SECTION_NONE;
    int ready_ms = 0;
    int stop_ms = 2000;
    int restart_ms = 1000;
    nx_restart_policy restart = NX_RESTART_NONE;
    bool type_set = false;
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
        if (equals == nullptr) {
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
            if (strcmp(line, "Before") == 0) {
                status = nx_add_dep(definition.before, &definition.before_count, value,
                                    detail, sizeof detail);
            } else if (strcmp(line, "After") == 0) {
                status = nx_add_dep(definition.after, &definition.after_count, value,
                                    detail, sizeof detail);
            } else if (strcmp(line, "Requires") == 0) {
                status = nx_add_dep(definition.requires_names, &definition.requires_count, value,
                                    detail, sizeof detail);
            } else if (strcmp(line, "Wants") == 0) {
                status = nx_add_dep(definition.wants, &definition.wants_count, value,
                                    detail, sizeof detail);
            } else {
                (void)snprintf(detail, sizeof detail, "unsupported [Unit] key: %s", line);
                status = NX_ERR_INVALID_ARGUMENT;
            }
            if (status != NX_STATUS_OK) {
                (void)snprintf(error, error_cap, "%s:%u: %s", path, line_number,
                               detail[0] != '\0' ? detail : "invalid setting");
                break;
            }
            continue;
        }

        if (strcmp(line, "StartLimitBurst") == 0) {
            errno = 0;
            char *end = nullptr;
            const long parsed = strtol(value, &end, 10);
            if (errno != 0 || end == value || *end != '\0' || parsed < 1 || parsed > 50) {
                (void)snprintf(detail, sizeof detail, "StartLimitBurst must be 1..50");
                status = NX_ERR_INVALID_ARGUMENT;
            } else {
                definition.start_limit_burst = (int)parsed;
                status = NX_STATUS_OK;
            }
        } else if (strcmp(line, "StartLimitIntervalSec") == 0) {
            int interval_ms = 0;
            status = nx_parse_seconds_ms(value, 0, 3600 * 1000, &interval_ms, detail,
                                         sizeof detail);
            definition.start_limit_interval_ms = interval_ms;
        } else if (strcmp(line, "Type") == 0) {
            if (type_set) {
                (void)snprintf(detail, sizeof detail, "duplicate Type");
                status = NX_ERR_INVALID_ARGUMENT;
            } else {
                status = nx_parse_type(value, &definition.type, detail, sizeof detail);
                type_set = status == NX_STATUS_OK;
            }
        } else if (strcmp(line, "ExecStart") == 0 ||
                   strcmp(line, "ExecStartPre") == 0 ||
                   strcmp(line, "ExecStartPost") == 0 ||
                   strcmp(line, "ExecStop") == 0 ||
                   strcmp(line, "ExecStopPost") == 0 ||
                   strcmp(line, "ExecReload") == 0) {
            nx_unit_command *target = &definition.exec_start;
            const char *label = "ExecStart";
            if (strcmp(line, "ExecStartPre") == 0) {
                target = &definition.exec_start_pre;
                label = "ExecStartPre";
            } else if (strcmp(line, "ExecStartPost") == 0) {
                target = &definition.exec_start_post;
                label = "ExecStartPost";
            } else if (strcmp(line, "ExecStop") == 0) {
                target = &definition.exec_stop;
                label = "ExecStop";
            } else if (strcmp(line, "ExecStopPost") == 0) {
                target = &definition.exec_stop_post;
                label = "ExecStopPost";
            } else if (strcmp(line, "ExecReload") == 0) {
                target = &definition.exec_reload;
                label = "ExecReload";
            }
            if (target->argc != 0) {
                (void)snprintf(detail, sizeof detail, "duplicate %s", label);
                status = NX_ERR_INVALID_ARGUMENT;
            } else {
                status = nx_unit_definition_set_command(target, value, detail, sizeof detail);
            }
        } else if (strcmp(line, "RemainAfterExit") == 0) {
            if (strcmp(value, "yes") == 0 || strcmp(value, "true") == 0 ||
                strcmp(value, "1") == 0) {
                definition.remain_after_exit = true;
                status = NX_STATUS_OK;
            } else if (strcmp(value, "no") == 0 || strcmp(value, "false") == 0 ||
                       strcmp(value, "0") == 0) {
                definition.remain_after_exit = false;
                status = NX_STATUS_OK;
            } else {
                (void)snprintf(detail, sizeof detail, "invalid boolean: %s", value);
                status = NX_ERR_INVALID_ARGUMENT;
            }
        } else if (strcmp(line, "PIDFile") == 0) {
            if (value[0] != '/' || strlen(value) >= sizeof definition.pid_file) {
                (void)snprintf(detail, sizeof detail, "PIDFile must be an absolute path");
                status = NX_ERR_INVALID_ARGUMENT;
            } else {
                memcpy(definition.pid_file, value, strlen(value) + 1);
                status = NX_STATUS_OK;
            }
        } else if (strcmp(line, "Environment") == 0) {
            status = nx_add_environment(&definition, value, detail, sizeof detail);
        } else if (strcmp(line, "User") == 0) {
            if (value[0] == '\0' || strlen(value) >= sizeof definition.user) {
                (void)snprintf(detail, sizeof detail, "invalid User");
                status = NX_ERR_INVALID_ARGUMENT;
            } else {
                memcpy(definition.user, value, strlen(value) + 1);
                status = NX_STATUS_OK;
            }
        } else if (strcmp(line, "Group") == 0) {
            if (value[0] == '\0' || strlen(value) >= sizeof definition.group) {
                (void)snprintf(detail, sizeof detail, "invalid Group");
                status = NX_ERR_INVALID_ARGUMENT;
            } else {
                memcpy(definition.group, value, strlen(value) + 1);
                status = NX_STATUS_OK;
            }
        } else if (strcmp(line, "EnvironmentFile") == 0) {
            if (value[0] != '/' || strlen(value) >= NX_UNIT_ARG_MAX) {
                (void)snprintf(detail, sizeof detail, "EnvironmentFile must be an absolute path");
                status = NX_ERR_INVALID_ARGUMENT;
            } else if (definition.environment_file_count >= NX_UNIT_ENVFILE_MAX) {
                (void)snprintf(detail, sizeof detail, "too many EnvironmentFile entries (max %d)",
                               NX_UNIT_ENVFILE_MAX);
                status = NX_ERR_INVALID_ARGUMENT;
            } else {
                memcpy(definition.environment_files[definition.environment_file_count], value,
                       strlen(value) + 1);
                definition.environment_file_count += 1;
                status = NX_STATUS_OK;
            }
        } else if (strcmp(line, "KillMode") == 0) {
            if (strcmp(value, "control-group") == 0) {
                definition.kill_mode = NX_KILL_CONTROL_GROUP;
                status = NX_STATUS_OK;
            } else if (strcmp(value, "mixed") == 0) {
                definition.kill_mode = NX_KILL_MIXED;
                status = NX_STATUS_OK;
            } else if (strcmp(value, "none") == 0) {
                definition.kill_mode = NX_KILL_NONE;
                status = NX_STATUS_OK;
            } else if (strcmp(value, "process") == 0) {
                definition.kill_mode = NX_KILL_PROCESS;
                status = NX_STATUS_OK;
            } else {
                (void)snprintf(detail, sizeof detail, "unsupported KillMode: %s", value);
                status = NX_ERR_UNSUPPORTED;
            }
        } else if (strcmp(line, "TimeoutStartSec") == 0) {
            status = nx_parse_seconds_ms(value, 0, 3600 * 1000, &ready_ms, detail,
                                         sizeof detail);
        } else if (strcmp(line, "TimeoutStopSec") == 0) {
            status = nx_parse_seconds_ms(value, 0, 3600 * 1000, &stop_ms, detail,
                                         sizeof detail);
        } else if (strcmp(line, "KillSignal") == 0) {
            status = nx_parse_signal(value, &definition.kill_signal, detail, sizeof detail);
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
            status = nx_parse_seconds_ms(value, 0, 3600 * 1000, &restart_ms, detail,
                                         sizeof detail);
        } else if (strcmp(line, "SuccessExitStatus") == 0) {
            char buffer[NX_UNIT_LINE_MAX];
            if (strlen(value) >= sizeof buffer) {
                (void)snprintf(detail, sizeof detail, "SuccessExitStatus too long");
                status = NX_ERR_INVALID_ARGUMENT;
            } else {
                memcpy(buffer, value, strlen(value) + 1);
                status = NX_STATUS_OK;
                char *cursor = buffer;
                while (*cursor != '\0' && status == NX_STATUS_OK) {
                    while (*cursor == ' ' || *cursor == '\t') {
                        cursor++;
                    }
                    if (*cursor == '\0') {
                        break;
                    }
                    errno = 0;
                    char *end = nullptr;
                    const long code = strtol(cursor, &end, 10);
                    if (errno != 0 || end == cursor || code < 0 || code > 255 ||
                        (*end != '\0' && *end != ' ' && *end != '\t')) {
                        (void)snprintf(detail, sizeof detail, "invalid exit status: %.64s", cursor);
                        status = NX_ERR_INVALID_ARGUMENT;
                        break;
                    }
                    bool duplicate = false;
                    for (int i = 0; i < definition.success_exit_code_count; ++i) {
                        if (definition.success_exit_codes[i] == (int)code) {
                            duplicate = true;
                            break;
                        }
                    }
                    if (!duplicate) {
                        if (definition.success_exit_code_count >= NX_UNIT_SUCCESS_EXIT_MAX) {
                            (void)snprintf(detail, sizeof detail,
                                           "too many SuccessExitStatus entries (max %d)",
                                           NX_UNIT_SUCCESS_EXIT_MAX);
                            status = NX_ERR_INVALID_ARGUMENT;
                            break;
                        }
                        definition.success_exit_codes[definition.success_exit_code_count] =
                            (int)code;
                        definition.success_exit_code_count += 1;
                    }
                    cursor = end;
                }
            }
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
    for (int file_index = 0; file_index < definition.environment_file_count; ++file_index) {
        char env_error[128];
        env_error[0] = '\0';
        if (nx_load_environment_file(&definition,
                                     definition.environment_files[file_index],
                                     env_error, sizeof env_error) != NX_STATUS_OK) {
            (void)snprintf(error, error_cap, "%s", env_error);
            return NX_ERR_INVALID_ARGUMENT;
        }
    }
    definition.target_uid = -1;
    definition.target_gid = -1;
    if (definition.user[0] != '\0') {
        struct passwd *account = getpwnam(definition.user);
        if (account != nullptr) {
            definition.target_uid = (int)account->pw_uid;
            definition.target_gid = (int)account->pw_gid;
        } else {
            /* Numeric uid is allowed, same as systemd. */
            errno = 0;
            char *end = nullptr;
            const long numeric = strtol(definition.user, &end, 10);
            if (errno != 0 || end == definition.user || *end != '\0' || numeric < 0 ||
                numeric > 2147483647L) {
                (void)snprintf(error, error_cap, "%s: unknown User: %s", path, definition.user);
                return NX_ERR_INVALID_ARGUMENT;
            }
            definition.target_uid = (int)numeric;
            definition.target_gid = -1;
        }
    }
    if (definition.group[0] != '\0') {
        struct group *account = getgrnam(definition.group);
        if (account != nullptr) {
            definition.target_gid = (int)account->gr_gid;
        } else {
            errno = 0;
            char *end = nullptr;
            const long numeric = strtol(definition.group, &end, 10);
            if (errno != 0 || end == definition.group || *end != '\0' || numeric < 0 ||
                numeric > 2147483647L) {
                (void)snprintf(error, error_cap, "%s: unknown Group: %s", path,
                               definition.group);
                return NX_ERR_INVALID_ARGUMENT;
            }
            definition.target_gid = (int)numeric;
        }
    }
    if (definition.exec_start.argc == 0) {
        (void)snprintf(error, error_cap, "%s: ExecStart is required", path);
        return NX_ERR_INVALID_ARGUMENT;
    }

    definition.ready_timeout_ms = ready_ms;
    definition.stop_timeout_ms = stop_ms;
    definition.restart_policy = restart;
    definition.restart_delay_ms = restart_ms;
    return nx_unit_registry_add(registry, &definition, error, error_cap);
}
