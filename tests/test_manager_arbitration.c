#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <signal.h>
#include <unistd.h>

#include <nx/instance.h>

#include <nx/control.h>

#include "test_util.h"

static void add_unit(nx_manager_control *control, const char *name)
{
    char dir[] = "/tmp/nx-arb-XXXXXX";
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
    const nx_status status = nx_unit_parse_service_file(&control->registry, path, error, sizeof error);
    (void)unlink(path);
    (void)rmdir(dir);
    if (status != NX_STATUS_OK) {
        (void)fprintf(stderr, "load %s: %s (%s)\n", name, nx_service_status_name(status),
                      error);
    }
    NX_CHECK(status == NX_STATUS_OK);
}

static nx_unit *unit_of(nx_manager_control *control, const char *name)
{
    nx_unit *unit = nx_unit_find(&control->registry, name);
    NX_CHECK(unit != nullptr);
    return unit;
}

static void test_restart_during_stopping_records_desired(void)
{
    nx_manager_control control;
    nx_manager_control_init(&control);
    add_unit(&control, "linger");
    nx_unit *unit = unit_of(&control, "linger");

    unit->service.current = NX_SERVICE_STOPPING;
    unit->service.desired = NX_DESIRED_STOPPED;

    const nx_status status = nx_manager_restart_unit(&control, unit);
    NX_CHECK(status == NX_STATUS_OK);
    NX_CHECK(unit->service.current == NX_SERVICE_STOPPING);
    NX_CHECK(unit->service.desired == NX_DESIRED_RUNNING);
    NX_CHECK(unit->service.restart_after_stop);
    NX_CHECK(unit->restart_intent);
    NX_CHECK(!unit->start_intent);
}

static void test_explicit_stop_cancels_queued_restart(void)
{
    nx_manager_control control;
    nx_manager_control_init(&control);
    add_unit(&control, "linger");
    nx_unit *unit = unit_of(&control, "linger");

    unit->service.current = NX_SERVICE_STOPPING;
    unit->service.desired = NX_DESIRED_STOPPED;
    NX_CHECK(nx_manager_restart_unit(&control, unit) == NX_STATUS_OK);

    NX_CHECK(nx_manager_stop_unit(&control, unit) == NX_STATUS_OK);
    NX_CHECK(unit->service.desired == NX_DESIRED_STOPPED);
    NX_CHECK(!unit->service.restart_after_stop);
    NX_CHECK(!unit->restart_intent);
    /* stop_intent is consumed as soon as the stop operation begins. */
}

static void test_start_during_stopping_records_desired(void)
{
    nx_manager_control control;
    nx_manager_control_init(&control);
    add_unit(&control, "slow");
    nx_unit *unit = unit_of(&control, "slow");

    unit->service.current = NX_SERVICE_STOPPING;
    unit->service.desired = NX_DESIRED_STOPPED;
    NX_CHECK(nx_manager_start_unit(&control, unit) == NX_STATUS_OK);
    NX_CHECK(unit->service.desired == NX_DESIRED_RUNNING);
    NX_CHECK(unit->start_intent);
}

static void test_stop_running_records_desired_immediately(void)
{
    nx_manager_control control;
    nx_manager_control_init(&control);
    add_unit(&control, "app");
    nx_unit *unit = unit_of(&control, "app");

    unit->service.current = NX_SERVICE_RUNNING;
    unit->service.desired = NX_DESIRED_RUNNING;
    NX_CHECK(nx_manager_stop_unit(&control, unit) == NX_STATUS_OK);
    NX_CHECK(unit->service.desired == NX_DESIRED_STOPPED);
    NX_CHECK(unit->service.current != NX_SERVICE_RUNNING);
    NX_CHECK(!unit->service.restart_after_stop);
}

static void test_stop_begin_accepts_recorded_request(void)
{
    nx_service service;
    nx_service_init(&service);
    service.current = NX_SERVICE_STOPPING;
    service.desired = NX_DESIRED_STOPPED;
    service.restart_after_stop = false;

    nx_service_instance instance;
    nx_service_instance_init(&instance, &service);
    nx_stop_params params = {
        .stop_timeout_ms = 100,
        .kill_signal = SIGTERM,
        .kill_mode = NX_KILL_CONTROL_GROUP,
    };
    NX_CHECK(nx_service_instance_stop_begin(&instance, &params) == NX_STATUS_OK);
    NX_CHECK(service.current == NX_SERVICE_STOPPING);
    NX_CHECK(instance.operation.kind == NX_OP_KIND_STOP);
}

