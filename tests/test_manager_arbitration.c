#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <signal.h>
#include <unistd.h>

#include <nx/instance.h>
#include <nx/control.h>
#include <nx/runtime.h>

#include "manager_arbitration_support.h"
#include "support/fake_runtime.h"

static void ma_attach_unreaped_process(nx_unit *unit)
{
    nx_fake_runtime_reset();
    nx_fake_runtime_hold_reap_after_signal(true);
    const char *const argv[] = {"fake-service", nullptr};
    const nx_spawn_config config = {.argv = argv, .new_process_group = true};
    nx_process_handle handle;
    int32_t child_errno = 0;
    NX_CHECK(nx_runtime_spawn(&config, 1, &handle, &child_errno) == NX_STATUS_OK);
    unit->instance.process = handle;
    unit->instance.has_process = true;
    unit->instance.pgid = handle.pid;
}

static void test_restart_during_stopping_records_desired(void)
{
    nx_manager_control control;
    nx_manager_control_init(&control);
    ma_add_unit(&control, "linger");
    nx_unit *unit = ma_unit_of(&control, "linger");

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

static void test_late_restart_while_stopping_does_not_resurrect_dependents(void)
{
    nx_manager_control control;
    nx_manager_control_init(&control);
    ma_add_unit(&control, "origin");
    ma_add_unit(&control, "dependent");
    nx_unit *origin = ma_unit_of(&control, "origin");
    nx_unit *dependent = ma_unit_of(&control, "dependent");
    ma_require_unit(dependent, "origin");

    origin->service.current = NX_SERVICE_STOPPING;
    origin->service.desired = NX_DESIRED_STOPPED;
    origin->instance.generation_counter = 4;
    /* The previous explicit STOP already brought the dependent down. */
    dependent->service.current = NX_SERVICE_STOPPED;
    dependent->service.desired = NX_DESIRED_STOPPED;

    NX_CHECK(nx_manager_restart_unit(&control, origin) == NX_STATUS_OK);
    NX_CHECK(origin->service.desired == NX_DESIRED_RUNNING);
    NX_CHECK(origin->restart_intent);
    NX_CHECK(!origin->start_intent);
    NX_CHECK(dependent->service.current == NX_SERVICE_STOPPED);
    NX_CHECK(dependent->service.desired == NX_DESIRED_STOPPED);
    NX_CHECK(!dependent->start_intent);
    NX_CHECK(!dependent->restart_intent);
    NX_CHECK(dependent->reconnect_after[0] == '\0');
}

static void test_explicit_stop_cancels_queued_restart(void)
{
    nx_manager_control control;
    nx_manager_control_init(&control);
    ma_add_unit(&control, "linger");
    nx_unit *unit = ma_unit_of(&control, "linger");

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
    ma_add_unit(&control, "slow");
    nx_unit *unit = ma_unit_of(&control, "slow");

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
    ma_add_unit(&control, "app");
    nx_unit *unit = ma_unit_of(&control, "app");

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
    ma_add_unit(&control, "app");
    nx_unit *unit = ma_unit_of(&control, "app");

    unit->service.current = NX_SERVICE_RUNNING;
    unit->service.desired = NX_DESIRED_RUNNING;
    unit->instance.generation_counter = 7;
    NX_CHECK(nx_manager_start_unit(&control, unit) == NX_STATUS_OK);
    NX_CHECK(unit->service.current == NX_SERVICE_RUNNING);
    NX_CHECK(unit->instance.generation_counter == 7);
}

static void test_failed_start_queues_until_cleanup(void)
{
    nx_manager_control control;
    nx_manager_control_init(&control);
    ma_add_unit(&control, "fail");
    nx_unit *unit = ma_unit_of(&control, "fail");

    unit->service.current = NX_SERVICE_FAILED;
    unit->service.desired = NX_DESIRED_RUNNING;
    unit->service.failure_stage = NX_FAILURE_START;
    unit->service.failure_code = 7;
    unit->service.cleanup_pending = true;
    ma_attach_unreaped_process(unit);

    NX_CHECK(nx_manager_start_unit(&control, unit) == NX_STATUS_OK);
    NX_CHECK(unit->service.current == NX_SERVICE_FAILED);
    NX_CHECK(unit->service.desired == NX_DESIRED_RUNNING);
    NX_CHECK(unit->service.start_after_cleanup);
    NX_CHECK(unit->start_intent);

    /* STOP cancels the queued start, and still preserves the cleanup debt. */
    NX_CHECK(nx_manager_stop_unit(&control, unit) == NX_STATUS_OK);
    NX_CHECK(unit->service.current == NX_SERVICE_FAILED);
    NX_CHECK(unit->service.desired == NX_DESIRED_STOPPED);
    NX_CHECK(!unit->service.start_after_cleanup);
    NX_CHECK(!unit->start_intent);
}

static void test_failed_start_runs_after_cleanup_completes(void)
{
    nx_manager_control control;
    nx_manager_control_init(&control);
    ma_add_unit(&control, "recover");
    nx_unit *unit = ma_unit_of(&control, "recover");

    nx_fake_runtime_reset();
    unit->service.current = NX_SERVICE_FAILED;
    unit->service.desired = NX_DESIRED_RUNNING;
    unit->service.failure_stage = NX_FAILURE_START;
    unit->service.failure_code = 9;
    unit->service.cleanup_pending = true;
    unit->definition.restart_policy = NX_RESTART_NONE;

    NX_CHECK(nx_manager_start_unit(&control, unit) == NX_STATUS_OK);
    NX_CHECK(unit->service.start_after_cleanup);
    const uint64_t generation = unit->instance.generation_counter;

    nx_manager_tick(&control);
    NX_CHECK(!unit->service.start_after_cleanup);
    NX_CHECK(unit->instance.generation_counter == generation + 1);
    NX_CHECK(unit->instance.operation.kind == NX_OP_KIND_START);
    NX_CHECK(unit->service.current == NX_SERVICE_STARTING ||
             unit->service.current == NX_SERVICE_RUNNING);
}

static void test_stop_cancels_clean_exit_autorestart(void)
{
    nx_manager_control control;
    nx_manager_control_init(&control);
    ma_add_unit(&control, "flap");
    nx_unit *unit = ma_unit_of(&control, "flap");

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
    ma_add_unit(&control, "sequence");
    nx_unit *unit = ma_unit_of(&control, "sequence");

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
    ma_add_unit(&control, "repeat");
    nx_unit *unit = ma_unit_of(&control, "repeat");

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
    ma_add_unit(&control, "already-running");
    nx_unit *unit = ma_unit_of(&control, "already-running");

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
    ma_add_unit(&control, "restart-stop");
    nx_unit *unit = ma_unit_of(&control, "restart-stop");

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




static void test_operation_queue_drains_on_pump(void)
{
    nx_manager_control control;
    nx_manager_control_init(&control);
    ma_add_unit(&control, "queued-stop");
    nx_unit *unit = ma_unit_of(&control, "queued-stop");

    NX_CHECK(nx_manager_operation_offer(&control, unit, NX_OPERATION_COMMAND_STOP) ==
             NX_STATUS_OK);
    NX_CHECK(nx_operation_queue_pending(&control.operations) == 1);
    nx_manager_pump(&control);
    NX_CHECK(nx_operation_queue_pending(&control.operations) == 0);
    NX_CHECK(unit->service.current == NX_SERVICE_STOPPED);
    NX_CHECK(unit->service.desired == NX_DESIRED_STOPPED);
}

static void test_timer_activation_stays_behind_deadline(void)
{
    nx_manager_control control;
    nx_manager_control_init(&control);
    ma_add_unit(&control, "timer-unit");
    nx_unit *unit = ma_unit_of(&control, "timer-unit");

    /* Deadline far in the future: admission succeeds, execution must not. */
    NX_CHECK(nx_manager_activate(&control, unit, NX_ACTIVATION_TIMER, 1, UINT64_MAX) ==
             NX_STATUS_OK);
    NX_CHECK(nx_activation_contains(&control.activations, unit->definition.name, NX_ACTIVATION_TIMER));
    NX_CHECK(!nx_activation_contains(&control.activations, unit->definition.name, NX_ACTIVATION_MANUAL));
    NX_CHECK(unit->service.current == NX_SERVICE_STOPPED);
    nx_manager_activation_drain(&control);
    NX_CHECK(unit->service.current == NX_SERVICE_STOPPED);
    NX_CHECK(nx_activation_contains(&control.activations, unit->definition.name, NX_ACTIVATION_TIMER));
}

static void test_control_init_clears_all_metadata(void)
{
    nx_manager_control control;
    memset(&control, 0xA5, sizeof control);
    nx_manager_control_init(&control);

    NX_CHECK(control.registry.count == 0);
    NX_CHECK(control.unit_source[0] == '\0');
    NX_CHECK(!control.unit_source_is_dir);
    NX_CHECK(control.shutdown_unresolved == 0);
    NX_CHECK(nx_activation_pending(&control.activations) == 0);
    NX_CHECK(nx_activation_scheduler_valid(&control.activations));
    NX_CHECK(nx_operation_queue_pending(&control.operations) == 0);

    char summary[128] = {0};
    char error[128] = {0};
    NX_CHECK(nx_manager_daemon_reload(&control, summary, sizeof summary,
                                      error, sizeof error) == NX_ERR_UNSUPPORTED);
    NX_CHECK(strstr(error, "no unit source configured") != nullptr);
}

static void test_target_starts_without_process(void)
{
    nx_manager_control control;
    nx_manager_control_init(&control);
    ma_add_unit(&control, "group");
    nx_unit *target = ma_unit_of(&control, "group");
    target->definition.is_target = true;
    target->definition.type = NX_SVC_TYPE_TARGET;
    target->definition.remain_after_exit = true;

    NX_CHECK(nx_manager_start_unit(&control, target) == NX_STATUS_OK);
    nx_manager_pump(&control);
    NX_CHECK(target->service.current == NX_SERVICE_RUNNING);
    NX_CHECK(!target->instance.has_process);

    NX_CHECK(nx_manager_stop_unit(&control, target) == NX_STATUS_OK);
    nx_manager_pump(&control);
    NX_CHECK(target->service.current != NX_SERVICE_RUNNING);
}

static void test_binds_to_runtime_failure_stops_dependent(void)
{
    nx_manager_control control;
    nx_manager_control_init(&control);
    ma_add_unit(&control, "storage");
    ma_add_unit(&control, "worker");
    nx_unit *storage = ma_unit_of(&control, "storage");
    nx_unit *worker = ma_unit_of(&control, "worker");
    worker->definition.binds_to_count = 1;
    (void)snprintf(worker->definition.binds_to[0],
                   sizeof worker->definition.binds_to[0], "storage");
    worker->service.current = NX_SERVICE_RUNNING;
    worker->service.desired = NX_DESIRED_RUNNING;
    storage->service.current = NX_SERVICE_FAILED;
    storage->service.desired = NX_DESIRED_RUNNING;

    nx_manager_pump(&control);
    NX_CHECK(worker->stop_intent || worker->service.current == NX_SERVICE_STOPPING ||
             worker->service.current == NX_SERVICE_STOPPED);
}

static void test_target_stop_covers_wants_members(void)
{
    nx_manager_control control;
    nx_manager_control_init(&control);
    ma_add_unit(&control, "group");
    ma_add_unit(&control, "member");
    nx_unit *target = ma_unit_of(&control, "group");
    nx_unit *member = ma_unit_of(&control, "member");
    target->definition.is_target = true;
    target->definition.type = NX_SVC_TYPE_TARGET;
    target->definition.remain_after_exit = true;
    target->definition.wants_count = 1;
    (void)snprintf(target->definition.wants[0], sizeof target->definition.wants[0], "member");
    target->service.current = NX_SERVICE_RUNNING;
    target->service.desired = NX_DESIRED_RUNNING;
    member->service.current = NX_SERVICE_RUNNING;
    member->service.desired = NX_DESIRED_RUNNING;

    NX_CHECK(nx_manager_stop_unit(&control, target) == NX_STATUS_OK);
    nx_manager_pump(&control);
    NX_CHECK(target->service.current != NX_SERVICE_RUNNING);
    NX_CHECK(member->stop_intent || member->service.current != NX_SERVICE_RUNNING);
}

int main(void)
{
    NX_CHECK(nx_manager_self_check());
    test_control_init_clears_all_metadata();
    test_target_starts_without_process();
    test_target_stop_covers_wants_members();
    test_binds_to_runtime_failure_stops_dependent();
    test_timer_activation_stays_behind_deadline();
    test_operation_queue_drains_on_pump();
    test_restart_during_stopping_records_desired();
    test_explicit_stop_cancels_queued_restart();
    test_late_restart_while_stopping_does_not_resurrect_dependents();
    test_start_during_stopping_records_desired();
    test_stop_running_records_desired_immediately();
    test_stop_begin_accepts_recorded_request();
    test_duplicate_start_keeps_generation();
    test_failed_start_queues_until_cleanup();
    test_failed_start_runs_after_cleanup_completes();
    test_stop_cancels_clean_exit_autorestart();
    test_stop_start_stop_sequence_is_last_request_wins();
    test_repeated_stop_while_stopping_is_idempotent();
    test_start_request_does_not_duplicate_running_generation();
    test_restart_then_explicit_stop_cancels_reconnect_intent();
    return nx_test_result();
}
