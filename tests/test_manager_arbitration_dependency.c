#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <signal.h>
#include <unistd.h>

#include <nx/instance.h>
#include <nx/control.h>

#include "manager_arbitration_support.h"

static void test_reconnect_gate_rejects_old_dependency_generation(void)
{
    nx_manager_control control;
    nx_manager_control_init(&control);
    ma_add_unit(&control, "origin");
    ma_add_unit(&control, "dependent");
    nx_unit *origin = ma_unit_of(&control, "origin");
    nx_unit *dependent = ma_unit_of(&control, "dependent");
    ma_require_unit(dependent, "origin");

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
    NX_CHECK(dependent->instance.generation_counter == 1);
    NX_CHECK(!dependent->start_intent);
    NX_CHECK(dependent->reconnect_after[0] == '\0');
    NX_CHECK(dependent->reconnect_generation == 0);
}

static void test_multiple_dependents_wait_for_same_new_generation(void)
{
    nx_manager_control control;
    nx_manager_control_init(&control);
    ma_add_unit(&control, "origin");
    ma_add_unit(&control, "dependent-a");
    ma_add_unit(&control, "dependent-b");
    nx_unit *origin = ma_unit_of(&control, "origin");
    nx_unit *a = ma_unit_of(&control, "dependent-a");
    nx_unit *b = ma_unit_of(&control, "dependent-b");
    ma_require_unit(a, "origin");
    ma_require_unit(b, "origin");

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
    NX_CHECK(a->reconnect_after[0] == '\0' && b->reconnect_after[0] == '\0');
    NX_CHECK(a->reconnect_generation == 0 && b->reconnect_generation == 0);
}