static void test_duplicate_start_keeps_generation(void)
{
    nx_manager_control control;
    nx_manager_control_init(&control);
    add_unit(&control, "app");
    nx_unit *unit = unit_of(&control, "app");

    unit->service.current = NX_SERVICE_RUNNING;
    unit->service.desired = NX_DESIRED_RUNNING;
    unit->instance.generation_counter = 7;
    NX_CHECK(nx_manager_start_unit(&control, unit) == NX_STATUS_OK);
    NX_CHECK(unit->service.current == NX_SERVICE_RUNNING);
    NX_CHECK(unit->instance.generation_counter == 7);
}

static void test_failed_start_waits_for_cleanup(void)
{
    nx_manager_control control;
    nx_manager_control_init(&control);
    add_unit(&control, "fail");
    nx_unit *unit = unit_of(&control, "fail");

    unit->service.current = NX_SERVICE_FAILED;
    unit->service.cleanup_pending = true;
    unit->instance.has_process = true;
    NX_CHECK(nx_manager_start_unit(&control, unit) == NX_ERR_CLEANUP_PENDING);
    NX_CHECK(unit->service.current == NX_SERVICE_FAILED);
}

static void test_stop_cancels_clean_exit_autorestart(void)
{
    nx_manager_control control;
    nx_manager_control_init(&control);
    add_unit(&control, "flap");
    nx_unit *unit = unit_of(&control, "flap");

    unit->service.current = NX_SERVICE_STOPPED;
    unit->service.desired = NX_DESIRED_RUNNING;
    unit->definition.restart_policy = NX_RESTART_ALWAYS;
    NX_CHECK(nx_manager_stop_unit(&control, unit) == NX_STATUS_OK);
    NX_CHECK(unit->service.desired == NX_DESIRED_STOPPED);
    NX_CHECK(unit->service.restart_after_stop == false);
}


static void test_stop_start_stop_sequence_is_last_request_wins(void)
{
    nx_manager_control control;
    nx_manager_control_init(&control);
    add_unit(&control, "sequence");
    nx_unit *unit = unit_of(&control, "sequence");

    unit->service.current = NX_SERVICE_STOPPING;
    unit->service.desired = NX_DESIRED_STOPPED;

    NX_CHECK(nx_manager_start_unit(&control, unit) == NX_STATUS_OK);
    NX_CHECK(unit->service.desired == NX_DESIRED_RUNNING);
    NX_CHECK(unit->start_intent);

    NX_CHECK(nx_manager_stop_unit(&control, unit) == NX_STATUS_OK);
    NX_CHECK(unit->service.current != NX_SERVICE_RUNNING);
    NX_CHECK(unit->service.desired == NX_DESIRED_STOPPED);
    NX_CHECK(!unit->service.restart_after_stop);
    NX_CHECK(!unit->restart_intent);
    NX_CHECK(!unit->start_intent);
}

static void test_repeated_stop_while_stopping_is_idempotent(void)
{
    nx_manager_control control;
    nx_manager_control_init(&control);
    add_unit(&control, "repeat");
    nx_unit *unit = unit_of(&control, "repeat");

    unit->service.current = NX_SERVICE_STOPPING;
    unit->service.desired = NX_DESIRED_STOPPED;

    NX_CHECK(nx_manager_stop_unit(&control, unit) == NX_STATUS_OK);
    const uint64_t generation = unit->instance.generation_counter;
    const uint64_t operation_generation = unit->instance.operation.generation;
    NX_CHECK(unit->instance.operation.kind == NX_OP_KIND_STOP);
    NX_CHECK(unit->service.desired == NX_DESIRED_STOPPED);
    NX_CHECK(!unit->service.restart_after_stop);

    NX_CHECK(nx_manager_stop_unit(&control, unit) == NX_STATUS_OK);
    NX_CHECK(unit->service.current != NX_SERVICE_RUNNING);
    NX_CHECK(unit->service.desired == NX_DESIRED_STOPPED);
    NX_CHECK(!unit->service.restart_after_stop);
    NX_CHECK(unit->instance.generation_counter == generation);
    NX_CHECK(unit->instance.operation.kind == NX_OP_KIND_STOP);
    NX_CHECK(unit->instance.operation.generation == operation_generation);
}

