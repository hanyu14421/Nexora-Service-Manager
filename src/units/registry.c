#include <stdio.h>
#include <string.h>

#include <nx/graph.h>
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
    if (registry == nullptr) {
        return;
    }
    registry->count = 0;
    memset(registry->units, 0, sizeof registry->units);
}

nx_unit *nx_unit_find(nx_unit_registry *registry, const char *name)
{
    if (registry == nullptr || name == nullptr) {
        return nullptr;
    }
    for (unsigned i = 0; i < registry->count; ++i) {
        if (strcmp(registry->units[i].definition.name, name) == 0) {
            return &registry->units[i];
        }
    }
    return nullptr;
}

nx_status nx_unit_definition_set_command(nx_unit_command *command, const char *text,
                                        char *error, size_t error_cap)
{
    if (command == nullptr || text == nullptr) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (strlen(text) >= NX_UNIT_LINE_MAX) {
        (void)snprintf(error, error_cap, "command empty or too long");
        return NX_ERR_INVALID_ARGUMENT;
    }

    memset(command, 0, sizeof *command);
    int argc = 0;
    const char *cursor = text;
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
        char *out = command->args[argc];
        size_t used = 0;
        bool quoted = false;
        while (*cursor != '\0' && (quoted || (*cursor != ' ' && *cursor != '\t'))) {
            char ch = *cursor++;
            if (ch == '"') {
                quoted = !quoted;
                continue;
            }
            if (ch == '\\' && (*cursor == '"' || *cursor == '\\')) {
                ch = *cursor++;
            }
            if (used + 1 >= NX_UNIT_ARG_MAX) {
                (void)snprintf(error, error_cap, "command argument too long");
                return NX_ERR_INVALID_ARGUMENT;
            }
            out[used++] = ch;
        }
        if (quoted) {
            (void)snprintf(error, error_cap, "unterminated command quote");
            return NX_ERR_INVALID_ARGUMENT;
        }
        out[used] = '\0';
        command->argv[argc] = out;
        argc++;
    }

    if (argc == 0) {
        (void)snprintf(error, error_cap, "command empty");
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (command->argv[0][0] != '/') {
        (void)snprintf(error, error_cap, "command must be an absolute path");
        return NX_ERR_INVALID_ARGUMENT;
    }

    command->argv[argc] = nullptr;
    command->argc = argc;
    return NX_STATUS_OK;
}

void nx_unit_definition_rebind(nx_unit_definition *definition)
{
    nx_unit_command *commands[] = {
        &definition->exec_start, &definition->exec_start_post, &definition->exec_stop,
        &definition->exec_stop_post, &definition->exec_reload,
    };
    for (size_t c = 0; c < sizeof commands / sizeof commands[0]; ++c) {
        nx_unit_command *command = commands[c];
        for (int i = 0; i < NX_UNIT_ARGV_MAX; ++i) {
            command->argv[i] = i < command->argc ? command->args[i] : nullptr;
        }
        command->argv[NX_UNIT_ARGV_MAX] = nullptr;
    }
    for (int p = 0; p < NX_UNIT_EXEC_PRE_MAX; ++p) {
        nx_unit_command *command = &definition->exec_start_pre[p];
        for (int i = 0; i < NX_UNIT_ARGV_MAX; ++i) {
            command->argv[i] = i < command->argc ? command->args[i] : nullptr;
        }
        command->argv[NX_UNIT_ARGV_MAX] = nullptr;
    }
    for (int i = 0; i < NX_UNIT_ENV_MAX; ++i) {
        definition->envp[i] = i < definition->envc ? definition->env[i] : nullptr;
    }
    definition->envp[NX_UNIT_ENV_MAX] = nullptr;
}

/* 公开结构体里的 name 未必带终止符，先按字段长度确认再参与比较 */
static bool nx_name_terminated(const char *name)
{
    for (size_t i = 0; i < NX_UNIT_NAME_MAX; ++i) {
        if (name[i] == '\0') {
            return true;
        }
    }
    return false;
}

static bool nx_dependency_name_ok(const char *name)
{
    return nx_name_terminated(name) && nx_name_charset_ok(name);
}

