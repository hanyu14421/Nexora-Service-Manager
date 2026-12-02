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

static bool nx_split_tokens(char *text, nx_unit_definition *definition)
{
    int argc = 0;
    char *cursor = text;
    while (*cursor != '\0') {
        while (*cursor == ' ' || *cursor == '\t') {
            cursor++;
        }
        if (*cursor == '\0') {
            break;
        }
        if (argc >= NX_UNIT_ARGV_MAX) {
            return false;
        }
        char *token = cursor;
        while (*cursor != '\0' && *cursor != ' ' && *cursor != '\t') {
            cursor++;
        }
        const size_t length = (size_t)(cursor - token);
        if (length == 0 || length >= NX_UNIT_ARG_MAX) {
            return false;
        }
        if (*cursor != '\0') {
            *cursor = '\0';
            cursor++;
        }
        memcpy(definition->args[argc], token, length + 1);
        definition->argv[argc] = definition->args[argc];
        argc++;
    }
    if (argc == 0) {
        return false;
    }
    definition->argv[argc] = NULL;
    definition->argc = argc;
    return true;
}

static nx_status nx_commit_unit(nx_unit_registry *registry, const nx_unit_definition *definition)
{
    if (registry->count >= NX_UNIT_MAX) {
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
    nx_service_init(&unit->service);
    nx_service_instance_init(&unit->instance, &unit->service);
    unit->definition.ready_timeout_ms = 0;
    unit->definition.stop_timeout_ms = 2000;

    registry->count += 1;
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
    const char *name = buffer;
    if (strlen(name) >= NX_UNIT_NAME_MAX || !nx_name_charset_ok(name)) {
        (void)snprintf(error, error_cap, "invalid unit name");
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (nx_unit_find(registry, name) != NULL) {
        (void)snprintf(error, error_cap, "duplicate unit: %s", name);
        return NX_ERR_INVALID_ARGUMENT;
    }

    nx_unit_definition definition;
    memset(&definition, 0, sizeof definition);
    memcpy(definition.name, name, strlen(name) + 1);

    char *argv_text = equals + 1;
    if (!nx_split_tokens(argv_text, &definition)) {
        (void)snprintf(error, error_cap, "invalid command line");
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (definition.argv[0][0] != '/') {
        (void)snprintf(error, error_cap, "command must be an absolute path");
        return NX_ERR_INVALID_ARGUMENT;
    }

    const nx_status status = nx_commit_unit(registry, &definition);
    if (status != NX_STATUS_OK) {
        (void)snprintf(error, error_cap, "registry full");
    }
    return status;
}
