#ifndef NX_CONTROL_H
#define NX_CONTROL_H

#include <stdbool.h>
#include <stddef.h>

#include <nx/ipc.h>
#include <nx/unit.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    nx_unit_registry registry;
    char unit_source[256];
    bool unit_source_is_dir;
    /* Outcome of the last shutdown: how many units still owned resources when
     * the collect budget ran out. Zero means the manager could truthfully
     * claim every resource was released. */
    unsigned shutdown_unresolved;
} nx_manager_control;

void nx_manager_control_init(nx_manager_control *control);

/* Startup contract gate. The manager refuses to serve if the compiled state
 * machine and its table-consistency checks disagree. */
[[nodiscard]] bool nx_manager_self_check(void);

void nx_manager_tick(nx_manager_control *control);

void nx_manager_shutdown(nx_manager_control *control);

nx_status nx_manager_load_units(nx_manager_control *control, const char *path,
                                char *error, size_t error_cap);

nx_status nx_manager_start_unit(nx_manager_control *control, nx_unit *unit);
nx_status nx_manager_wait_start_unit(nx_unit *unit, int timeout_ms);
void nx_manager_pump(nx_manager_control *control);
nx_status nx_manager_wait_start_closure(nx_manager_control *control, nx_unit *unit,
                                        int timeout_ms);
nx_status nx_manager_stop_unit(nx_manager_control *control, nx_unit *unit);
nx_status nx_manager_restart_unit(nx_manager_control *control, nx_unit *unit);
nx_status nx_manager_reload_unit(nx_manager_control *control, nx_unit *unit);
nx_status nx_manager_reset_failed(nx_manager_control *control, nx_unit *unit);
nx_status nx_manager_set_enabled(nx_manager_control *control, nx_unit *unit, bool enabled,
                                 char *error, size_t error_cap);
bool nx_manager_is_enabled(const nx_unit *unit);
nx_status nx_manager_start_enabled(nx_manager_control *control, char *error, size_t error_cap);

nx_status nx_manager_daemon_reload(nx_manager_control *control, char *summary, size_t summary_cap,
                                  char *error, size_t error_cap);

nx_status nx_manager_cleanup_if_idle(nx_unit *unit);

nx_ipc_response nx_manager_handle_request(const nx_ipc_request *request, void *context);

#ifdef __cplusplus
}
#endif

#endif
