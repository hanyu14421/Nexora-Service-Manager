#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <nx/control.h>
#include <nx/instance.h>

#include "support/fake_runtime.h"

#include "test_util.h"

static void add_unit(nx_manager_control *control, const char *name)
{
    char dir[] = "/tmp/nx-gen-budget-XXXXXX";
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
    if (status != NX_STATUS_OK) {
        (void)fprintf(stderr, "load %s: %s (%s)\n", name,
                      nx_service_status_name(status), error);
    }
    NX_CHECK(status == NX_STATUS_OK);
}

static nx_unit *unit_of(nx_manager_control *control, const char *name)
{
    nx_unit *unit = nx_unit_find(&control->registry, name);
    NX_CHECK(unit != nullptr);
    return unit;
}

/* A restart is a two-operation transaction (STOP then START). With one
 * generation left, accepting it can stop the origin and dependents before
 * the START generation is rejected. The entire closure must remain intact. */
static void test_restart_with_only_one_generation_left_fails_atomically(void)
{
    nx_manager_control control;
    nx_manager_control_init(&control);
    add_unit(&control, "origin");
    add_unit(&control, "dependent");

    nx_unit *origin = unit_of(&control, "origin");
    nx_unit *dependent = unit_of(&control, "dependent");
    (void)snprintf(dependent->definition.requires_names[0],
                   sizeof dependent->definition.requires_names[0], "%s", "origin");
    dependent->definition.requires_count = 1;

    origin->service.current = NX_SERVICE_RUNNING;
    origin->service.desired = NX_DESIRED_RUNNING;
    origin->instance.generation_counter = UINT64_MAX - 1;
    dependent->service.current = NX_SERVICE_RUNNING;
    dependent->service.desired = NX_DESIRED_RUNNING;
    dependent->instance.generation_counter = 17;

    const nx_status status = nx_manager_restart_unit(&control, origin);
    NX_CHECK(status == NX_ERR_ILLEGAL_TRANSITION);

    NX_CHECK(origin->service.current == NX_SERVICE_RUNNING);
    NX_CHECK(origin->service.desired == NX_DESIRED_RUNNING);
    NX_CHECK(origin->instance.generation_counter == UINT64_MAX - 1);
    NX_CHECK(origin->instance.operation.kind == NX_OP_KIND_NONE);
    NX_CHECK(!origin->restart_intent);
    NX_CHECK(!origin->stop_intent);
    NX_CHECK(!origin->start_intent);
    NX_CHECK(!origin->service.restart_after_stop);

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

/* START and STOP each allocate one generation; at exhaustion they must fail
 * before changing desired state or operation. */
static void test_start_at_exhaustion_is_rejected_atomically(void)
{
    nx_manager_control control;
    nx_manager_control_init(&control);
    add_unit(&control, "svc");
    nx_unit *svc = unit_of(&control, "svc");

    svc->service.current = NX_SERVICE_STOPPED;
    svc->service.desired = NX_DESIRED_STOPPED;
    svc->instance.generation_counter = UINT64_MAX;

    NX_CHECK(nx_manager_start_unit(&control, svc) == NX_ERR_ILLEGAL_TRANSITION);
    NX_CHECK(svc->service.current == NX_SERVICE_STOPPED);
    NX_CHECK(svc->service.desired == NX_DESIRED_STOPPED);
    NX_CHECK(svc->instance.generation_counter == UINT64_MAX);
    NX_CHECK(svc->instance.operation.kind == NX_OP_KIND_NONE);
    NX_CHECK(!svc->start_intent);
    NX_CHECK(!svc->stop_intent);
    NX_CHECK(!svc->restart_intent);
}

static void test_stop_at_exhaustion_is_rejected_atomically(void)
{
    nx_manager_control control;
    nx_manager_control_init(&control);
    add_unit(&control, "svc");
    nx_unit *svc = unit_of(&control, "svc");

    svc->service.current = NX_SERVICE_RUNNING;
    svc->service.desired = NX_DESIRED_RUNNING;
    svc->instance.generation_counter = UINT64_MAX;

    NX_CHECK(nx_manager_stop_unit(&control, svc) == NX_ERR_ILLEGAL_TRANSITION);
    NX_CHECK(svc->service.current == NX_SERVICE_RUNNING);
    NX_CHECK(svc->service.desired == NX_DESIRED_RUNNING);
    NX_CHECK(svc->instance.generation_counter == UINT64_MAX);
    NX_CHECK(svc->instance.operation.kind == NX_OP_KIND_NONE);
    NX_CHECK(!svc->start_intent);
    NX_CHECK(!svc->stop_intent);
    NX_CHECK(!svc->restart_intent);
}


static void require_unit(nx_unit *dependent, const char *dependency)
{
    (void)snprintf(dependent->definition.requires_names[0],
                   sizeof dependent->definition.requires_names[0], "%s", dependency);
    dependent->definition.requires_count = 1;
}

static void test_restart_preflights_dependent_two_generation_budget(void)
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
    origin->instance.generation_counter = 20;
    dependent->service.current = NX_SERVICE_RUNNING;
    dependent->service.desired = NX_DESIRED_RUNNING;
    dependent->instance.generation_counter = UINT64_MAX - 1;

    NX_CHECK(nx_manager_restart_unit(&control, origin) == NX_ERR_ILLEGAL_TRANSITION);
    NX_CHECK(origin->service.current == NX_SERVICE_RUNNING);
    NX_CHECK(origin->service.desired == NX_DESIRED_RUNNING);
    NX_CHECK(origin->instance.generation_counter == 20);
    NX_CHECK(origin->instance.operation.kind == NX_OP_KIND_NONE);
    NX_CHECK(!origin->restart_intent && !origin->stop_intent && !origin->start_intent);
    NX_CHECK(dependent->service.current == NX_SERVICE_RUNNING);
    NX_CHECK(dependent->service.desired == NX_DESIRED_RUNNING);
    NX_CHECK(dependent->instance.generation_counter == UINT64_MAX - 1);
    NX_CHECK(dependent->instance.operation.kind == NX_OP_KIND_NONE);
    NX_CHECK(!dependent->restart_intent && !dependent->stop_intent &&
             !dependent->start_intent);
    NX_CHECK(dependent->reconnect_after[0] == '\0');
    NX_CHECK(dependent->reconnect_generation == 0);
}