static void test_start_request_does_not_duplicate_running_generation(void)
{
    nx_manager_control control;
    nx_manager_control_init(&control);
    add_unit(&control, "already-running");
    nx_unit *unit = unit_of(&control, "already-running");

    unit->service.current = NX_SERVICE_RUNNING;
    unit->service.desired = NX_DESIRED_RUNNING;
    unit->instance.generation_counter = 19;

    NX_CHECK(nx_manager_start_unit(&control, unit) == NX_STATUS_OK);
    NX_CHECK(unit->service.current == NX_SERVICE_RUNNING);
    NX_CHECK(unit->service.desired == NX_DESIRED_RUNNING);
    NX_CHECK(unit->instance.generation_counter == 19);
    NX_CHECK(!unit->start_intent);
    NX_CHECK(!unit->stop_intent);
}

static void test_restart_then_explicit_stop_cancels_reconnect_intent(void)
{
    nx_manager_control control;
    nx_manager_control_init(&control);
    add_unit(&control, "restart-stop");
    nx_unit *unit = unit_of(&control, "restart-stop");

    unit->service.current = NX_SERVICE_STOPPING;
    unit->service.desired = NX_DESIRED_STOPPED;
    unit->restart_intent = false;
    unit->start_intent = false;

    NX_CHECK(nx_manager_restart_unit(&control, unit) == NX_STATUS_OK);
    NX_CHECK(unit->service.desired == NX_DESIRED_RUNNING);
    NX_CHECK(unit->service.restart_after_stop);
    NX_CHECK(unit->restart_intent);

    NX_CHECK(nx_manager_stop_unit(&control, unit) == NX_STATUS_OK);
    NX_CHECK(unit->service.desired == NX_DESIRED_STOPPED);
    NX_CHECK(!unit->service.restart_after_stop);
    NX_CHECK(!unit->restart_intent);
    NX_CHECK(unit->reconnect_after[0] == '\0');
    NX_CHECK(unit->reconnect_generation == 0);
}


static void require_unit(nx_unit *unit, const char *dependency)
{
    unit->definition.requires_count = 1;
    (void)snprintf(unit->definition.requires_names[0],
                   sizeof unit->definition.requires_names[0], "%s", dependency);
}

static void test_reconnect_gate_rejects_old_dependency_generation(void)
{
    nx_manager_control control;
    nx_manager_control_init(&control);
    add_unit(&control, "origin");
    add_unit(&control, "dependent");
    nx_unit *origin = unit_of(&control, "origin");
    nx_unit *dependent = unit_of(&control, "dependent");
    require_unit(dependent, "origin");

    origin->service.current = NX_SERVICE_STOPPED;
    origin->service.desired = NX_DESIRED_RUNNING;
    origin->instance.generation_counter = 5;
    dependent->service.current = NX_SERVICE_STOPPED;
    dependent->service.desired = NX_DESIRED_RUNNING;
    dependent->start_intent = true;
    (void)snprintf(dependent->reconnect_after, sizeof dependent->reconnect_after,
                   "%s", "origin");
    dependent->reconnect_generation = 6;

    nx_manager_pump(&control);
    NX_CHECK(dependent->service.current == NX_SERVICE_STOPPED);
    NX_CHECK(dependent->start_intent);
    NX_CHECK(dependent->instance.generation_counter == 0);

    origin->service.current = NX_SERVICE_RUNNING;
    nx_manager_pump(&control);
    NX_CHECK(dependent->service.current == NX_SERVICE_STOPPED);
    NX_CHECK(dependent->start_intent);
    NX_CHECK(dependent->instance.generation_counter == 0);

    origin->instance.generation_counter = 6;
    nx_manager_pump(&control);
    NX_CHECK(dependent->service.current == NX_SERVICE_STARTING ||
             dependent->service.current == NX_SERVICE_RUNNING);
    NX_CHECK(dependent->instance.generation_counter == 1);
    NX_CHECK(!dependent->start_intent);
    NX_CHECK(dependent->reconnect_after[0] == '\0');
    NX_CHECK(dependent->reconnect_generation == 0);
}

