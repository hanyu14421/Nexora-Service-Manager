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

static void require_unit(nx_unit *dependent, const char *dependency)
{
    NX_CHECK(dependent->definition.requires_count < 8);
    (void)snprintf(dependent->definition.requires_names[0],
                   sizeof dependent->definition.requires_names[0], "%s", dependency);
    dependent->definition.requires_count = 1;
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

    NX_CHECK(nx_manager_stop_unit(&control, units[0]) == NX_ERR_ILLEGAL_TRANSITION);
    for (unsigned i = 0; i < DEPTH; ++i) {
        NX_CHECK(units[i]->service.current == NX_SERVICE_RUNNING);
        NX_CHECK(units[i]->service.desired == NX_DESIRED_RUNNING);
        NX_CHECK(units[i]->instance.generation_counter == 7);
        NX_CHECK(units[i]->instance.operation.kind == NX_OP_KIND_NONE);
        NX_CHECK(!units[i]->stop_intent);
        NX_CHECK(!units[i]->start_intent);
        NX_CHECK(!units[i]->restart_intent);
        NX_CHECK(units[i]->reconnect_after[0] == '\0');
        NX_CHECK(units[i]->reconnect_generation == 0);
    }

    NX_CHECK(nx_manager_restart_unit(&control, units[0]) == NX_ERR_ILLEGAL_TRANSITION);
    for (unsigned i = 0; i < DEPTH; ++i) {
        NX_CHECK(units[i]->service.current == NX_SERVICE_RUNNING);
        NX_CHECK(units[i]->service.desired == NX_DESIRED_RUNNING);
        NX_CHECK(units[i]->instance.generation_counter == 7);
        NX_CHECK(units[i]->instance.operation.kind == NX_OP_KIND_NONE);
        NX_CHECK(!units[i]->stop_intent);
        NX_CHECK(!units[i]->start_intent);
        NX_CHECK(!units[i]->restart_intent);
        NX_CHECK(units[i]->reconnect_after[0] == '\0');
        NX_CHECK(units[i]->reconnect_generation == 0);
    }
}

int main(void)
{
    test_over_depth_closure_is_rejected_atomically();
    return nx_test_result();
}