static void test_stop_preflights_exhausted_dependent_budget(void)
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
    origin->instance.generation_counter = 20;
    dependent->service.current = NX_SERVICE_RUNNING;
    dependent->service.desired = NX_DESIRED_RUNNING;
    dependent->instance.generation_counter = UINT64_MAX;

    NX_CHECK(nx_manager_stop_unit(&control, origin) == NX_ERR_ILLEGAL_TRANSITION);
    NX_CHECK(origin->service.current == NX_SERVICE_RUNNING);
    NX_CHECK(origin->service.desired == NX_DESIRED_RUNNING);
    NX_CHECK(origin->instance.generation_counter == 20);
    NX_CHECK(origin->instance.operation.kind == NX_OP_KIND_NONE);
    NX_CHECK(!origin->stop_intent && !origin->start_intent && !origin->restart_intent);
    NX_CHECK(dependent->service.current == NX_SERVICE_RUNNING);
    NX_CHECK(dependent->service.desired == NX_DESIRED_RUNNING);
    NX_CHECK(dependent->instance.generation_counter == UINT64_MAX);
    NX_CHECK(dependent->instance.operation.kind == NX_OP_KIND_NONE);
    NX_CHECK(!dependent->stop_intent && !dependent->start_intent &&
             !dependent->restart_intent);
}

static void test_start_preflights_exhausted_dependency_budget(void)
{
    nx_manager_control control;
    nx_manager_control_init(&control);
    add_unit(&control, "dependency");
    add_unit(&control, "consumer");
    nx_unit *dependency = unit_of(&control, "dependency");
    nx_unit *consumer = unit_of(&control, "consumer");
    require_unit(consumer, "dependency");
    dependency->service.current = NX_SERVICE_STOPPED;
    dependency->service.desired = NX_DESIRED_STOPPED;
    dependency->instance.generation_counter = UINT64_MAX;
    consumer->service.current = NX_SERVICE_STOPPED;
    consumer->service.desired = NX_DESIRED_STOPPED;

    NX_CHECK(nx_manager_start_unit(&control, consumer) == NX_ERR_ILLEGAL_TRANSITION);
    NX_CHECK(dependency->service.current == NX_SERVICE_STOPPED);
    NX_CHECK(dependency->service.desired == NX_DESIRED_STOPPED);
    NX_CHECK(dependency->instance.generation_counter == UINT64_MAX);
    NX_CHECK(!dependency->start_intent && !dependency->stop_intent &&
             !dependency->restart_intent);
    NX_CHECK(consumer->service.current == NX_SERVICE_STOPPED);
    NX_CHECK(consumer->service.desired == NX_DESIRED_STOPPED);
    NX_CHECK(consumer->instance.generation_counter == 0);
    NX_CHECK(!consumer->start_intent && !consumer->stop_intent &&
             !consumer->restart_intent);
}


