#ifndef NX_ORCHESTRATE_INTERNAL_H
#define NX_ORCHESTRATE_INTERNAL_H

#include <stdbool.h>
#include <stdint.h>

#include <nx/control.h>
#include <nx/unit.h>

#define NX_DEPS_DEPTH_MAX 8
#define NX_SHUTDOWN_TIMEOUT_MS 65000
#define NX_SHUTDOWN_COLLECT_MS 2000

typedef struct {
    nx_unit *unit;
    nx_unit *reconnect_origin;
    bool reconnect;
} nx_stop_plan_entry;

typedef struct {
    nx_stop_plan_entry entries[NX_UNIT_MAX];
    bool visited[NX_UNIT_MAX];
    unsigned count;
    bool reconnect;
} nx_stop_plan;

uint64_t nx_orch_now_ms(void);
bool nx_orch_cgroup_release(nx_unit *unit, const char *reason);
void nx_orch_cgroup_track(nx_unit *unit);
nx_status nx_orch_collect_resources(nx_unit *unit);
void nx_orch_notify_release_idle(nx_unit *unit);
nx_status nx_orch_begin_start(nx_unit *unit);
nx_status nx_orch_begin_stop(nx_unit *unit);
bool nx_orch_generation_budget_at_least(const nx_unit *unit, uint64_t needed);

bool nx_orch_dep_active(const nx_unit *unit);
nx_status nx_orch_mark_start_closure(nx_manager_control *control, nx_unit *unit);
nx_status nx_orch_note_start_request(nx_unit *unit);
bool nx_orch_cgroup_idle(const nx_unit *unit);
nx_status nx_orch_build_stop_plan(nx_manager_control *control, nx_unit *unit,
                                 bool reconnect, nx_stop_plan *plan);
void nx_orch_apply_stop_plan(nx_stop_plan *plan, bool reconnect);
void nx_orch_refresh_wants_receipts(nx_manager_control *control);
void nx_orch_run_jobs(nx_manager_control *control);

void nx_orch_detect_exit(nx_unit *unit);

void nx_orch_enforce_binds(nx_manager_control *control);

#endif
