#define _POSIX_C_SOURCE 200809L

#include <stdio.h>
#include <string.h>

#include <nx/cgroup.h>
#include <nx/runtime.h>
#include <nx/control.h>
#include <nx/service.h>
#include <nx/unit.h>

#include "orchestrate_internal.h"

static bool nx_unit_job_active(const nx_unit *unit)
{
    return !nx_operation_is_terminal(&unit->instance.operation);
}

static bool nx_unit_group_gone(const nx_unit *unit)
{
    return unit->instance.pgid <= 0 ||
           !nx_runtime_group_alive(unit->instance.pgid);
}

static bool nx_unit_removable(const nx_unit *unit)
{
    return !nx_unit_job_active(unit) && !unit->instance.has_process &&
           !unit->instance.hook_active && nx_unit_group_gone(unit) &&
           !unit->service.cleanup_pending && nx_orch_cgroup_idle(unit) &&
           unit->service.current == NX_SERVICE_STOPPED && unit->notify_fd < 0;
}

static bool nx_unit_replaceable(const nx_unit *unit)
{
    if (unit->instance.hook_active) {
        /* The old definition's hook still owns a pid. Replacing the definition
         * would not invalidate that handle, but it would make the Unit's
         * configuration and its in-flight resource disagree. */
        return false;
    }
    if (unit->service.current == NX_SERVICE_STOPPED ||
        unit->service.current == NX_SERVICE_FAILED) {
        /* A stopped/failed Unit with leftover resources is not replaceable:
         * the next start would attach the new definition to the old debt. */
        if (unit->instance.has_process || !nx_unit_group_gone(unit) ||
            !nx_orch_cgroup_idle(unit) || unit->service.cleanup_pending) {
            return false;
        }
    }
    return !nx_unit_job_active(unit) && unit->service.current != NX_SERVICE_STARTING &&
           unit->service.current != NX_SERVICE_STOPPING;
}

nx_status nx_manager_reset_failed(nx_manager_control *control, nx_unit *unit)
{
    if (control == nullptr || unit == nullptr) {
        return NX_ERR_INVALID_ARGUMENT;
    }

    (void)nx_manager_cleanup_if_idle(unit);
    if (nx_unit_job_active(unit) || unit->instance.has_process ||
        unit->instance.hook_active || !nx_unit_group_gone(unit) ||
        !nx_orch_cgroup_idle(unit) || unit->service.cleanup_pending) {
        return NX_ERR_CLEANUP_PENDING;
    }
    if (unit->service.current != NX_SERVICE_FAILED) {
        return NX_STATUS_OK;
    }

    unit->auto_restarts = 0;
    unit->limit_window_start_ms = 0;
    unit->restart_at_ms = 0;
    unit->run_since_ms = 0;
    if (unit->cgroup_path[0] != '\0' &&
        nx_cgroup_destroy(unit->cgroup_path) != NX_STATUS_OK) {
        return NX_ERR_CLEANUP_PENDING;
    }
    unit->cgroup_path[0] = '\0';
    unit->cgroup_attached = false;
    const nx_status reset = nx_service_apply(&unit->service, NX_EVENT_RESET_REQUESTED, 0);
    if (reset == NX_STATUS_OK) {
        /* reset-failed clears queued intent as well as the failure record; a
         * leftover start/restart intent would otherwise start the unit again
         * without a new explicit request. */
        unit->start_intent = false;
        unit->restart_intent = false;
        unit->stop_intent = false;
        nx_orch_notify_release_idle(unit);
    }
    return reset;
}

