#include <stdio.h>
#include <string.h>

#include <nx/unit.h>

static bool nx_name_charset_ok(const char *name)
{
    if (name[0] == '\0') {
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

void nx_unit_registry_init(nx_unit_registry *registry)
{
    if (registry == NULL) {
        return;
    }
    registry->count = 0;
    memset(registry->units, 0, sizeof registry->units);
}

nx_unit *nx_unit_find(nx_unit_registry *registry, const char *name)
{
    if (registry == NULL || name == NULL) {
        return NULL;
    }
    for (unsigned i = 0; i < registry->count; ++i) {
        if (strcmp(registry->units[i].definition.name, name) == 0) {
            return &registry->units[i];
        }
    }
    return NULL;
}

nx_status nx_unit_definition_set_command(nx_unit_definition *definition, const char *text,
                                        char *error, size_t error_cap)
{
    if (definition == NULL || text == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }

    char buffer[NX_UNIT_LINE_MAX];
    const size_t length = strlen(text);
    if (length == 0 || length >= sizeof buffer) {
        (void)snprintf(error, error_cap, "command empty or too long");
        return NX_ERR_INVALID_ARGUMENT;
    }
    memcpy(buffer, text, length + 1);

    int argc = 0;
    char *cursor = buffer;
    while (*cursor != '\0') {
        while (*cursor == ' ' || *cursor == '\t') {
            cursor++;
        }
        if (*cursor == '\0') {
            break;
        }
        if (argc >= NX_UNIT_ARGV_MAX) {
            (void)snprintf(error, error_cap, "too many command arguments");
            return NX_ERR_INVALID_ARGUMENT;
        }
        char *token = cursor;
        while (*cursor != '\0' && *cursor != ' ' && *cursor != '\t') {
            cursor++;
        }
        const size_t token_length = (size_t)(cursor - token);
        if (token_length >= NX_UNIT_ARG_MAX) {
            (void)snprintf(error, error_cap, "command argument too long");
            return NX_ERR_INVALID_ARGUMENT;
        }
        if (*cursor != '\0') {
            *cursor = '\0';
            cursor++;
        }
        memcpy(definition->args[argc], token, token_length + 1);
        definition->argv[argc] = definition->args[argc];
        argc++;
    }

    if (argc == 0) {
        (void)snprintf(error, error_cap, "command empty");
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (definition->argv[0][0] != '/') {
        (void)snprintf(error, error_cap, "command must be an absolute path");
        return NX_ERR_INVALID_ARGUMENT;
    }

    definition->argv[argc] = NULL;
    definition->argc = argc;
    return NX_STATUS_OK;
}

static nx_status nx_validate_definition(const nx_unit_definition *definition,
                                        char *error, size_t error_cap)
{
    if (strlen(definition->name) >= NX_UNIT_NAME_MAX ||
        !nx_name_charset_ok(definition->name)) {
        (void)snprintf(error, error_cap, "invalid unit name");
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (definition->argc <= 0 || definition->argv[0] == NULL ||
        definition->argv[0][0] != '/') {
        (void)snprintf(error, error_cap, "command must be an absolute path");
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (definition->ready_timeout_ms < 0) {
        (void)snprintf(error, error_cap, "invalid ready timeout");
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (definition->stop_timeout_ms <= 0 || definition->stop_timeout_ms > 60000) {
        (void)snprintf(error, error_cap, "stop timeout must be 1..60000 ms");
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (definition->working_dir[0] != '\0' && definition->working_dir[0] != '/') {
        (void)snprintf(error, error_cap, "working directory must be absolute");
        return NX_ERR_INVALID_ARGUMENT;
    }
    return NX_STATUS_OK;
}

nx_status nx_unit_registry_add(nx_unit_registry *registry, const nx_unit_definition *definition,
                               char *error, size_t error_cap)
{
    if (registry == NULL || definition == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }

    char detail[96];
    detail[0] = '\0';
    nx_status status = nx_validate_definition(definition, detail, sizeof detail);
    if (status != NX_STATUS_OK) {
        (void)snprintf(error, error_cap, "%s", detail);
        return status;
    }
    if (nx_unit_find(registry, definition->name) != NULL) {
        (void)snprintf(error, error_cap, "duplicate unit: %s", definition->name);
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (registry->count >= NX_UNIT_MAX) {
        (void)snprintf(error, error_cap, "registry full");
        return NX_ERR_INVALID_ARGUMENT;
    }

    nx_unit *unit = &registry->units[registry->count];
    memset(unit, 0, sizeof *unit);
    memcpy(&unit->definition, definition, sizeof unit->definition);
    /* argv 是指向 args 内部的指针数组：复制后必须重新绑定到本单元自己的 args，
     * 否则会持有调用方栈上临时定义的悬垂指针（曾被实测捕获：exec 返回 ENOENT）。 */
    for (int i = 0; i < NX_UNIT_ARGV_MAX; ++i) {
        unit->definition.argv[i] =
            i < unit->definition.argc ? unit->definition.args[i] : NULL;
    }
    unit->definition.argv[NX_UNIT_ARGV_MAX] = NULL;

    if (unit->definition.restart_delay_ms == 0) {
        unit->definition.restart_delay_ms = 1000;
    }
    nx_service_init(&unit->service);
    nx_service_instance_init(&unit->instance, &unit->service);
    registry->count += 1;
    return NX_STATUS_OK;
}

nx_status nx_unit_registry_merge(nx_unit_registry *dst, const nx_unit_registry *src,
                                 char *error, size_t error_cap)
{
    if (dst == NULL || src == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (dst->count + src->count > NX_UNIT_MAX) {
        (void)snprintf(error, error_cap, "registry full");
        return NX_ERR_INVALID_ARGUMENT;
    }
    /* 先全部校验，再落盘，保证不会因中途重复而半合并。 */
    for (unsigned i = 0; i < src->count; ++i) {
        char detail[96];
        detail[0] = '\0';
        nx_unit_definition copy;
        memcpy(&copy, &src->units[i].definition, sizeof copy);
        for (int a = 0; a < NX_UNIT_ARGV_MAX; ++a) {
            copy.argv[a] = a < copy.argc ? copy.args[a] : NULL;
        }
        copy.argv[NX_UNIT_ARGV_MAX] = NULL;
        const nx_status status = nx_validate_definition(&copy, detail, sizeof detail);
        if (status != NX_STATUS_OK) {
            (void)snprintf(error, error_cap, "%s: %s", copy.name, detail);
            return status;
        }
        if (nx_unit_find(dst, copy.name) != NULL) {
            (void)snprintf(error, error_cap, "duplicate unit: %s", copy.name);
            return NX_ERR_INVALID_ARGUMENT;
        }
    }
    for (unsigned i = 0; i < src->count; ++i) {
        const nx_status status = nx_unit_registry_add(dst, &src->units[i].definition,
                                                      error, error_cap);
        if (status != NX_STATUS_OK) {
            return status;
        }
    }
    return NX_STATUS_OK;
}

nx_status nx_unit_registry_add_line(nx_unit_registry *registry, const char *line,
                                    char *error, size_t error_cap)
{
    if (registry == NULL || line == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }

    char buffer[NX_UNIT_LINE_MAX];
    const size_t length = strlen(line);
    if (length == 0 || length >= sizeof buffer) {
        (void)snprintf(error, error_cap, "line empty or too long");
        return NX_ERR_INVALID_ARGUMENT;
    }
    memcpy(buffer, line, length + 1);

    char *equals = strchr(buffer, '=');
    if (equals == NULL) {
        (void)snprintf(error, error_cap, "missing '='");
        return NX_ERR_INVALID_ARGUMENT;
    }
    *equals = '\0';

    nx_unit_definition definition;
    memset(&definition, 0, sizeof definition);
    memcpy(definition.name, buffer, strlen(buffer) + 1);
    definition.stop_timeout_ms = 2000;

    const nx_status status = nx_unit_definition_set_command(&definition, equals + 1,
                                                           error, error_cap);
    if (status != NX_STATUS_OK) {
        return status;
    }
    return nx_unit_registry_add(registry, &definition, error, error_cap);
}
