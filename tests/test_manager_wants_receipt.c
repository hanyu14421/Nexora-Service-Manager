#include <stdio.h>
#include <string.h>

#include <nx/control.h>
#include <nx/instance.h>

#include "manager_arbitration_support.h"

static void test_failed_wants_receipt_is_reported_once(void)
{
    nx_manager_control control;
    nx_manager_control_init(&control);
    ma_add_unit(&control, "app");
    ma_add_unit(&control, "optional");
    nx_unit *app = ma_unit_of(&control, "app");
    nx_unit *optional = ma_unit_of(&control, "optional");
    ma_want_unit(app, "optional");

    app->service.current = NX_SERVICE_RUNNING;
    app->service.desired = NX_DESIRED_RUNNING;
    optional->service.current = NX_SERVICE_FAILED;

    nx_manager_pump(&control);
    NX_CHECK(strcmp(app->wants_failed, "optional") == 0);

    nx_manager_pump(&control);
    NX_CHECK(strcmp(app->wants_failed, "optional") == 0);
}

static void test_healthy_wants_leave_receipt_empty(void)
{
    nx_manager_control control;
    nx_manager_control_init(&control);
    ma_add_unit(&control, "app");
    ma_add_unit(&control, "optional");
    nx_unit *app = ma_unit_of(&control, "app");
    ma_want_unit(app, "optional");

    app->service.current = NX_SERVICE_RUNNING;
    app->service.desired = NX_DESIRED_RUNNING;
    ma_unit_of(&control, "optional")->service.current = NX_SERVICE_RUNNING;

    nx_manager_pump(&control);
    NX_CHECK(app->wants_failed[0] == '\0');
}

int main(void)
{
    test_failed_wants_receipt_is_reported_once();
    test_healthy_wants_leave_receipt_empty();
    printf("manager wants receipt: ok\n");
    return nx_test_result();
}
