#ifndef MANAGER_ARBITRATION_SUPPORT_H
#define MANAGER_ARBITRATION_SUPPORT_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <nx/control.h>
#include <nx/instance.h>

#include "test_util.h"

static inline void ma_add_unit(nx_manager_control *control, const char *name)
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

static inline nx_unit *ma_unit_of(nx_manager_control *control, const char *name)
{
    nx_unit *unit = nx_unit_find(&control->registry, name);
    NX_CHECK(unit != nullptr);
    return unit;
}

static inline void ma_require_unit(nx_unit *unit, const char *dependency)
{
    unit->definition.requires_count = 1;
    (void)snprintf(unit->definition.requires_names[0],
                   sizeof unit->definition.requires_names[0], "%s", dependency);
}

static inline void ma_want_unit(nx_unit *unit, const char *dependency)
{
    unit->definition.wants_count = 1;
    (void)snprintf(unit->definition.wants[0],
                   sizeof unit->definition.wants[0], "%s", dependency);
}

static inline void ma_require_units(nx_unit *unit, const char *first, const char *second)
{
    unit->definition.requires_count = second != nullptr ? 2 : 1;
    (void)snprintf(unit->definition.requires_names[0],
                   sizeof unit->definition.requires_names[0], "%s", first);
    if (second != nullptr) {
        (void)snprintf(unit->definition.requires_names[1],
                       sizeof unit->definition.requires_names[1], "%s", second);
    }
}

#endif
