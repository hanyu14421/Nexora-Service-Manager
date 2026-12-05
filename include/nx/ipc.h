#ifndef NX_IPC_H
#define NX_IPC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NX_IPC_VERSION_TOKEN "NXIP/1"
#define NX_IPC_MAX_LINE 1024
#define NX_IPC_UNIT_MAX 64
#define NX_IPC_MESSAGE_MAX 128
#define NX_IPC_PAYLOAD_MAX 768
#define NX_IPC_MAX_TIMEOUT_MS 60000

typedef enum {
    NX_IPC_OP_PING = 0,
    NX_IPC_OP_VERSION,
    NX_IPC_OP_STATUS,
    NX_IPC_OP_START,
    NX_IPC_OP_STOP,
    NX_IPC_OP_RESTART,
    NX_IPC_OP_RELOAD,
    NX_IPC_OP_LIST,
    NX_IPC_OP_RESET,
    NX_IPC_OP_DAEMON_RELOAD,
    NX_IPC_OP_INSPECT,
    NX_IPC_OP_FAILURES,
    NX_IPC_OP_TRY_RESTART,
    NX_IPC_OP_DEPENDENCIES,
    NX_IPC_OP_ENABLE,
    NX_IPC_OP_DISABLE,
    NX_IPC_OP_IS_ENABLED,
    NX_IPC_OP_CAPABILITIES
} nx_ipc_op;

typedef enum {
    NX_IPC_OK = 0,
    NX_IPC_ERR_BAD_REQUEST = 1,
    NX_IPC_ERR_UNSUPPORTED = 2,
    NX_IPC_ERR_TIMEOUT = 3,
    NX_IPC_ERR_PERMISSION = 4,
    NX_IPC_ERR_MANAGER = 5,
    NX_IPC_ERR_CONNECT = 6,
    NX_IPC_ERR_PROTOCOL = 7,
    NX_IPC_ERR_IO = 8,
    NX_IPC_ERR_BUSY = 9
} nx_ipc_code;

typedef struct {
    nx_ipc_op op;
    char unit[NX_IPC_UNIT_MAX];
    int32_t timeout_ms;
    /* Optional correlation token. Zero means legacy/no identifier and is
     * omitted from the wire frame; non-zero is echoed in the response. */
    uint64_t request_id;
} nx_ipc_request;

typedef struct {
    nx_ipc_code code;
    char message[NX_IPC_MESSAGE_MAX];
    char payload[NX_IPC_PAYLOAD_MAX];
    uint64_t request_id;
} nx_ipc_response;

/* Strict opt-in: only the exact value "1" enables trace logging. */
[[nodiscard]] bool nx_ipc_trace_enabled(void);

int nx_ipc_format_request(const nx_ipc_request *req, char *out, size_t cap);
nx_ipc_code nx_ipc_parse_request(const char *line, size_t length, nx_ipc_request *out);

int nx_ipc_format_response(const nx_ipc_response *resp, char *out, size_t cap);
[[nodiscard]] nx_ipc_code nx_ipc_parse_response(const char *line, size_t length,
                                                nx_ipc_response *out);

const char *nx_ipc_op_name(nx_ipc_op op);
const char *nx_ipc_code_name(nx_ipc_code code);

nx_ipc_code nx_ipc_client_call(const char *socket_path, const nx_ipc_request *req,
                               nx_ipc_response *out, int timeout_ms);

typedef nx_ipc_response (*nx_ipc_handler)(const nx_ipc_request *req, void *context);

#define NX_IPC_MAX_PENDING 64

typedef struct {
    int fd;
    char path[128];
    /* 半包客户端必须在多次 poll 之间保留，否则慢连接会被丢弃并导致对端超时 */
    int pending_fds[NX_IPC_MAX_PENDING];
    size_t pending_lengths[NX_IPC_MAX_PENDING];
    int64_t pending_since[NX_IPC_MAX_PENDING];
    char pending_lines[NX_IPC_MAX_PENDING][NX_IPC_MAX_LINE];
    int pending_count;
} nx_ipc_server;

nx_ipc_code nx_ipc_server_open(nx_ipc_server *server, const char *socket_path);
void nx_ipc_server_close(nx_ipc_server *server);

nx_ipc_code nx_ipc_server_poll(nx_ipc_server *server, int timeout_ms, int max_connections,
                               nx_ipc_handler handler, void *context, int *handled);

#ifdef __cplusplus
}
#endif

#endif
