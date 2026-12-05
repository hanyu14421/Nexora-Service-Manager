#define _POSIX_C_SOURCE 200809L

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <nx/ipc.h>
#include <nx/version.h>

#include "clock.h"

#define NX_CTL_EXIT_OK 0
#define NX_CTL_EXIT_FAILURE 1
#define NX_CTL_EXIT_USAGE 2
#define NX_CTL_EXIT_TIMEOUT 3
#define NX_CTL_EXIT_PERMISSION 4
#define NX_CTL_EXIT_UNSUPPORTED 5
#define NX_CTL_EXIT_NOT_RUNNING 3
#define NX_DEFAULT_SOCKET_PATH "/run/nexora/control.sock"
#define NX_CTL_DEFAULT_TIMEOUT_MS 15000

static void print_usage(FILE *out)
{
    fputs("Usage: nx-ctl [OPTIONS] COMMAND [UNIT]\n\n", out);
    fputs("Commands:\n", out);
    fputs("  ping                check manager reachability\n", out);
    fputs("  version             query manager build info\n", out);
    fputs("  capabilities        print kernel feature levels and degradations\n", out);
    fputs("  status [UNIT]       query manager/unit status summary\n", out);
    fputs("  show UNIT           print one unit's full status line\n", out);
    fputs("  list-units          list all units with their state (alias: list)\n", out);
    fputs("  is-active UNIT      print state; exit 0 only when running\n", out);
    fputs("  start UNIT          request unit start (dependencies first)\n", out);
    fputs("  stop UNIT           request unit stop (dependents first)\n", out);
    fputs("  restart UNIT        stop (if needed) then start\n", out);
    fputs("  reload UNIT         run ExecReload without restarting\n", out);
    fputs("  reset-failed UNIT   clear FAILED state after cleanup is complete\n", out);
    fputs("  daemon-reload       re-read unit source and swap definitions atomically\n", out);
    fputs("  try-restart UNIT    restart only when currently RUNNING, otherwise no-op\n", out);
    fputs("  inspect UNIT        print lifecycle, phase, resources and restart budget\n", out);
    fputs("  failures            list units currently FAILED with stage/code\n", out);
    fputs("  list-dependencies UNIT  print requires/wants/after/before\n", out);
    fputs("  enable UNIT         add unit to the boot activation list\n", out);
    fputs("  disable UNIT        remove unit from the boot activation list\n", out);
    fputs("  is-enabled UNIT     print enabled/disabled; exit 0 only when enabled\n\n", out);
    fputs("Options:\n", out);
    fputs("  -s, --socket PATH   management socket path\n", out);
    fputs("  --timeout MS        client deadline (1..60000, default 15000)\n", out);
    fputs("  --version           print nx-ctl version\n", out);
    fputs("  --help              print this help\n\n", out);
    fputs("Exit codes: 0 ok, 1 failure, 2 usage, 3 timeout/not-running, "
          "4 permission, 5 unsupported\n", out);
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
    } else if (strcmp(command, "capabilities") == 0) {
        *op = NX_IPC_OP_CAPABILITIES;
    } else if (strcmp(command, "status") == 0) {
        *op = NX_IPC_OP_STATUS;
    } else if (strcmp(command, "show") == 0) {
        *op = NX_IPC_OP_INSPECT;
    } else if (strcmp(command, "list-units") == 0 || strcmp(command, "list") == 0) {
        *op = NX_IPC_OP_LIST;
    } else if (strcmp(command, "is-active") == 0) {
        *op = NX_IPC_OP_STATUS;
    } else if (strcmp(command, "start") == 0) {
        *op = NX_IPC_OP_START;
    } else if (strcmp(command, "stop") == 0) {
        *op = NX_IPC_OP_STOP;
    } else if (strcmp(command, "restart") == 0) {
        *op = NX_IPC_OP_RESTART;
    } else if (strcmp(command, "reload") == 0) {
        *op = NX_IPC_OP_RELOAD;
    } else if (strcmp(command, "reset-failed") == 0) {
        *op = NX_IPC_OP_RESET;
    } else if (strcmp(command, "daemon-reload") == 0) {
        *op = NX_IPC_OP_DAEMON_RELOAD;
    } else if (strcmp(command, "inspect") == 0) {
        *op = NX_IPC_OP_INSPECT;
    } else if (strcmp(command, "failures") == 0) {
        *op = NX_IPC_OP_FAILURES;
    } else if (strcmp(command, "try-restart") == 0) {
        *op = NX_IPC_OP_TRY_RESTART;
    } else if (strcmp(command, "list-dependencies") == 0) {
        *op = NX_IPC_OP_DEPENDENCIES;
    } else if (strcmp(command, "enable") == 0) {
        *op = NX_IPC_OP_ENABLE;
    } else if (strcmp(command, "disable") == 0) {
        *op = NX_IPC_OP_DISABLE;
    } else if (strcmp(command, "is-enabled") == 0) {
        *op = NX_IPC_OP_IS_ENABLED;
    } else {
        return false;
    }
    return true;
}