nx_status nx_manager_daemon_reload(nx_manager_control *control, char *summary, size_t summary_cap,
                                  char *error, size_t error_cap)
{
    if (control == nullptr || summary == nullptr || error == nullptr) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (control->unit_source[0] == '\0') {
        (void)snprintf(error, error_cap, "no unit source configured");
        return NX_ERR_UNSUPPORTED;
    }

    nx_unit_registry staging;
    nx_unit_registry_init(&staging);
    nx_status status = nx_unit_load_path(&staging, control->unit_source, error, error_cap);
    if (status != NX_STATUS_OK) {
        return status;
    }
    status = nx_unit_registry_validate_deps(&staging, error, error_cap);
    if (status != NX_STATUS_OK) {
        return status;
    }

    nx_unit_registry *registry = &control->registry;
    unsigned removed = 0;
    unsigned added = 0;
    unsigned updated = 0;

    if (control->unit_source_is_dir) {
        for (unsigned i = 0; i < registry->count; ++i) {
            nx_unit *unit = &registry->units[i];
            if (nx_unit_find(&staging, unit->definition.name) != nullptr) {
                continue;
            }
            /* A stopped notify Unit may still hold its socket because the
             * supervision tick has not run since STOP_COMPLETE. Close an idle
             * socket before deciding removability, then re-check the Unit. */
            nx_orch_notify_release_idle(unit);
            if (!nx_unit_removable(unit)) {
                (void)snprintf(error, error_cap,
                               "cannot remove unit %s: not stopped or resources pending",
                               unit->definition.name);
                return NX_ERR_ILLEGAL_TRANSITION;
            }
            removed += 1;
        }
    }

    for (unsigned i = 0; i < staging.count; ++i) {
        const nx_unit_definition *definition = &staging.units[i].definition;
        nx_unit *unit = nx_unit_find(registry, definition->name);
        if (unit == nullptr) {
            if (!control->unit_source_is_dir) {
                (void)snprintf(error, error_cap,
                               "file source cannot add unit %s; use a directory source",
                               definition->name);
                return NX_ERR_ILLEGAL_TRANSITION;
            }
            added += 1;
            continue;
        }
        if (!nx_unit_replaceable(unit)) {
            (void)snprintf(error, error_cap, "cannot reload unit %s while an operation is active",
                           definition->name);
            return NX_ERR_ILLEGAL_TRANSITION;
        }
        if (unit->service.current != NX_SERVICE_STOPPED &&
            unit->service.current != NX_SERVICE_FAILED &&
            unit->definition.type != definition->type) {
            (void)snprintf(error, error_cap, "cannot change Type of unit %s while it is %s",
                           definition->name,
                           nx_service_state_name(unit->service.current));
            return NX_ERR_ILLEGAL_TRANSITION;
        }
        updated += 1;
    }

    if (registry->count - removed + added > NX_UNIT_MAX) {
        (void)snprintf(error, error_cap, "registry would exceed %d units", NX_UNIT_MAX);
        return NX_ERR_INVALID_ARGUMENT;
    }

    for (unsigned i = 0; i < staging.count; ++i) {
        const nx_unit_definition *definition = &staging.units[i].definition;
        nx_unit *unit = nx_unit_find(registry, definition->name);
        if (unit == nullptr) {
            continue;
        }
        const nx_service_type previous_type = unit->definition.type;
        memcpy(&unit->definition, definition, sizeof unit->definition);
        nx_unit_definition_rebind(&unit->definition);
        if (previous_type == NX_SVC_TYPE_NOTIFY && unit->definition.type != NX_SVC_TYPE_NOTIFY &&
            unit->notify_fd >= 0) {
            nx_notify_close(unit->notify_fd, unit->notify_path);
            unit->notify_fd = -1;
            unit->notify_path[0] = '\0';
        }
    }

    if (control->unit_source_is_dir) {
        unsigned keep = 0;
        for (unsigned i = 0; i < registry->count; ++i) {
            if (nx_unit_find(&staging, registry->units[i].definition.name) != nullptr) {
                registry->units[keep++] = registry->units[i];
            } else {
                /* Removable means the Unit owns no live resource; release the
                 * now-empty per-unit cgroup before dropping the only path that
                 * identifies it, otherwise daemon-reload leaks the directory. */
                nx_orch_cgroup_release(&registry->units[i], nullptr);
            }
        }
        registry->count = keep;
        for (unsigned i = 0; i < registry->count; ++i) {
            nx_unit_definition_rebind(&registry->units[i].definition);
            registry->units[i].instance.service = &registry->units[i].service;
        }
    }

    for (unsigned i = 0; i < staging.count; ++i) {
        const nx_unit_definition *definition = &staging.units[i].definition;
        if (nx_unit_find(registry, definition->name) != nullptr) {
            continue;
        }
        status = nx_unit_registry_add(registry, definition, error, error_cap);
        if (status != NX_STATUS_OK) {
            return status;
        }
    }

    (void)snprintf(summary, summary_cap, "units=%u updated=%u added=%u removed=%u",
                   registry->count, updated, added, removed);
    return NX_STATUS_OK;
}