static void test_restart_preflights_queued_start_of_stopping_dependent(void)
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
    origin->instance.generation_counter = 20;
    dependent->service.current = NX_SERVICE_STOPPING;
    dependent->service.desired = NX_DESIRED_STOPPED;
    NX_CHECK(nx_service_apply(&dependent->service, NX_EVENT_START_REQUESTED, 0) ==
             NX_STATUS_OK);
    dependent->restart_intent = true;
    dependent->instance.operation.kind = NX_OP_KIND_STOP;
    dependent->instance.operation.phase = NX_PHASE_WAIT_EXIT;
    dependent->instance.operation.generation = UINT64_MAX;
    dependent->instance.generation_counter = UINT64_MAX;

    NX_CHECK(nx_manager_restart_unit(&control, origin) == NX_ERR_ILLEGAL_TRANSITION);
    NX_CHECK(origin->service.current == NX_SERVICE_RUNNING);
    NX_CHECK(origin->service.desired == NX_DESIRED_RUNNING);
    NX_CHECK(origin->instance.generation_counter == 20);
    NX_CHECK(origin->instance.operation.kind == NX_OP_KIND_NONE);
    NX_CHECK(!origin->restart_intent && !origin->stop_intent && !origin->start_intent);
    NX_CHECK(dependent->service.current == NX_SERVICE_STOPPING);
    NX_CHECK(dependent->service.desired == NX_DESIRED_RUNNING);
    NX_CHECK(dependent->service.restart_after_stop);
    NX_CHECK(dependent->instance.generation_counter == UINT64_MAX);
    NX_CHECK(dependent->instance.operation.kind == NX_OP_KIND_STOP);
    NX_CHECK(dependent->instance.operation.phase == NX_PHASE_WAIT_EXIT);
    NX_CHECK(dependent->instance.operation.generation == UINT64_MAX);
    NX_CHECK(dependent->restart_intent);
    NX_CHECK(!dependent->stop_intent && !dependent->start_intent);
}

/* The current scheduler does not reset/restart FAILED dependencies.
 * Accept the consumer request, then converge it through dependency failure;
 * a spent generation on the already-failed dependency is irrelevant. */
static void test_failed_required_dependency_does_not_consume_start_budget(void)
{
    /* The fake runtime keeps a process table across Manager controls. A prior
     * test's spawned child would otherwise leak into this fixture and change
     * the observed state immediately after start. */
    nx_fake_runtime_reset();
    nx_manager_control control;
    nx_manager_control_init(&control);
    add_unit(&control, "dependency");
    add_unit(&control, "consumer");
    nx_unit *dependency = unit_of(&control, "dependency");
    nx_unit *consumer = unit_of(&control, "consumer");
    require_unit(consumer, "dependency");

    dependency->service.current = NX_SERVICE_FAILED;
    dependency->service.desired = NX_DESIRED_STOPPED;
    dependency->service.failure_stage = NX_FAILURE_DEPENDENCY;
    dependency->instance.generation_counter = UINT64_MAX;
    consumer->service.current = NX_SERVICE_STOPPED;
    consumer->service.desired = NX_DESIRED_STOPPED;

    NX_CHECK(nx_manager_start_unit(&control, consumer) == NX_STATUS_OK);
    NX_CHECK(dependency->service.current == NX_SERVICE_FAILED);
    NX_CHECK(dependency->instance.generation_counter == UINT64_MAX);
    NX_CHECK(!dependency->start_intent);
    NX_CHECK(consumer->service.current == NX_SERVICE_FAILED);
    NX_CHECK(consumer->service.failure_stage == NX_FAILURE_DEPENDENCY);
    NX_CHECK(!consumer->start_intent);
    NX_CHECK(consumer->instance.generation_counter == 0);
}

/* Wants are best-effort. An exhausted optional dependency must not reject the
 * consumer's START; the optional start attempt may fail independently. */
static void test_exhausted_optional_dependency_does_not_block_consumer(void)
{
    nx_fake_runtime_reset();
    nx_manager_control control;
    nx_manager_control_init(&control);
    add_unit(&control, "optional");
    add_unit(&control, "consumer");
    nx_unit *optional = unit_of(&control, "optional");
    nx_unit *consumer = unit_of(&control, "consumer");
    (void)snprintf(consumer->definition.wants[0],
                   sizeof consumer->definition.wants[0], "%s", "optional");
    consumer->definition.wants_count = 1;
    optional->service.current = NX_SERVICE_STOPPED;
    optional->service.desired = NX_DESIRED_STOPPED;
    optional->instance.generation_counter = UINT64_MAX;
    consumer->service.current = NX_SERVICE_STOPPED;
    consumer->service.desired = NX_DESIRED_STOPPED;

    NX_CHECK(nx_manager_start_unit(&control, consumer) == NX_STATUS_OK);
    NX_CHECK(optional->service.current == NX_SERVICE_STOPPED);
    NX_CHECK(optional->instance.generation_counter == UINT64_MAX);
    NX_CHECK(!optional->start_intent);
    NX_CHECK(consumer->service.current == NX_SERVICE_STARTING);
    NX_CHECK(consumer->service.desired == NX_DESIRED_RUNNING);
    NX_CHECK(consumer->instance.operation.kind == NX_OP_KIND_START);
    NX_CHECK(consumer->instance.generation_counter == 1);
}

int main(void)
{
    test_restart_with_only_one_generation_left_fails_atomically();
    test_start_at_exhaustion_is_rejected_atomically();
    test_stop_at_exhaustion_is_rejected_atomically();
    test_restart_preflights_dependent_two_generation_budget();
    test_stop_preflights_exhausted_dependent_budget();
    test_start_preflights_exhausted_dependency_budget();
    test_restart_preflights_queued_start_of_stopping_dependent();
    test_failed_required_dependency_does_not_consume_start_budget();
    test_exhausted_optional_dependency_does_not_block_consumer();
    return nx_test_result();
}