static uint64_t nx_request_sequence;

static uint64_t nx_next_request_id(void)
{
    nx_request_sequence++;
    if (nx_request_sequence == 0) {
        nx_request_sequence = 1;
    }
    const uint64_t id = ((uint64_t)(uint32_t)getpid() << 32u) | nx_request_sequence;
    return id != 0 ? id : 1;
}

static int nx_clock_failure(void)
{
    fputs("nx-ctl: monotonic clock unavailable; cannot enforce a client deadline\n", stderr);
    return NX_CTL_EXIT_FAILURE;
}

static void nx_sleep_ms(int ms)
{
    struct timespec ts = {ms / 1000, (long)(ms % 1000) * 1000000L};
    (void)nanosleep(&ts, nullptr);
}

static int nx_call(const char *socket_path, const nx_ipc_request *request, int timeout_ms,
                   nx_ipc_response *response);
static bool nx_extract_field(const char *payload, const char *name, char *out, size_t cap);
static bool nx_extract_state(const char *payload, char *out, size_t cap);

static int nx_await_operation(const char *socket_path, nx_ipc_request *request,
                              int timeout_ms, nx_ipc_response *response)
{
    const int sent = nx_call(socket_path, request, timeout_ms, response);
    if (sent != NX_CTL_EXIT_OK) {
        return sent;
    }

    char initial[32];
    if (!nx_extract_state(response->payload, initial, sizeof initial) ||
        (strcmp(initial, "RUNNING") != 0 && strcmp(initial, "STARTING") != 0)) {
        if (request->op == NX_IPC_OP_TRY_RESTART) {
            printf("%s\n", response->payload);
            return NX_CTL_EXIT_OK;
        }
    }

    const bool stopping = request->op == NX_IPC_OP_STOP;
    int64_t deadline = 0;
    if (!nx_ctl_now_ms(&deadline)) {
        return nx_clock_failure();
    }
    deadline += timeout_ms;
    for (;;) {
        nx_ipc_request status;
        memset(&status, 0, sizeof status);
        status.op = NX_IPC_OP_STATUS;
        status.timeout_ms = 1000;
        memcpy(status.unit, request->unit, sizeof status.unit);
        nx_ipc_response detail;
        if (nx_call(socket_path, &status, 1000, &detail) != NX_CTL_EXIT_OK) {
            return NX_CTL_EXIT_FAILURE;
        }

        char state[32];
        char pending[32];
        if (!nx_extract_state(detail.payload, state, sizeof state)) {
            return NX_CTL_EXIT_FAILURE;
        }
        if (!nx_extract_field(detail.payload, "pending", pending, sizeof pending)) {
            (void)snprintf(pending, sizeof pending, "none");
        }

        const bool settled = strcmp(pending, "none") == 0 &&
                             strcmp(state, "STARTING") != 0 &&
                             strcmp(state, "STOPPING") != 0;
        if (settled) {
            printf("%s\n", detail.payload);
            if (strcmp(state, "FAILED") == 0) {
                return NX_CTL_EXIT_FAILURE;
            }
            char reload[16];
            if (request->op == NX_IPC_OP_RELOAD &&
                nx_extract_field(detail.payload, "reload", reload, sizeof reload) &&
                strcmp(reload, "failed") == 0) {
                return NX_CTL_EXIT_FAILURE;
            }
            if (stopping) {
                return strcmp(state, "STOPPED") == 0 ? NX_CTL_EXIT_OK : NX_CTL_EXIT_FAILURE;
            }
            if (strcmp(state, "STOPPED") == 0) {
                char type[24];
                char result[24];
                if (nx_extract_field(detail.payload, "type", type, sizeof type) &&
                    strcmp(type, "oneshot") == 0 &&
                    nx_extract_field(detail.payload, "result", result, sizeof result) &&
                    strcmp(result, "success") == 0) {
                    return NX_CTL_EXIT_OK;
                }
            }
            return strcmp(state, "RUNNING") == 0 ? NX_CTL_EXIT_OK : NX_CTL_EXIT_FAILURE;
        }
        int64_t now = 0;
        if (!nx_ctl_now_ms(&now)) {
            return nx_clock_failure();
        }
        if (now >= deadline) {
            printf("%s\n", detail.payload);
            fputs("nx-ctl: operation did not settle before the deadline\n", stderr);
            return NX_CTL_EXIT_TIMEOUT;
        }
        nx_sleep_ms(50);
    }
}

