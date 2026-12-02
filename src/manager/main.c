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
#define NX_MANAGER_SERVE_POLL_MS 200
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
    fputs("\n--serve  run management IPC server (core loop scaffold).\n", out);
    fputs("Socket path comes from NX_SOCKET_PATH or " NX_DEFAULT_SOCKET_PATH ".\n", out);
    fputs("PID 1 duties, unit loading and lifecycle coordination are not implemented.\n", out);
}

static void print_version(void)
{
    printf("nx-manager %s (%s)\n", nx_version_string(), nx_build_type_string());
}

static int nx_run_server(void)
{
    const char *path = getenv("NX_SOCKET_PATH");
    if (path == NULL || path[0] == '\0') {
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
    (void)sigaction(SIGINT, &action, NULL);
    (void)sigaction(SIGTERM, &action, NULL);
    /* 写端被对端关闭时，SIGPIPE 不得终止核心进程 */
    (void)signal(SIGPIPE, SIG_IGN);

    printf("nx-manager: serving management IPC on %s\n", path);
    (void)fflush(stdout);

    nx_manager_control control;
    nx_manager_control_init(&control);

    while (nx_stop_requested == 0) {
        int handled = 0;
        /* IPC 故障只影响本次轮询，不得终止核心循环 */
        (void)nx_ipc_server_poll(&server, NX_MANAGER_SERVE_POLL_MS, 4,
                                 nx_manager_handle_request, &control, &handled);
    }

    nx_ipc_server_close(&server);
    return NX_MANAGER_EXIT_OK;
}

int main(int argc, char **argv)
{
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
            return nx_run_server();
        }

        fprintf(stderr, "nx-manager: unknown argument: %s\n", argv[i]);
        print_usage(stderr);
        return NX_MANAGER_EXIT_USAGE;
    }

    print_version();
    fputs("nx-manager: scaffold entry point, no service management implemented\n", stderr);
    return NX_MANAGER_EXIT_NOT_IMPLEMENTED;
}
