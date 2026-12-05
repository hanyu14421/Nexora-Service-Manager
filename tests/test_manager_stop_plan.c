#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <nx/control.h>
#include <nx/instance.h>

#include "test_util.h"

static void add_unit(nx_manager_control *control, const char *name)
{
    char dir[] = "/tmp/nx-stop-plan-XXXXXX";
    NX_CHECK(mkdtemp(dir) != nullptr);

    char path[128];
    (void)snprintf(path, sizeof path, "%s/%s.service", dir, name);
    FILE *file = fopen(path, "w");
    NX_CHECK(file != nullptr);
    if (file != nullptr) {
        (void)fprintf(file, "[Service]\nType=simple\nExecStart=/bin/true\n");
        (void)fclose(file);
    }

    char error[128] = {0};
    const nx_status status =
        nx_unit_parse_service_file(&control->registry, path, error, sizeof error);
    (void)unlink(path);
    (void)rmdir(dir);
    NX_CHECK(status == NX_STATUS_OK);
}

static void part_of_unit(nx_unit *dependent, const char *parent)
{
    NX_CHECK(dependent->definition.part_of_count < NX_UNIT_DEPS_MAX);
    (void)snprintf(dependent->definition.part_of[0],
                   sizeof dependent->definition.part_of[0], "%s", parent);
    dependent->definition.part_of_count = 1;
}

static void require_unit(nx_unit *dependent, const char *dependency)
{
    NX_CHECK(dependent->definition.requires_count < NX_UNIT_DEPS_MAX);
    (void)snprintf(dependent->definition.requires_names[0],
                   sizeof dependent->definition.requires_names[0], "%s", dependency);
    dependent->definition.requires_count = 1;
}

static void test_part_of_propagates_stop_and_restart(void)
{
    nx_manager_control control;
    nx_manager_control_init(&control);
    add_unit(&control, "part-parent");
    add_unit(&control, "part-child");
    nx_unit *parent = nx_unit_find(&control.registry, "part-parent");
    nx_unit *child = nx_unit_find(&control.registry, "part-child");
    NX_CHECK(parent != nullptr);
    NX_CHECK(child != nullptr);
    part_of_unit(child, "part-parent");
    parent->service.current = NX_SERVICE_RUNNING;
    parent->service.desired = NX_DESIRED_RUNNING;
    child->service.current = NX_SERVICE_RUNNING;
    child->service.desired = NX_DESIRED_RUNNING;

    NX_CHECK(nx_manager_stop_unit(&control, parent) == NX_STATUS_OK);
    NX_CHECK(child->service.current == NX_SERVICE_STOPPING ||
             child->instance.operation.kind == NX_OP_KIND_STOP);
    NX_CHECK(!child->restart_intent);

    /* Reset intents and prove a restart reaches the PartOf dependent too. */
    child->stop_intent = false;
    child->service.current = NX_SERVICE_RUNNING;
    parent->stop_intent = false;
    parent->service.current = NX_SERVICE_RUNNING;
    NX_CHECK(nx_manager_restart_unit(&control, parent) == NX_STATUS_OK);
    NX_CHECK(child->restart_intent);
}

/* A graph-valid chain can exceed the stop planner's depth bound. Planning must
 * fail before desired state, intents or reconnect metadata are published. */