static int nx_call(const char *socket_path, const nx_ipc_request *request, int timeout_ms,
                   nx_ipc_response *response)
{
    memset(response, 0, sizeof *response);
    nx_ipc_request tagged = *request;
    if (tagged.request_id == 0) {
        tagged.request_id = nx_next_request_id();
    }
    const nx_ipc_code status = nx_ipc_client_call(socket_path, &tagged, response, timeout_ms);
    if (status != NX_IPC_OK) {
        fprintf(stderr, "nx-ctl: %s (%s)\n", nx_ipc_code_name(status), socket_path);
        return nx_exit_code_for(status);
    }
    if (response->code != NX_IPC_OK) {
        fprintf(stderr, "nx-ctl: %s: %s\n", nx_ipc_code_name(response->code), response->message);
        return nx_exit_code_for(response->code);
    }
    return NX_CTL_EXIT_OK;
}

static bool nx_extract_field(const char *payload, const char *name, char *out, size_t cap)
{
    char key[32];
    (void)snprintf(key, sizeof key, "%s=", name);
    const char *at = strstr(payload, key);
    if (at == nullptr || (at != payload && at[-1] != ' ')) {
        return false;
    }
    at += strlen(key);
    size_t used = 0;
    while (at[used] != '\0' && at[used] != ' ' && used + 1 < cap) {
        out[used] = at[used];
        used++;
    }
    out[used] = '\0';
    return used > 0;
}

static bool nx_extract_state(const char *payload, char *out, size_t cap)
{
    const char *key = strstr(payload, "state=");
    if (key == nullptr) {
        return false;
    }
    key += strlen("state=");
    size_t used = 0;
    while (key[used] != '\0' && key[used] != ' ' && used + 1 < cap) {
        out[used] = key[used];
        used++;
    }
    out[used] = '\0';
    return used > 0;
}