static bool nx_env_entry_ok(const char *entry)
{
    const char *equals = strchr(entry, '=');
    if (equals == nullptr || equals == entry) {
        return false;
    }
    for (const char *p = entry; p < equals; ++p) {
        const bool allowed = (*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z') ||
                             (*p >= '0' && *p <= '9') || *p == '_';
        if (!allowed) {
            return false;
        }
    }
    return true;
}

static nx_status nx_validate_definition(const nx_unit_definition *definition,
                                        char *error, size_t error_cap)
{
    if (strlen(definition->name) >= NX_UNIT_NAME_MAX ||
        !nx_name_charset_ok(definition->name)) {
        (void)snprintf(error, error_cap, "invalid unit name");
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (!definition->is_target) {
        if (definition->exec_start.argc <= 0 || definition->exec_start.argc > NX_UNIT_ARGV_MAX) {
            (void)snprintf(error, error_cap, "ExecStart argument count out of range");
            return NX_ERR_INVALID_ARGUMENT;
        }
        if (definition->exec_start.argv[0] == nullptr ||
            definition->exec_start.argv[0][0] != '/') {
            (void)snprintf(error, error_cap, "ExecStart must be an absolute path");
            return NX_ERR_INVALID_ARGUMENT;
        }
    } else if (definition->exec_start.argc != 0 || definition->type != NX_SVC_TYPE_TARGET) {
        (void)snprintf(error, error_cap, "target definition is malformed");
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
    if (definition->reload_timeout_ms < 0 || definition->reload_timeout_ms > 60000) {
        (void)snprintf(error, error_cap, "reload timeout must be 0..60000 ms");
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (definition->start_limit_burst < 1 || definition->start_limit_burst > 50) {
        (void)snprintf(error, error_cap, "StartLimitBurst must be 1..50");
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (definition->start_limit_interval_ms < 0 || definition->start_limit_interval_ms > 3600000) {
        (void)snprintf(error, error_cap, "StartLimitIntervalSec must be 0..3600");
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (definition->working_dir[0] != '\0' && definition->working_dir[0] != '/') {
        (void)snprintf(error, error_cap, "working directory must be absolute");
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (definition->type == NX_SVC_TYPE_FORKING &&
        (definition->pid_file[0] != '/' || strlen(definition->pid_file) >= NX_UNIT_ARG_MAX)) {
        (void)snprintf(error, error_cap, "PIDFile must be an absolute path for Type=forking");
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (definition->type != NX_SVC_TYPE_FORKING && definition->pid_file[0] != '\0') {
        (void)snprintf(error, error_cap, "PIDFile is only valid for Type=forking");
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (definition->type != NX_SVC_TYPE_ONESHOT &&
        definition->type != NX_SVC_TYPE_TARGET && definition->remain_after_exit) {
        (void)snprintf(error, error_cap, "RemainAfterExit is only valid for Type=oneshot or .target");
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (definition->envc < 0 || definition->envc > NX_UNIT_ENV_MAX) {
        (void)snprintf(error, error_cap, "too many Environment entries");
        return NX_ERR_INVALID_ARGUMENT;
    }
    for (int i = 0; i < definition->envc; ++i) {
        if (!nx_env_entry_ok(definition->env[i])) {
            (void)snprintf(error, error_cap, "invalid Environment entry: %s", definition->env[i]);
            return NX_ERR_INVALID_ARGUMENT;
        }
    }
    if (definition->requires_count < 0 || definition->requires_count > NX_UNIT_DEPS_MAX ||
        definition->wants_count < 0 || definition->wants_count > NX_UNIT_DEPS_MAX ||
        definition->after_count < 0 || definition->after_count > NX_UNIT_DEPS_MAX ||
        definition->before_count < 0 || definition->before_count > NX_UNIT_DEPS_MAX ||
        definition->binds_to_count < 0 || definition->binds_to_count > NX_UNIT_DEPS_MAX ||
        definition->join_want_count < 0 || definition->join_want_count > NX_UNIT_DEPS_MAX ||
        definition->join_require_count < 0 || definition->join_require_count > NX_UNIT_DEPS_MAX) {
        (void)snprintf(error, error_cap, "too many dependency entries");
        return NX_ERR_INVALID_ARGUMENT;
    }
    for (int i = 0; i < definition->requires_count; ++i) {
        if (!nx_dependency_name_ok(definition->requires_names[i])) {
            (void)snprintf(error, error_cap, "invalid unit name in Requires");
            return NX_ERR_INVALID_ARGUMENT;
        }
    }
    for (int i = 0; i < definition->wants_count; ++i) {
        if (!nx_dependency_name_ok(definition->wants[i])) {
            (void)snprintf(error, error_cap, "invalid unit name in Wants");
            return NX_ERR_INVALID_ARGUMENT;
        }
    }
    for (int i = 0; i < definition->binds_to_count; ++i) {
        if (!nx_dependency_name_ok(definition->binds_to[i])) {
            (void)snprintf(error, error_cap, "invalid unit name in BindsTo");
            return NX_ERR_INVALID_ARGUMENT;
        }
    }
    for (int i = 0; i < definition->join_want_count; ++i) {
        if (!nx_dependency_name_ok(definition->join_want[i])) {
            (void)snprintf(error, error_cap, "invalid target name in [Join] Want");
            return NX_ERR_INVALID_ARGUMENT;
        }
    }
    for (int i = 0; i < definition->join_require_count; ++i) {
        if (!nx_dependency_name_ok(definition->join_require[i])) {
            (void)snprintf(error, error_cap, "invalid target name in [Join] Require");
            return NX_ERR_INVALID_ARGUMENT;
        }
    }
    for (int i = 0; i < definition->after_count; ++i) {
        if (!nx_dependency_name_ok(definition->after[i])) {
            (void)snprintf(error, error_cap, "invalid unit name in After");
            return NX_ERR_INVALID_ARGUMENT;
        }
    }
    for (int i = 0; i < definition->before_count; ++i) {
        if (!nx_dependency_name_ok(definition->before[i])) {
            (void)snprintf(error, error_cap, "invalid unit name in Before");
            return NX_ERR_INVALID_ARGUMENT;
        }
    }
    return NX_STATUS_OK;
}

static bool nx_definition_counts_ok(const nx_unit_definition *definition)
{
    return definition->requires_count >= 0 && definition->requires_count <= NX_UNIT_DEPS_MAX &&
           definition->wants_count >= 0 && definition->wants_count <= NX_UNIT_DEPS_MAX &&
           definition->after_count >= 0 && definition->after_count <= NX_UNIT_DEPS_MAX &&
           definition->before_count >= 0 && definition->before_count <= NX_UNIT_DEPS_MAX &&
           definition->binds_to_count >= 0 && definition->binds_to_count <= NX_UNIT_DEPS_MAX &&
           definition->join_want_count >= 0 && definition->join_want_count <= NX_UNIT_DEPS_MAX &&
           definition->join_require_count >= 0 &&
           definition->join_require_count <= NX_UNIT_DEPS_MAX;
}

/* 公开结构体的形状校验入口：遍历前先过这一关 */
static nx_status nx_registry_shape_check(const nx_unit_registry *registry,
                                         char *error, size_t error_cap)
{
    if (registry->count > NX_UNIT_MAX) {
        (void)snprintf(error, error_cap, "registry size out of range");
        return NX_ERR_INVALID_ARGUMENT;
    }
    for (unsigned i = 0; i < registry->count; ++i) {
        const nx_unit_definition *definition = &registry->units[i].definition;
        if (!nx_name_terminated(definition->name)) {
            (void)snprintf(error, error_cap, "unit %u: unterminated unit name", i);
            return NX_ERR_INVALID_ARGUMENT;
        }
        if (!nx_definition_counts_ok(definition)) {
            (void)snprintf(error, error_cap, "%s: dependency count out of range",
                           definition->name);
            return NX_ERR_INVALID_ARGUMENT;
        }
        for (int j = 0; j < definition->join_want_count; ++j) {
            if (!nx_name_terminated(definition->join_want[j])) {
                (void)snprintf(error, error_cap, "%s: unterminated Join target", definition->name);
                return NX_ERR_INVALID_ARGUMENT;
            }
        }
        for (int j = 0; j < definition->join_require_count; ++j) {
            if (!nx_name_terminated(definition->join_require[j])) {
                (void)snprintf(error, error_cap, "%s: unterminated Join target", definition->name);
                return NX_ERR_INVALID_ARGUMENT;
            }
        }
    }
    return NX_STATUS_OK;
}

nx_status nx_unit_registry_add(nx_unit_registry *registry, const nx_unit_definition *definition,
                               char *error, size_t error_cap)
{
    if (registry == nullptr || definition == nullptr) {
        return NX_ERR_INVALID_ARGUMENT;
    }

    char detail[96];
    detail[0] = '\0';
    nx_status status = nx_validate_definition(definition, detail, sizeof detail);
    if (status != NX_STATUS_OK) {
        (void)snprintf(error, error_cap, "%s", detail);
        return status;
    }
    if (nx_unit_find(registry, definition->name) != nullptr) {
        (void)snprintf(error, error_cap, "duplicate unit: %s", definition->name);
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (registry->count >= NX_UNIT_MAX) {
        (void)snprintf(error, error_cap, "registry full");
        return NX_ERR_INVALID_ARGUMENT;
    }

    nx_unit *unit = &registry->units[registry->count];
    memset(unit, 0, sizeof *unit);
    /* argv/envp 必须重新指向自身数组，否则复制后成为悬垂指针 */
    memcpy(&unit->definition, definition, sizeof unit->definition);

    nx_unit_definition_rebind(&unit->definition);

    /* 默认值由解析器给出（1000ms）；此处不能再把显式 RestartSec=0 改回 1s。 */
    unit->notify_fd = -1;
    nx_service_init(&unit->service);
    nx_service_instance_init(&unit->instance, &unit->service);
    registry->count += 1;
    return NX_STATUS_OK;
}

nx_status nx_unit_registry_merge(nx_unit_registry *dst, const nx_unit_registry *src,
                                 char *error, size_t error_cap)
{
    if (dst == nullptr || src == nullptr) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (src->count > NX_UNIT_MAX || dst->count > NX_UNIT_MAX) {
        (void)snprintf(error, error_cap, "registry size out of range");
        return NX_ERR_INVALID_ARGUMENT;
    }
    const nx_status dst_shape = nx_registry_shape_check(dst, error, error_cap);
    if (dst_shape != NX_STATUS_OK) {
        return dst_shape;
    }
    if (dst->count + src->count > NX_UNIT_MAX) {
        (void)snprintf(error, error_cap, "registry full");
        return NX_ERR_INVALID_ARGUMENT;
    }
    /* src 内部自重名必须整体拒绝，否则写入后才发现会留下半成品 */
    for (unsigned i = 0; i < src->count; ++i) {
        if (!nx_name_terminated(src->units[i].definition.name)) {
            (void)snprintf(error, error_cap, "unterminated unit name in source");
            return NX_ERR_INVALID_ARGUMENT;
        }
        for (unsigned j = i + 1; j < src->count; ++j) {
            if (strncmp(src->units[i].definition.name, src->units[j].definition.name,
                        NX_UNIT_NAME_MAX) == 0) {
                (void)snprintf(error, error_cap, "duplicate unit in source: %s",
                               src->units[i].definition.name);
                return NX_ERR_INVALID_ARGUMENT;
            }
        }
    }

    for (unsigned i = 0; i < src->count; ++i) {
        char detail[96];
        detail[0] = '\0';
        nx_unit_definition copy;
        memcpy(&copy, &src->units[i].definition, sizeof copy);
        nx_unit_definition_rebind(&copy);
        const nx_status status = nx_validate_definition(&copy, detail, sizeof detail);
        if (status != NX_STATUS_OK) {
            (void)snprintf(error, error_cap, "%s: %s", copy.name, detail);
            return status;
        }
        if (nx_unit_find(dst, copy.name) != nullptr) {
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

static bool nx_join_edge_add(char (*list)[NX_UNIT_NAME_MAX], int *count, const char *name)
{
    for (int i = 0; i < *count; ++i) {
        if (strcmp(list[i], name) == 0) {
            return true;
        }
    }
    if (*count >= NX_UNIT_DEPS_MAX) {
        return false;
    }
    memcpy(list[*count], name, strlen(name) + 1);
    *count += 1;
    return true;
}

static nx_status nx_apply_joins(nx_unit_registry *registry, char *error, size_t error_cap)
{
    for (unsigned i = 0; i < registry->count; ++i) {
        nx_unit_definition *member = &registry->units[i].definition;
        for (int j = 0; j < member->join_want_count; ++j) {
            nx_unit *target = nx_unit_find(registry, member->join_want[j]);
            if (target == nullptr || !target->definition.is_target ||
                target->definition.name[0] == '\0' ||
                strcmp(target->definition.name, member->name) == 0) {
                (void)snprintf(error, error_cap, "%s: [Join] Want target is not a target: %s",
                               member->name, member->join_want[j]);
                return NX_ERR_INVALID_ARGUMENT;
            }
            if (!nx_join_edge_add(target->definition.wants, &target->definition.wants_count,
                                  member->name)) {
                (void)snprintf(error, error_cap, "%s: [Join] exceeds target capacity",
                               target->definition.name);
                return NX_ERR_INVALID_ARGUMENT;
            }
        }
        for (int j = 0; j < member->join_require_count; ++j) {
            nx_unit *target = nx_unit_find(registry, member->join_require[j]);
            if (target == nullptr || !target->definition.is_target ||
                strcmp(target->definition.name, member->name) == 0) {
                (void)snprintf(error, error_cap, "%s: [Join] Require target is not a target: %s",
                               member->name, member->join_require[j]);
                return NX_ERR_INVALID_ARGUMENT;
            }
            if (!nx_join_edge_add(target->definition.requires_names,
                                  &target->definition.requires_count, member->name)) {
                (void)snprintf(error, error_cap, "%s: [Join] exceeds target capacity",
                               target->definition.name);
                return NX_ERR_INVALID_ARGUMENT;
            }
        }
    }
    return NX_STATUS_OK;
}

nx_status nx_unit_registry_validate_deps(nx_unit_registry *registry,
                                         char *error, size_t error_cap)
{
    if (registry == nullptr) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    const nx_status shape = nx_registry_shape_check(registry, error, error_cap);
    if (shape != NX_STATUS_OK) {
        return shape;
    }
    const nx_status joined = nx_apply_joins(registry, error, error_cap);
    if (joined != NX_STATUS_OK) {
        return joined;
    }
    for (unsigned i = 0; i < registry->count; ++i) {
        nx_unit_definition *definition = &registry->units[i].definition;
        for (int d = 0; d < definition->requires_count; ++d) {
            const char *dep = definition->requires_names[d];
            if (strcmp(dep, definition->name) == 0) {
                (void)snprintf(error, error_cap, "%s: Requires self-reference", definition->name);
                return NX_ERR_INVALID_ARGUMENT;
            }
            if (nx_unit_find(registry, dep) == nullptr) {
                (void)snprintf(error, error_cap, "%s: Requires unknown unit: %s",
                               definition->name, dep);
                return NX_ERR_INVALID_ARGUMENT;
            }
        }
        for (int d = 0; d < definition->wants_count; ++d) {
            const char *dep = definition->wants[d];
            if (strcmp(dep, definition->name) == 0) {
                (void)snprintf(error, error_cap, "%s: Wants self-reference", definition->name);
                return NX_ERR_INVALID_ARGUMENT;
            }
            if (nx_unit_find(registry, dep) == nullptr) {
                (void)snprintf(error, error_cap, "%s: Wants unknown unit: %s",
                               definition->name, dep);
                return NX_ERR_INVALID_ARGUMENT;
            }
        }
        for (int d = 0; d < definition->part_of_count; ++d) {
            const char *dep = definition->part_of[d];
            if (strcmp(dep, definition->name) == 0) {
                (void)snprintf(error, error_cap, "%s: PartOf self-reference", definition->name);
                return NX_ERR_INVALID_ARGUMENT;
            }
            if (nx_unit_find(registry, dep) == nullptr) {
                (void)snprintf(error, error_cap, "%s: PartOf unknown unit: %s",
                               definition->name, dep);
                return NX_ERR_INVALID_ARGUMENT;
            }
        }
        for (int d = 0; d < definition->before_count; ++d) {
            if (nx_unit_find(registry, definition->before[d]) == nullptr) {
                (void)snprintf(error, error_cap, "%s: Before unknown unit: %s",
                               definition->name, definition->before[d]);
                return NX_ERR_INVALID_ARGUMENT;
            }
        }
        for (int d = 0; d < definition->after_count; ++d) {
            if (nx_unit_find(registry, definition->after[d]) == nullptr) {
                (void)snprintf(error, error_cap, "%s: After unknown unit: %s",
                               definition->name, definition->after[d]);
                return NX_ERR_INVALID_ARGUMENT;
            }
        }
    }
    return nx_graph_validate(registry, error, error_cap);
}

nx_status nx_unit_registry_add_line(nx_unit_registry *registry, const char *line,
                                    char *error, size_t error_cap)
{
    if (registry == nullptr || line == nullptr) {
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
    if (equals == nullptr) {
        (void)snprintf(error, error_cap, "missing '='");
        return NX_ERR_INVALID_ARGUMENT;
    }
    *equals = '\0';

    nx_unit_definition definition;
    memset(&definition, 0, sizeof definition);
    memcpy(definition.name, buffer, strlen(buffer) + 1);
    definition.stop_timeout_ms = 2000;
    definition.reload_timeout_ms = 30000;
    definition.start_limit_burst = NX_UNIT_DEFAULT_START_LIMIT_BURST;
    definition.start_limit_interval_ms = NX_UNIT_DEFAULT_START_LIMIT_INTERVAL_MS;

    const nx_status status = nx_unit_definition_set_command(&definition.exec_start, equals + 1,
                                                           error, error_cap);
    if (status != NX_STATUS_OK) {
        return status;
    }
    return nx_unit_registry_add(registry, &definition, error, error_cap);
}
