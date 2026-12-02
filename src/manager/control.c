#include <stdio.h>
#include <string.h>

#include <nx/control.h>
#include <nx/ipc.h>
#include <nx/version.h>

void nx_manager_control_init(nx_manager_control *control)
{
    if (control == NULL) {
        return;
    }
    control->units_loaded = 0;
}

static nx_ipc_response nx_response_ok(const char *payload)
{
    nx_ipc_response response;
    memset(&response, 0, sizeof response);
    response.code = NX_IPC_OK;
    (void)snprintf(response.payload, sizeof response.payload, "%s", payload);
    return response;
}

static nx_ipc_response nx_response_error(nx_ipc_code code, const char *message)
{
    nx_ipc_response response;
    memset(&response, 0, sizeof response);
    response.code = code;
    (void)snprintf(response.message, sizeof response.message, "%s", message);
    return response;
}

nx_ipc_response nx_manager_handle_request(const nx_ipc_request *request, void *context)
{
    if (request == NULL) {
        return nx_response_error(NX_IPC_ERR_MANAGER, "null request");
    }

    switch (request->op) {
    case NX_IPC_OP_PING:
        return nx_response_ok("pong");

    case NX_IPC_OP_VERSION: {
        char payload[NX_IPC_PAYLOAD_MAX];
        (void)snprintf(payload, sizeof payload, "%s %s", nx_version_string(),
                       nx_build_type_string());
        return nx_response_ok(payload);
    }

    case NX_IPC_OP_STATUS: {
        char payload[NX_IPC_PAYLOAD_MAX];
        const nx_manager_control *control = context;
        const unsigned units = control != NULL ? control->units_loaded : 0;
        (void)snprintf(payload, sizeof payload, "units=%u", units);
        return nx_response_ok(payload);
    }

    case NX_IPC_OP_START:
    case NX_IPC_OP_STOP:
        /* Unit 注册表与生命周期仲裁尚未接入，此处明确拒绝而非假装成功 */
        return nx_response_error(NX_IPC_ERR_UNSUPPORTED, "unit registry not implemented");

    default:
        return nx_response_error(NX_IPC_ERR_BAD_REQUEST, "unknown operation");
    }
}