int main(int argc, char **argv)
{
    const char *socket_path = getenv("NX_SOCKET_PATH");
    if (socket_path == nullptr || socket_path[0] == '\0') {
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
        if (strcmp(arg, "--socket") == 0) {
            if (index + 1 >= argc) {
                print_usage(stderr);
                return NX_CTL_EXIT_USAGE;
            }
            socket_path = argv[index + 1];
            index += 2;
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
        if (strncmp(arg, "--timeout=", 10) == 0 || strcmp(arg, "--timeout") == 0) {
            const char *value = arg + 10;
            if (strcmp(arg, "--timeout") == 0) {
                if (index + 1 >= argc) {
                    print_usage(stderr);
                    return NX_CTL_EXIT_USAGE;
                }
                value = argv[index + 1];
            }
            const int parsed = atoi(value);
            if (parsed <= 0 || parsed > 60000) {
                fputs("nx-ctl: invalid timeout\n", stderr);
                return NX_CTL_EXIT_USAGE;
            }
            timeout_ms = parsed;
            index += strcmp(arg, "--timeout") == 0 ? 2 : 1;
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

    const char *command = argv[index];
    nx_ipc_op op = NX_IPC_OP_PING;
    if (!nx_parse_op(command, &op)) {
        fprintf(stderr, "nx-ctl: unknown command: %s\n", command);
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
                              op == NX_IPC_OP_RESTART || op == NX_IPC_OP_RELOAD ||
                              strcmp(command, "show") == 0 ||
                              strcmp(command, "is-active") == 0 || op == NX_IPC_OP_RESET ||
                              op == NX_IPC_OP_INSPECT || op == NX_IPC_OP_TRY_RESTART ||
                              op == NX_IPC_OP_DEPENDENCIES || op == NX_IPC_OP_ENABLE ||
                              op == NX_IPC_OP_DISABLE || op == NX_IPC_OP_IS_ENABLED;
    if (unit_required && request.unit[0] == '\0') {
        fputs("nx-ctl: unit name required\n", stderr);
        return NX_CTL_EXIT_USAGE;
    }

    nx_ipc_response response;
    if (op == NX_IPC_OP_DAEMON_RELOAD && request.unit[0] != '\0') {
        fputs("nx-ctl: daemon-reload takes no unit\n", stderr);
        return NX_CTL_EXIT_USAGE;
    }

    if (op != NX_IPC_OP_LIST) {
        const bool waits = op == NX_IPC_OP_START || op == NX_IPC_OP_STOP ||
                          op == NX_IPC_OP_RESTART || op == NX_IPC_OP_TRY_RESTART ||
                          op == NX_IPC_OP_RELOAD;
        const int code = waits ? nx_await_operation(socket_path, &request, timeout_ms, &response)
                               : nx_call(socket_path, &request, timeout_ms, &response);
        if (code != NX_CTL_EXIT_OK) {
            return code;
        }
        if (waits) {
            return NX_CTL_EXIT_OK;
        }
        if (strcmp(command, "capabilities") == 0) {
            printf("%s\n", response.payload);
            return NX_CTL_EXIT_OK;
        }
        if (strcmp(command, "is-enabled") == 0) {
            printf("%s\n", response.payload);
            return strcmp(response.payload, "enabled") == 0 ? NX_CTL_EXIT_OK
                                                            : NX_CTL_EXIT_FAILURE;
        }
        if (strcmp(command, "is-active") == 0) {
            char state[32];
            if (!nx_extract_state(response.payload, state, sizeof state)) {
                fputs("unknown\n", stderr);
                return NX_CTL_EXIT_FAILURE;
            }
            printf("%s\n", state);
            return strcmp(state, "RUNNING") == 0 ? NX_CTL_EXIT_OK : NX_CTL_EXIT_NOT_RUNNING;
        }
        if (response.payload[0] != '\0') {
            printf("%s\n", response.payload);
        }
        return NX_CTL_EXIT_OK;
    }

    nx_ipc_request list = request;
    list.op = NX_IPC_OP_LIST;
    list.unit[0] = '\0';
    const int code = nx_call(socket_path, &list, timeout_ms, &response);
    if (code != NX_CTL_EXIT_OK) {
        return code;
    }
    if (response.payload[0] == '\0') {
        printf("0 units loaded\n");
        return NX_CTL_EXIT_OK;
    }

    char names[NX_IPC_PAYLOAD_MAX];
    memcpy(names, response.payload, sizeof names);
    unsigned shown = 0;
    char *save = nullptr;
    for (char *name = strtok_r(names, ",", &save); name != nullptr;
         name = strtok_r(nullptr, ",", &save)) {
        nx_ipc_request one;
        memset(&one, 0, sizeof one);
        one.op = NX_IPC_OP_STATUS;
        one.timeout_ms = timeout_ms;
        memcpy(one.unit, name, strlen(name) + 1);
        nx_ipc_response detail;
        if (nx_call(socket_path, &one, timeout_ms, &detail) != NX_CTL_EXIT_OK) {
            continue;
        }
        printf("%s\n", detail.payload);
        shown++;
    }
    printf("%u unit(s)\n", shown);
    return NX_CTL_EXIT_OK;
}