static void test_explicit_stop_cancels_dependent_reconnect_gate(void)
{
    nx_manager_control control;
    nx_manager_control_init(&control);
    ma_add_unit(&control, "origin");
    ma_add_unit(&control, "dependent");
    nx_unit *origin = ma_unit_of(&control, "origin");
    nx_unit *dependent = ma_unit_of(&control, "dependent");
    ma_require_unit(dependent, "origin");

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
    ma_add_unit(&control, "broken");
    ma_add_unit(&control, "waiting");
    nx_unit *broken = ma_unit_of(&control, "broken");
    nx_unit *waiting = ma_unit_of(&control, "waiting");
    ma_require_unit(waiting, "broken");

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
    ma_add_unit(&control, "starting");
    nx_unit *unit = ma_unit_of(&control, "starting");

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
    ma_add_unit(&control, "sequence");
    nx_unit *unit = ma_unit_of(&control, "sequence");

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
    ma_add_unit(&control, "origin");
    ma_add_unit(&control, "dependent");
    nx_unit *origin = ma_unit_of(&control, "origin");
    nx_unit *dependent = ma_unit_of(&control, "dependent");
    ma_require_unit(dependent, "origin");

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
    ma_add_unit(&control, "origin");
    ma_add_unit(&control, "dependent");
    nx_unit *origin = ma_unit_of(&control, "origin");
    nx_unit *dependent = ma_unit_of(&control, "dependent");
    ma_require_unit(dependent, "origin");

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



/* A failed required dependency must not be hidden by an earlier dependency
 * that is merely still starting. The full Requires set must be inspected
 * before deciding that the dependent is only waiting. */
static void test_later_failed_required_dependency_is_not_masked_by_starting_dependency(void)
{
    nx_manager_control control;
    nx_manager_control_init(&control);
    ma_add_unit(&control, "slow");
    ma_add_unit(&control, "broken");
    ma_add_unit(&control, "waiting");
    nx_unit *slow = ma_unit_of(&control, "slow");
    nx_unit *broken = ma_unit_of(&control, "broken");
    nx_unit *waiting = ma_unit_of(&control, "waiting");
    ma_require_units(waiting, "slow", "broken");

    slow->service.current = NX_SERVICE_STARTING;
    slow->service.desired = NX_DESIRED_RUNNING;
    broken->service.current = NX_SERVICE_FAILED;
    broken->service.failure_stage = NX_FAILURE_START;
    waiting->service.current = NX_SERVICE_STOPPED;
    waiting->service.desired = NX_DESIRED_RUNNING;
    waiting->start_intent = true;

    nx_manager_pump(&control);
    NX_CHECK(waiting->service.current == NX_SERVICE_FAILED);
    NX_CHECK(waiting->service.failure_stage == NX_FAILURE_DEPENDENCY);
    NX_CHECK(!waiting->start_intent);
    NX_CHECK(waiting->reconnect_after[0] == '\0');
    NX_CHECK(waiting->reconnect_generation == 0);
}

/* Registry order is deliberately the reverse of dependency order. Failure
 * propagation must converge over subsequent pumps rather than depend on the
 * order in which units happen to be stored. */
static void test_transitive_dependency_failure_converges_across_pumps(void)
{
    nx_manager_control control;
    nx_manager_control_init(&control);
    ma_add_unit(&control, "top");
    ma_add_unit(&control, "middle");
    ma_add_unit(&control, "root");
    nx_unit *top = ma_unit_of(&control, "top");
    nx_unit *middle = ma_unit_of(&control, "middle");
    nx_unit *root = ma_unit_of(&control, "root");
    ma_require_unit(top, "middle");
    ma_require_unit(middle, "root");

    root->service.current = NX_SERVICE_FAILED;
    root->service.failure_stage = NX_FAILURE_RUNTIME;
    middle->service.current = NX_SERVICE_STOPPED;
    middle->service.desired = NX_DESIRED_RUNNING;
    middle->start_intent = true;
    top->service.current = NX_SERVICE_STOPPED;
    top->service.desired = NX_DESIRED_RUNNING;
    top->start_intent = true;

    nx_manager_pump(&control);
    NX_CHECK(middle->service.current == NX_SERVICE_FAILED);
    NX_CHECK(middle->service.failure_stage == NX_FAILURE_DEPENDENCY);
    NX_CHECK(top->service.current == NX_SERVICE_STOPPED);
    NX_CHECK(top->start_intent);

    nx_manager_pump(&control);
    NX_CHECK(top->service.current == NX_SERVICE_FAILED);
    NX_CHECK(top->service.failure_stage == NX_FAILURE_DEPENDENCY);
    NX_CHECK(!top->start_intent);
}

/* A reconnect generation is a lower bound: if the dependency has already
 * advanced beyond the requested generation, the waiter must not remain
 * parked forever. */
static void test_reconnect_gate_accepts_a_later_generation(void)
{
    nx_manager_control control;
    nx_manager_control_init(&control);
    ma_add_unit(&control, "origin");
    ma_add_unit(&control, "dependent");
    nx_unit *origin = ma_unit_of(&control, "origin");
    nx_unit *dependent = ma_unit_of(&control, "dependent");
    ma_require_unit(dependent, "origin");

    origin->service.current = NX_SERVICE_RUNNING;
    origin->service.desired = NX_DESIRED_RUNNING;
    origin->instance.generation_counter = 15;
    dependent->service.current = NX_SERVICE_STOPPED;
    dependent->service.desired = NX_DESIRED_RUNNING;
    dependent->start_intent = true;
    (void)snprintf(dependent->reconnect_after, sizeof dependent->reconnect_after,
                   "%s", "origin");
    dependent->reconnect_generation = 14;

    nx_manager_pump(&control);
    NX_CHECK(dependent->instance.generation_counter == 1);
    NX_CHECK(!dependent->start_intent);
    NX_CHECK(dependent->reconnect_after[0] == '\0');
    NX_CHECK(dependent->reconnect_generation == 0);
}

/* A missing reconnect origin is equivalent to a dependency that can no
 * longer satisfy the gate; it must fail closed and clear all parked state. */
static void test_missing_reconnect_origin_fails_and_clears_gate(void)
{
    nx_manager_control control;
    nx_manager_control_init(&control);
    ma_add_unit(&control, "dependent");
    nx_unit *dependent = ma_unit_of(&control, "dependent");
    ma_require_unit(dependent, "removed-origin");

    dependent->service.current = NX_SERVICE_STOPPED;
    dependent->service.desired = NX_DESIRED_RUNNING;
    dependent->start_intent = true;
    (void)snprintf(dependent->reconnect_after, sizeof dependent->reconnect_after,
                   "%s", "removed-origin");
    dependent->reconnect_generation = 4;

    nx_manager_pump(&control);
    NX_CHECK(dependent->service.current == NX_SERVICE_FAILED);
    NX_CHECK(dependent->service.failure_stage == NX_FAILURE_DEPENDENCY);
    NX_CHECK(!dependent->start_intent);
    NX_CHECK(dependent->reconnect_after[0] == '\0');
    NX_CHECK(dependent->reconnect_generation == 0);
}

/* Stopping one waiter must not disturb another waiter of the same dependency. */
static void test_stopping_one_parked_dependent_preserves_sibling_gate(void)
{
    nx_manager_control control;
    nx_manager_control_init(&control);
    ma_add_unit(&control, "origin");
    ma_add_unit(&control, "dependent-a");
    ma_add_unit(&control, "dependent-b");
    nx_unit *origin = ma_unit_of(&control, "origin");
    nx_unit *a = ma_unit_of(&control, "dependent-a");
    nx_unit *b = ma_unit_of(&control, "dependent-b");
    ma_require_unit(a, "origin");
    ma_require_unit(b, "origin");

    origin->service.current = NX_SERVICE_RUNNING;
    origin->service.desired = NX_DESIRED_RUNNING;
    nx_unit *waiters[] = {a, b};
    for (unsigned i = 0; i < 2; ++i) {
        nx_unit *waiter = waiters[i];
        waiter->service.current = NX_SERVICE_STOPPED;
        waiter->service.desired = NX_DESIRED_RUNNING;
        waiter->start_intent = true;
        (void)snprintf(waiter->reconnect_after, sizeof waiter->reconnect_after,
                       "%s", "origin");
        waiter->reconnect_generation = 7;
    }

    NX_CHECK(nx_manager_stop_unit(&control, a) == NX_STATUS_OK);
    NX_CHECK(a->service.desired == NX_DESIRED_STOPPED);
    NX_CHECK(!a->start_intent);
    NX_CHECK(a->reconnect_after[0] == '\0');
    NX_CHECK(b->service.desired == NX_DESIRED_RUNNING);
    NX_CHECK(b->start_intent);
    NX_CHECK(strcmp(b->reconnect_after, "origin") == 0);
    NX_CHECK(b->reconnect_generation == 7);
}

/* Restarting a dependency in a three-level Requires chain must establish
 * generation gates at every edge, not just at the root. */
static void test_three_level_restart_builds_edge_local_generation_gates(void)
{
    nx_manager_control control;
    nx_manager_control_init(&control);
    ma_add_unit(&control, "root");
    ma_add_unit(&control, "middle");
    ma_add_unit(&control, "top");
    nx_unit *root = ma_unit_of(&control, "root");
    nx_unit *middle = ma_unit_of(&control, "middle");
    nx_unit *top = ma_unit_of(&control, "top");
    ma_require_unit(middle, "root");
    ma_require_unit(top, "middle");

    nx_unit *chain[] = {root, middle, top};
    const uint64_t generations[] = {10, 20, 30};
    for (unsigned i = 0; i < 3; ++i) {
        chain[i]->service.current = NX_SERVICE_RUNNING;
        chain[i]->service.desired = NX_DESIRED_RUNNING;
        chain[i]->instance.generation_counter = generations[i];
    }

    NX_CHECK(nx_manager_restart_unit(&control, root) == NX_STATUS_OK);
    NX_CHECK(strcmp(middle->reconnect_after, "root") == 0);
    NX_CHECK(middle->reconnect_generation == 11);
    NX_CHECK(strcmp(top->reconnect_after, "middle") == 0);
    NX_CHECK(top->reconnect_generation == 21);
    /* Both stops complete synchronously (no processes), so the queued restart
     * is converted to start_intent; the generation gate must survive that. */
    NX_CHECK(middle->start_intent);
    NX_CHECK(!middle->restart_intent);
    NX_CHECK(top->start_intent);
    NX_CHECK(!top->restart_intent);
}

/* Repeated manager pumps must not advance a waiter while its origin is below
 * the required generation, nor mutate the parked generation marker. */
static void test_repeated_pump_is_idempotent_while_generation_gate_is_closed(void)
{
    nx_manager_control control;
    nx_manager_control_init(&control);
    ma_add_unit(&control, "origin");
    ma_add_unit(&control, "dependent");
    nx_unit *origin = ma_unit_of(&control, "origin");
    nx_unit *dependent = ma_unit_of(&control, "dependent");
    ma_require_unit(dependent, "origin");

    origin->service.current = NX_SERVICE_RUNNING;
    origin->service.desired = NX_DESIRED_RUNNING;
    origin->instance.generation_counter = 31;
    dependent->service.current = NX_SERVICE_STOPPED;
    dependent->service.desired = NX_DESIRED_RUNNING;
    dependent->start_intent = true;
    (void)snprintf(dependent->reconnect_after, sizeof dependent->reconnect_after,
                   "%s", "origin");
    dependent->reconnect_generation = 32;

    for (unsigned i = 0; i < 5; ++i) {
        nx_manager_pump(&control);
        NX_CHECK(dependent->service.current == NX_SERVICE_STOPPED);
        NX_CHECK(dependent->start_intent);
        NX_CHECK(strcmp(dependent->reconnect_after, "origin") == 0);
        NX_CHECK(dependent->reconnect_generation == 32);
        NX_CHECK(dependent->instance.generation_counter == 0);
    }
}

/* A known failed dependency must remain observable even when another
 * dependency is still pending; pumping again must not rewrite the failure. */
static void test_dependency_failure_result_is_stable_across_pumps(void)
{
    nx_manager_control control;
    nx_manager_control_init(&control);
    ma_add_unit(&control, "broken");
    ma_add_unit(&control, "dependent");
    nx_unit *broken = ma_unit_of(&control, "broken");
    nx_unit *dependent = ma_unit_of(&control, "dependent");
    ma_require_unit(dependent, "broken");

    broken->service.current = NX_SERVICE_FAILED;
    broken->service.failure_stage = NX_FAILURE_RUNTIME;
    dependent->service.current = NX_SERVICE_STOPPED;
    dependent->service.desired = NX_DESIRED_RUNNING;
    dependent->start_intent = true;

    nx_manager_pump(&control);
    const uint64_t generation = dependent->instance.generation_counter;
    NX_CHECK(dependent->service.current == NX_SERVICE_FAILED);
    NX_CHECK(dependent->service.failure_stage == NX_FAILURE_DEPENDENCY);
    NX_CHECK(!dependent->start_intent);

    for (unsigned i = 0; i < 5; ++i) {
        nx_manager_pump(&control);
        NX_CHECK(dependent->service.current == NX_SERVICE_FAILED);
        NX_CHECK(dependent->service.failure_stage == NX_FAILURE_DEPENDENCY);
        NX_CHECK(!dependent->start_intent);
        NX_CHECK(dependent->instance.generation_counter == generation);
    }
}

static void test_dependency_restart_at_generation_exhaustion_fails_closed(void)
{
    nx_manager_control control;
    nx_manager_control_init(&control);
    ma_add_unit(&control, "origin");
    ma_add_unit(&control, "dependent");
    nx_unit *origin = ma_unit_of(&control, "origin");
    nx_unit *dependent = ma_unit_of(&control, "dependent");
    ma_require_unit(dependent, "origin");

    origin->service.current = NX_SERVICE_RUNNING;
    origin->service.desired = NX_DESIRED_RUNNING;
    origin->instance.generation_counter = UINT64_MAX;
    dependent->service.current = NX_SERVICE_RUNNING;
    dependent->service.desired = NX_DESIRED_RUNNING;
    dependent->instance.generation_counter = 17;

    const nx_status status = nx_manager_restart_unit(&control, origin);
    NX_CHECK(status == NX_ERR_ILLEGAL_TRANSITION);

    /* Exhaustion must be detected before the dependency or any dependent is
     * taken down. In particular, no wrapped reconnect_generation=0 may make
     * the dependent reconnect to the old dependency incarnation. */
    NX_CHECK(origin->service.current == NX_SERVICE_RUNNING);
    NX_CHECK(origin->service.desired == NX_DESIRED_RUNNING);
    NX_CHECK(origin->instance.generation_counter == UINT64_MAX);
    NX_CHECK(origin->instance.operation.kind == NX_OP_KIND_NONE);
    NX_CHECK(!origin->restart_intent);
    NX_CHECK(!origin->stop_intent);
    NX_CHECK(!origin->start_intent);

    NX_CHECK(dependent->service.current == NX_SERVICE_RUNNING);
    NX_CHECK(dependent->service.desired == NX_DESIRED_RUNNING);
    NX_CHECK(dependent->instance.generation_counter == 17);
    NX_CHECK(dependent->instance.operation.kind == NX_OP_KIND_NONE);
    NX_CHECK(!dependent->restart_intent);
    NX_CHECK(!dependent->stop_intent);
    NX_CHECK(!dependent->start_intent);
    NX_CHECK(dependent->reconnect_after[0] == '\0');
    NX_CHECK(dependent->reconnect_generation == 0);
}


int main(void)
{
    test_dependency_restart_at_generation_exhaustion_fails_closed();
    test_reconnect_gate_rejects_old_dependency_generation();
    test_multiple_dependents_wait_for_same_new_generation();
    test_explicit_stop_cancels_dependent_reconnect_gate();
    test_failed_required_dependency_fails_waiting_dependent();
    test_start_during_starting_does_not_replace_generation();
    test_stop_start_restart_stop_final_request_is_stop();
    test_failed_reconnect_dependency_does_not_leave_intent_stuck();
    test_explicit_dependency_stop_cancels_queued_reconnect();
    test_later_failed_required_dependency_is_not_masked_by_starting_dependency();
    test_transitive_dependency_failure_converges_across_pumps();
    test_reconnect_gate_accepts_a_later_generation();
    test_missing_reconnect_origin_fails_and_clears_gate();
    test_stopping_one_parked_dependent_preserves_sibling_gate();
    test_three_level_restart_builds_edge_local_generation_gates();
    test_repeated_pump_is_idempotent_while_generation_gate_is_closed();
    test_dependency_failure_result_is_stable_across_pumps();
    return nx_test_result();
}
