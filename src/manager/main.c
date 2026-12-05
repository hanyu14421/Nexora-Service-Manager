#define _POSIX_C_SOURCE 200809L

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <nx/control.h>
#include <nx/ipc.h>
#include <nx/version.h>

#define NX_MANAGER_EXIT_OK 0
#define NX_MANAGER_EXIT_NOT_IMPLEMENTED 1
#define NX_MANAGER_EXIT_USAGE 2
/* Shutdown could not prove every unit released its process, process group and
 * cgroup before the budget expired; reporting success would hide the leak. */
#define NX_MANAGER_EXIT_CLEANUP_FAILED 4
#define NX_MANAGER_EXIT_CONTRACT 5
#define NX_MANAGER_SERVE_POLL_MS 20
#define NX_DEFAULT_SOCKET_PATH "/run/nexora/control.sock"

static volatile sig_atomic_t nx_stop_requested = 0;

static void nx_on_signal(int signal_number)
{
    (void)signal_number;
    nx_stop_requested = 1;
}

static void print_usage(FILE *out)
{
    fputs("Usage: nx-manager [--serve] [--version] [--help]\n", out);
    fputs("\n--serve  run management IPC server and supervision loop.\n", out);
    fputs("Unit source: NX_UNIT_FILE = directory of *.service, a single *.service,\n", out);
    fputs("             or legacy lines 'name=/abs/path [args]'.\n", out);
    fputs("Socket path: NX_SOCKET_PATH or " NX_DEFAULT_SOCKET_PATH ".\n", out);
    fputs("Implemented: async event loop, five-state lifecycle, Service types\n", out);
    fputs("             (simple/exec/oneshot/forking/notify),\n", out);
    fputs("             ExecStartPre/ExecStartPost/ExecStop/ExecReload, Environment,\n", out);
    fputs("             Requires/Wants/After, runtime exit detection, Restart policies, IPC.\n", out);
    fputs("Not implemented: PID 1 duties, cgroup ownership, socket/timer units, journal export.\n", out);
}

static void print_version(void)
{
    printf("nx-manager %s (%s, abi=%s)\n", nx_version_string(), nx_build_type_string(),
               nx_abi_version_string());
}

static int nx_run_server(nx_manager_control *control)
{
    if (!nx_manager_self_check()) {
        fputs("nx-manager: state-machine contract self-check failed; refusing to serve\n",
              stderr);
        return NX_MANAGER_EXIT_CONTRACT;
    }
    const char *path = getenv("NX_SOCKET_PATH");
    if (path == nullptr || path[0] == '\0') {
        path = NX_DEFAULT_SOCKET_PATH;
    }

    nx_ipc_server server;
    const nx_ipc_code opened = nx_ipc_server_open(&server, path);
    if (opened != NX_IPC_OK) {
        fprintf(stderr, "nx-manager: cannot serve on %s: %s\n", path,
                nx_ipc_code_name(opened));
        return NX_MANAGER_EXIT_NOT_IMPLEMENTED;
    }

    struct sigaction action;
    memset(&action, 0, sizeof action);
    action.sa_handler = nx_on_signal;
    (void)sigaction(SIGINT, &action, nullptr);
    (void)sigaction(SIGTERM, &action, nullptr);

    (void)signal(SIGPIPE, SIG_IGN);

    printf("nx-manager: serving management IPC on %s (%u unit(s))\n", path,
           control->registry.count);
    (void)fflush(stdout);

    while (nx_stop_requested == 0) {
        int handled = 0;
        nx_manager_tick(control);

        const nx_ipc_code polled = nx_ipc_server_poll(&server, NX_MANAGER_SERVE_POLL_MS, 4,
                                                      nx_manager_handle_request, control,
                                                      &handled);
        if (polled != NX_IPC_OK) {
            fprintf(stderr, "nx-manager: management IPC failed: %s\n",
                    nx_ipc_code_name(polled));
            break;
        }
    }

    nx_ipc_server_close(&server);
    nx_manager_shutdown(control);
    return control->shutdown_unresolved == 0 ? NX_MANAGER_EXIT_OK
                                             : NX_MANAGER_EXIT_CLEANUP_FAILED;
}

int main(int argc, char **argv)
{
    bool serve = false;
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--version") == 0) {
            print_version();
            return NX_MANAGER_EXIT_OK;
        }
        if (strcmp(argv[i], "--help") == 0) {
            print_usage(stdout);
            return NX_MANAGER_EXIT_OK;
        }
        if (strcmp(argv[i], "--serve") == 0) {
            serve = true;
            continue;
        }

        fprintf(stderr, "nx-manager: unknown argument: %s\n", argv[i]);
        print_usage(stderr);
        return NX_MANAGER_EXIT_USAGE;
    }

    if (!serve) {
        print_version();
        fputs("nx-manager: not serving; run with --serve to start the management loop\n", stderr);
        return NX_MANAGER_EXIT_NOT_IMPLEMENTED;
    }

    nx_manager_control control;
    nx_manager_control_init(&control);

    const char *unit_file = getenv("NX_UNIT_FILE");
    if (unit_file != nullptr && unit_file[0] != '\0') {
        char error[160];
        error[0] = '\0';
        const nx_status status = nx_manager_load_units(&control, unit_file, error, sizeof error);
        if (status != NX_STATUS_OK) {
            fprintf(stderr, "nx-manager: unit source rejected: %s\n",
                    error[0] != '\0' ? error : "invalid unit file");
            return NX_MANAGER_EXIT_NOT_IMPLEMENTED;
        }
    }

    char boot_error[160];
    boot_error[0] = '\0';
    if (nx_manager_start_enabled(&control, boot_error, sizeof boot_error) != NX_STATUS_OK) {
        fprintf(stderr, "nx-manager: enabled units not started: %s\n",
                boot_error[0] != '\0' ? boot_error : "boot directory error");
    }

    return nx_run_server(&control);
}