static void test_multiple_dependents_wait_for_same_new_generation(void)
{
    nx_manager_control control;
    nx_manager_control_init(&control);
    add_unit(&control, "origin");
    add_unit(&control, "dependent-a");
    add_unit(&control, "dependent-b");
    nx_unit *origin = unit_of(&control, "origin");
    nx_unit *a = unit_of(&control, "dependent-a");
    nx_unit *b = unit_of(&control, "dependent-b");
    require_unit(a, "origin");
    require_unit(b, "origin");

    origin->service.current = NX_SERVICE_RUNNING;
    origin->service.desired = NX_DESIRED_RUNNING;
    origin->instance.generation_counter = 12;
    nx_unit *dependents[] = {a, b};
    for (unsigned i = 0; i < 2; ++i) {
        nx_unit *dependent = dependents[i];
        dependent->service.current = NX_SERVICE_STOPPED;
        dependent->service.desired = NX_DESIRED_RUNNING;
        dependent->start_intent = true;
        (void)snprintf(dependent->reconnect_after,
                       sizeof dependent->reconnect_after, "%s", "origin");
        dependent->reconnect_generation = 13;
    }

    nx_manager_pump(&control);
    NX_CHECK(a->instance.generation_counter == 0);
    NX_CHECK(b->instance.generation_counter == 0);
    NX_CHECK(a->start_intent && b->start_intent);

    origin->instance.generation_counter = 13;
    nx_manager_pump(&control);
    NX_CHECK(a->instance.generation_counter == 1);
    NX_CHECK(b->instance.generation_counter == 1);
    NX_CHECK(a->service.current == NX_SERVICE_STARTING ||
             a->service.current == NX_SERVICE_RUNNING);
    NX_CHECK(b->service.current == NX_SERVICE_STARTING ||
             b->service.current == NX_SERVICE_RUNNING);
    NX_CHECK(a->reconnect_after[0] == '\0' && b->reconnect_after[0] == '\0');
    NX_CHECK(a->reconnect_generation == 0 && b->reconnect_generation == 0);
}

static void test_explicit_stop_cancels_dependent_reconnect_gate(void)
{
    nx_manager_control control;
    nx_manager_control_init(&control);
    add_unit(&control, "origin");
    add_unit(&control, "dependent");
    nx_unit *origin = unit_of(&control, "origin");
    nx_unit *dependent = unit_of(&control, "dependent");
    require_unit(dependent, "origin");

    origin->service.current = NX_SERVICE_RUNNING;
    origin->service.desired = NX_DESIRED_RUNNING;
    dependent->service.current = NX_SERVICE_STOPPED;
    dependent->service.desired = NX_DESIRED_RUNNING;
    dependent->start_intent = true;
    dependent->restart_intent = true;
    (void)snprintf(dependent->reconnect_after, sizeof dependent->reconnect_after,
                   "%s", "origin");
    dependent->reconnect_generation = 9;

    NX_CHECK(nx_manager_stop_unit(&control, dependent) == NX_STATUS_OK);
    NX_CHECK(dependent->service.desired == NX_DESIRED_STOPPED);
    NX_CHECK(!dependent->start_intent);
    NX_CHECK(!dependent->restart_intent);
    NX_CHECK(dependent->reconnect_after[0] == '\0');
    NX_CHECK(dependent->reconnect_generation == 0);
}

static void test_failed_required_dependency_fails_waiting_dependent(void)
{
    nx_manager_control control;
    nx_manager_control_init(&control);
    add_unit(&control, "broken");
    add_unit(&control, "waiting");
    nx_unit *broken = unit_of(&control, "broken");
    nx_unit *waiting = unit_of(&control, "waiting");
    require_unit(waiting, "broken");

    broken->service.current = NX_SERVICE_FAILED;
    broken->service.failure_stage = NX_FAILURE_START;
    waiting->service.current = NX_SERVICE_STOPPED;
    waiting->service.desired = NX_DESIRED_RUNNING;
    waiting->start_intent = true;

    nx_manager_pump(&control);
    NX_CHECK(waiting->service.current == NX_SERVICE_FAILED);
    NX_CHECK(waiting->service.failure_stage == NX_FAILURE_DEPENDENCY);
    NX_CHECK(!waiting->start_intent);
    NX_CHECK(waiting->service.desired == NX_DESIRED_RUNNING);
}

static void test_start_during_starting_does_not_replace_generation(void)
{
    nx_manager_control control;
    nx_manager_control_init(&control);
    add_unit(&control, "starting");
    nx_unit *unit = unit_of(&control, "starting");

    unit->service.current = NX_SERVICE_STARTING;
    unit->service.desired = NX_DESIRED_RUNNING;
    unit->instance.generation_counter = 23;
    NX_CHECK(nx_manager_start_unit(&control, unit) == NX_STATUS_OK);
    NX_CHECK(unit->service.current == NX_SERVICE_STARTING);
    NX_CHECK(unit->instance.generation_counter == 23);
    NX_CHECK(!unit->start_intent);
}

