#ifndef NX_IPC_H
#define NX_IPC_H

/* 管理面 IPC：本机 Unix domain SOCK_STREAM，单连接单请求，严格文本帧。
 * 设计底线：
 * 1. IPC 只提交请求，不绕过状态转换与操作仲裁；
 * 2. 请求失败/客户端断连不改变 Manager 状态；
 * 3. 超时与取消由客户端与 deadline 共同约束，不用于推断服务状态；
 * 4. 权限与输入校验不可省略；
 * 5. IPC 故障不得影响核心管理逻辑（服务端只做有限工作、有界等待）。 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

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
    NX_IPC_OP_LIST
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
    char unit[NX_IPC_UNIT_MAX];  /* 无 Unit 时为空字符串 */
    int32_t timeout_ms;          /* 请求方可接受的处理上限 */
} nx_ipc_request;

typedef struct {
    nx_ipc_code code;
    char message[NX_IPC_MESSAGE_MAX];
    char payload[NX_IPC_PAYLOAD_MAX];
} nx_ipc_response;

int nx_ipc_format_request(const nx_ipc_request *req, char *out, size_t cap);
nx_ipc_code nx_ipc_parse_request(const char *line, size_t length, nx_ipc_request *out);

int nx_ipc_format_response(const nx_ipc_response *resp, char *out, size_t cap);
nx_ipc_code nx_ipc_parse_response(const char *line, size_t length, nx_ipc_response *out);

const char *nx_ipc_op_name(nx_ipc_op op);
const char *nx_ipc_code_name(nx_ipc_code code);

/* 同步调用：超时则关闭连接返回 NX_IPC_ERR_TIMEOUT，不重试（避免重复副作用）。 */
nx_ipc_code nx_ipc_client_call(const char *socket_path, const nx_ipc_request *req,
                               nx_ipc_response *out, int timeout_ms);

typedef nx_ipc_response (*nx_ipc_handler)(const nx_ipc_request *req, void *context);

typedef struct {
    int fd;
    char path[128];
} nx_ipc_server;

nx_ipc_code nx_ipc_server_open(nx_ipc_server *server, const char *socket_path);
void nx_ipc_server_close(nx_ipc_server *server);

/* 处理至多 max_connections 个就绪连接后返回，使调用方能在循环间处理信号。 */
nx_ipc_code nx_ipc_server_poll(nx_ipc_server *server, int timeout_ms, int max_connections,
                               nx_ipc_handler handler, void *context, int *handled);

#endif /* NX_IPC_H */
