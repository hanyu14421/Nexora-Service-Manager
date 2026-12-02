#define _POSIX_C_SOURCE 200809L

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <nx/ipc.h>
#include <nx/version.h>

#define NX_CTL_EXIT_OK 0
#define NX_CTL_EXIT_FAILURE 1
#define NX_CTL_EXIT_USAGE 2
#define NX_CTL_EXIT_TIMEOUT 3
#define NX_CTL_EXIT_PERMISSION 4
#define NX_CTL_EXIT_UNSUPPORTED 5
#define NX_DEFAULT_SOCKET_PATH "/run/nexora/control.sock"
#define NX_CTL_DEFAULT_TIMEOUT_MS 3000

static void print_usage(FILE *out)
{
    fputs("Usage: nx-ctl [OPTIONS] COMMAND [UNIT]\n\n", out);
    fputs("Commands:\n", out);
    fputs("  ping                check manager reachability\n", out);
    fputs("  version             query manager build info\n", out);
    fputs("  status [UNIT]       query unit status summary\n", out);
    fputs("  start UNIT          request unit start\n", out);
    fputs("  stop UNIT           request unit stop\n", out);
    fputs("  restart UNIT        stop (if needed) then start; generation advances\n\n", out);
    fputs("Options:\n", out);
    fputs("  -s, --socket PATH   management socket path\n", out);
    fputs("  --timeout MS        client deadline (1..60000)\n", out);
    fputs("  --version           print nx-ctl version\n", out);
    fputs("  --help              print this help\n\n", out);
    fputs("Exit codes: 0 ok, 1 failure, 2 usage, 3 timeout, 4 permission, 5 unsupported\n", out);
}

static int nx_exit_code_for(nx_ipc_code code)
{
    switch (code) {
    case NX_IPC_OK:
        return NX_CTL_EXIT_OK;
    case NX_IPC_ERR_TIMEOUT:
        return NX_CTL_EXIT_TIMEOUT;
    case NX_IPC_ERR_PERMISSION:
        return NX_CTL_EXIT_PERMISSION;
    case NX_IPC_ERR_UNSUPPORTED:
        return NX_CTL_EXIT_UNSUPPORTED;
    case NX_IPC_ERR_BAD_REQUEST:
        return NX_CTL_EXIT_USAGE;
    default:
        return NX_CTL_EXIT_FAILURE;
    }
}

static bool nx_parse_op(const char *command, nx_ipc_op *op)
{
    if (strcmp(command, "ping") == 0) {
        *op = NX_IPC_OP_PING;
    } else if (strcmp(command, "version") == 0) {
        *op = NX_IPC_OP_VERSION;
    } else if (strcmp(command, "status") == 0) {
        *op = NX_IPC_OP_STATUS;
    } else if (strcmp(command, "start") == 0) {
        *op = NX_IPC_OP_START;
    } else if (strcmp(command, "stop") == 0) {
        *op = NX_IPC_OP_STOP;
    } else if (strcmp(command, "restart") == 0) {
        *op = NX_IPC_OP_RESTART;
    } else {
        return false;
    }
    return true;
}

int main(int argc, char **argv)
{
    const char *socket_path = getenv("NX_SOCKET_PATH");
    if (socket_path == NULL || socket_path[0] == '\0') {
        socket_path = NX_DEFAULT_SOCKET_PATH;
    }
    int timeout_ms = NX_CTL_DEFAULT_TIMEOUT_MS;

    int index = 1;
    while (index < argc && argv[index][0] == '-') {
        const char *arg = argv[index];
        if (strcmp(arg, "--version") == 0) {
            printf("nx-ctl %s (%s)\n", nx_version_string(), nx_build_type_string());
            return NX_CTL_EXIT_OK;
        }
        if (strcmp(arg, "--help") == 0) {
            print_usage(stdout);
            return NX_CTL_EXIT_OK;
        }
        if (strncmp(arg, "--socket=", 9) == 0) {
            socket_path = arg + 9;
            index++;
            continue;
        }
        if (strcmp(arg, "-s") == 0) {
            if (index + 1 >= argc) {
                print_usage(stderr);
                return NX_CTL_EXIT_USAGE;
            }
            socket_path = argv[index + 1];
            index += 2;
            continue;
        }
        if (strncmp(arg, "--timeout=", 10) == 0) {
            const int parsed = atoi(arg + 10);
            if (parsed <= 0 || parsed > 60000) {
                fputs("nx-ctl: invalid timeout\n", stderr);
                return NX_CTL_EXIT_USAGE;
            }
            timeout_ms = parsed;
            index++;
            continue;
        }

        fprintf(stderr, "nx-ctl: unknown option: %s\n", arg);
        print_usage(stderr);
        return NX_CTL_EXIT_USAGE;
    }

    if (index >= argc) {
        print_usage(stderr);
        return NX_CTL_EXIT_USAGE;
    }

    nx_ipc_op op = NX_IPC_OP_PING;
    if (!nx_parse_op(argv[index], &op)) {
        fprintf(stderr, "nx-ctl: unknown command: %s\n", argv[index]);
        print_usage(stderr);
        return NX_CTL_EXIT_USAGE;
    }
    index++;

    nx_ipc_request request;
    memset(&request, 0, sizeof request);
    request.op = op;
    request.timeout_ms = timeout_ms;

    if (index < argc) {
        if (strlen(argv[index]) >= NX_IPC_UNIT_MAX) {
            fputs("nx-ctl: unit name too long\n", stderr);
            return NX_CTL_EXIT_USAGE;
        }
        memcpy(request.unit, argv[index], strlen(argv[index]) + 1);
        index++;
    }

    if (index < argc) {
        fputs("nx-ctl: unexpected extra argument\n", stderr);
        return NX_CTL_EXIT_USAGE;
    }

    const bool unit_required = op == NX_IPC_OP_START || op == NX_IPC_OP_STOP ||
                              op == NX_IPC_OP_RESTART;
    if (unit_required && request.unit[0] == '\0') {
        fputs("nx-ctl: unit name required\n", stderr);
        return NX_CTL_EXIT_USAGE;
    }

    nx_ipc_response response;
    memset(&response, 0, sizeof response);
    const nx_ipc_code status = nx_ipc_client_call(socket_path, &request, &response, timeout_ms);
    if (status != NX_IPC_OK) {
        fprintf(stderr, "nx-ctl: %s (%s)\n", nx_ipc_code_name(status), socket_path);
        return nx_exit_code_for(status);
    }

    if (response.code != NX_IPC_OK) {
        fprintf(stderr, "nx-ctl: %s: %s\n", nx_ipc_code_name(response.code), response.message);
        return nx_exit_code_for(response.code);
    }

    if (response.payload[0] != '\0') {
        printf("%s\n", response.payload);
    }
    return NX_CTL_EXIT_OK;
}