static void test_stop_start_restart_stop_final_request_is_stop(void)
{
    nx_manager_control control;
    nx_manager_control_init(&control);
    add_unit(&control, "sequence");
    nx_unit *unit = unit_of(&control, "sequence");

    unit->service.current = NX_SERVICE_STOPPING;
    unit->service.desired = NX_DESIRED_STOPPED;
    NX_CHECK(nx_manager_start_unit(&control, unit) == NX_STATUS_OK);
    NX_CHECK(nx_manager_restart_unit(&control, unit) == NX_STATUS_OK);
    NX_CHECK(unit->service.desired == NX_DESIRED_RUNNING);
    NX_CHECK(nx_manager_stop_unit(&control, unit) == NX_STATUS_OK);
    NX_CHECK(unit->service.desired == NX_DESIRED_STOPPED);
    NX_CHECK(!unit->start_intent);
    NX_CHECK(!unit->restart_intent);
    NX_CHECK(!unit->service.restart_after_stop);
    NX_CHECK(unit->service.current != NX_SERVICE_RUNNING);
}


static void test_failed_reconnect_dependency_does_not_leave_intent_stuck(void)
{
    nx_manager_control control;
    nx_manager_control_init(&control);
    add_unit(&control, "origin");
    add_unit(&control, "dependent");
    nx_unit *origin = unit_of(&control, "origin");
    nx_unit *dependent = unit_of(&control, "dependent");
    require_unit(dependent, "origin");

    origin->service.current = NX_SERVICE_FAILED;
    origin->service.failure_stage = NX_FAILURE_RUNTIME;
    dependent->service.current = NX_SERVICE_STOPPED;
    dependent->service.desired = NX_DESIRED_RUNNING;
    dependent->start_intent = true;
    (void)snprintf(dependent->reconnect_after, sizeof dependent->reconnect_after,
                   "%s", "origin");
    dependent->reconnect_generation = 8;

    nx_manager_pump(&control);
    NX_CHECK(dependent->service.current == NX_SERVICE_FAILED);
    NX_CHECK(dependent->service.failure_stage == NX_FAILURE_DEPENDENCY);
    NX_CHECK(!dependent->start_intent);
}

static void test_explicit_dependency_stop_cancels_queued_reconnect(void)
{
    nx_manager_control control;
    nx_manager_control_init(&control);
    add_unit(&control, "origin");
    add_unit(&control, "dependent");
    nx_unit *origin = unit_of(&control, "origin");
    nx_unit *dependent = unit_of(&control, "dependent");
    require_unit(dependent, "origin");

    origin->service.current = NX_SERVICE_RUNNING;
    origin->service.desired = NX_DESIRED_RUNNING;
    origin->instance.generation_counter = 8;
    dependent->service.current = NX_SERVICE_STOPPED;
    dependent->service.desired = NX_DESIRED_RUNNING;
    dependent->start_intent = true;
    dependent->restart_intent = true;
    (void)snprintf(dependent->reconnect_after, sizeof dependent->reconnect_after,
                   "%s", "origin");
    dependent->reconnect_generation = 9;

    NX_CHECK(nx_manager_stop_unit(&control, origin) == NX_STATUS_OK);
    NX_CHECK(dependent->service.desired == NX_DESIRED_STOPPED);
    NX_CHECK(!dependent->start_intent);
    NX_CHECK(!dependent->restart_intent);
    NX_CHECK(dependent->reconnect_after[0] == '\0');
    NX_CHECK(dependent->reconnect_generation == 0);
}

int main(void)
{
    test_restart_during_stopping_records_desired();
    test_explicit_stop_cancels_queued_restart();
    test_start_during_stopping_records_desired();
    test_stop_running_records_desired_immediately();
    test_stop_begin_accepts_recorded_request();
    test_duplicate_start_keeps_generation();
    test_failed_start_waits_for_cleanup();
    test_stop_cancels_clean_exit_autorestart();
    test_stop_start_stop_sequence_is_last_request_wins();
    test_repeated_stop_while_stopping_is_idempotent();
    test_start_request_does_not_duplicate_running_generation();
    test_restart_then_explicit_stop_cancels_reconnect_intent();
    test_reconnect_gate_rejects_old_dependency_generation();
    test_multiple_dependents_wait_for_same_new_generation();
    test_explicit_stop_cancels_dependent_reconnect_gate();
    test_failed_required_dependency_fails_waiting_dependent();
    test_start_during_starting_does_not_replace_generation();
    test_stop_start_restart_stop_final_request_is_stop();
    test_failed_reconnect_dependency_does_not_leave_intent_stuck();
    test_explicit_dependency_stop_cancels_queued_reconnect();
    return nx_test_result();
}