static void test_over_depth_closure_is_rejected_atomically(void)
{
    nx_manager_control control;
    nx_manager_control_init(&control);

    enum { DEPTH = 10 };
    char names[DEPTH][16];
    nx_unit *units[DEPTH];
    nx_service service_before[DEPTH];
    nx_operation operation_before[DEPTH];
    uint64_t generation_before[DEPTH];
    bool start_before[DEPTH];
    bool stop_before[DEPTH];
    bool restart_before[DEPTH];
    char reconnect_before[DEPTH][NX_UNIT_NAME_MAX];
    uint64_t reconnect_generation_before[DEPTH];
    for (unsigned i = 0; i < DEPTH; ++i) {
        (void)snprintf(names[i], sizeof names[i], "depth-%02u", i);
        add_unit(&control, names[i]);
        units[i] = nx_unit_find(&control.registry, names[i]);
        NX_CHECK(units[i] != nullptr);
        units[i]->service.current = NX_SERVICE_RUNNING;
        units[i]->service.desired = NX_DESIRED_RUNNING;
        units[i]->instance.generation_counter = 7;
    }
    for (unsigned i = 1; i < DEPTH; ++i) {
        require_unit(units[i], names[i - 1]);
    }
    for (unsigned i = 0; i < DEPTH; ++i) {
        service_before[i] = units[i]->service;
        operation_before[i] = units[i]->instance.operation;
        generation_before[i] = units[i]->instance.generation_counter;
        start_before[i] = units[i]->start_intent;
        stop_before[i] = units[i]->stop_intent;
        restart_before[i] = units[i]->restart_intent;
        (void)snprintf(reconnect_before[i], sizeof reconnect_before[i], "%s",
                       units[i]->reconnect_after);
        reconnect_generation_before[i] = units[i]->reconnect_generation;
    }

    NX_CHECK(nx_manager_stop_unit(&control, units[0]) == NX_ERR_ILLEGAL_TRANSITION);
    for (unsigned i = 0; i < DEPTH; ++i) {
        NX_CHECK(units[i]->service.current == service_before[i].current);
        NX_CHECK(units[i]->service.desired == service_before[i].desired);
        NX_CHECK(units[i]->service.failure_stage == service_before[i].failure_stage);
        NX_CHECK(units[i]->service.failure_code == service_before[i].failure_code);
        NX_CHECK(units[i]->service.cleanup_pending == service_before[i].cleanup_pending);
        NX_CHECK(units[i]->service.restart_after_stop ==
                 service_before[i].restart_after_stop);
        NX_CHECK(units[i]->service.transition_count == service_before[i].transition_count);
        NX_CHECK(units[i]->instance.operation.kind == operation_before[i].kind);
        NX_CHECK(units[i]->instance.operation.phase == operation_before[i].phase);
        NX_CHECK(units[i]->instance.operation.generation == operation_before[i].generation);
        NX_CHECK(units[i]->instance.generation_counter == generation_before[i]);
        NX_CHECK(units[i]->start_intent == start_before[i]);
        NX_CHECK(units[i]->stop_intent == stop_before[i]);
        NX_CHECK(units[i]->restart_intent == restart_before[i]);
        NX_CHECK(strcmp(units[i]->reconnect_after, reconnect_before[i]) == 0);
        NX_CHECK(units[i]->reconnect_generation == reconnect_generation_before[i]);
    }

    NX_CHECK(nx_manager_restart_unit(&control, units[0]) == NX_ERR_ILLEGAL_TRANSITION);
    for (unsigned i = 0; i < DEPTH; ++i) {
        NX_CHECK(units[i]->service.current == service_before[i].current);
        NX_CHECK(units[i]->service.desired == service_before[i].desired);
        NX_CHECK(units[i]->service.failure_stage == service_before[i].failure_stage);
        NX_CHECK(units[i]->service.failure_code == service_before[i].failure_code);
        NX_CHECK(units[i]->service.cleanup_pending == service_before[i].cleanup_pending);
        NX_CHECK(units[i]->service.restart_after_stop ==
                 service_before[i].restart_after_stop);
        NX_CHECK(units[i]->service.transition_count == service_before[i].transition_count);
        NX_CHECK(units[i]->instance.operation.kind == operation_before[i].kind);
        NX_CHECK(units[i]->instance.operation.phase == operation_before[i].phase);
        NX_CHECK(units[i]->instance.operation.generation == operation_before[i].generation);
        NX_CHECK(units[i]->instance.generation_counter == generation_before[i]);
        NX_CHECK(units[i]->start_intent == start_before[i]);
        NX_CHECK(units[i]->stop_intent == stop_before[i]);
        NX_CHECK(units[i]->restart_intent == restart_before[i]);
        NX_CHECK(strcmp(units[i]->reconnect_after, reconnect_before[i]) == 0);
        NX_CHECK(units[i]->reconnect_generation == reconnect_generation_before[i]);
    }
}

int main(void)
{
    test_part_of_propagates_stop_and_restart();
    test_over_depth_closure_is_rejected_atomically();
    return nx_test_result();
}
