#define _DEFAULT_SOURCE
#define _POSIX_C_SOURCE 200809L

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include <nx/ipc.h>

#include "test_util.h"

#define NX_TEST_SUN_PATH_MAX (sizeof(((struct sockaddr_un *)0)->sun_path) - 1)

/* 在 root 下构造一个恰好 length 字节的 socket 路径 */
static void make_path(char *out, size_t cap, const char *root, size_t length)
{
    const size_t used = (size_t)snprintf(out, cap, "%s/", root);
    for (size_t i = used; i < length; ++i) {
        out[i] = (char)('a' + (int)(i % 24));
    }
    out[length] = '\0';
}

/* 公开 API 的路径上限就是 sun_path 减去终止符，超长必须在 memcpy 之前拒绝 */
static void test_socket_path_bound_is_enforced(void)
{
    char root[] = "/tmp/nx-ipc-path-XXXXXX";
    NX_CHECK(mkdtemp(root) != nullptr);

    char path[256];
    nx_ipc_server server = {.fd = -1};

    make_path(path, sizeof path, root, NX_TEST_SUN_PATH_MAX);
    NX_CHECK(strlen(path) == NX_TEST_SUN_PATH_MAX);
    NX_CHECK(nx_ipc_server_open(&server, path) == NX_IPC_OK);
    NX_CHECK(server.fd >= 0);
    nx_ipc_server_close(&server);
    NX_CHECK(access(path, F_OK) != 0);

    nx_ipc_request request;
    memset(&request, 0, sizeof request);
    request.op = NX_IPC_OP_PING;
    request.timeout_ms = 10;
    nx_ipc_response response;

    /* 边界长度仍可进入连接流程：这里没有服务端，所以是 CONNECT 而不是参数错误 */
    NX_CHECK(nx_ipc_client_call(path, &request, &response, 20) == NX_IPC_ERR_CONNECT);

    char overlong[256];
    make_path(overlong, sizeof overlong, root, NX_TEST_SUN_PATH_MAX + 1);
    NX_CHECK(strlen(overlong) == NX_TEST_SUN_PATH_MAX + 1);
    nx_ipc_server second = {.fd = -1};
    NX_CHECK(nx_ipc_server_open(&second, overlong) == NX_IPC_ERR_BAD_REQUEST);
    NX_CHECK(second.fd == -1);
    NX_CHECK(nx_ipc_client_call(overlong, &request, &response, 20) ==
             NX_IPC_ERR_BAD_REQUEST);

    char far[256];
    make_path(far, sizeof far, root, 127);
    nx_ipc_server third = {.fd = -1};
    NX_CHECK(nx_ipc_server_open(&third, far) == NX_IPC_ERR_BAD_REQUEST);
    NX_CHECK(nx_ipc_client_call(far, &request, &response, 20) == NX_IPC_ERR_BAD_REQUEST);

    NX_CHECK(rmdir(root) == 0);
}

static int count_newlines(const char *text, size_t length)
{
    int count = 0;
    for (size_t i = 0; i < length; ++i) {
        if (text[i] == '\n') {
            count++;
        }
    }
    return count;
}

/* 响应帧是单行：错误消息里的 CR/LF 不能把一条帧拆成两条，也不能丢掉尾巴 */
static void test_response_frame_stays_single_line(void)
{
    nx_ipc_response response;
    memset(&response, 0, sizeof response);
    response.code = NX_IPC_ERR_MANAGER;
    (void)snprintf(response.message, sizeof response.message,
                   "bad unit demo\r\ntrailing junk\nthird");

    char line[NX_IPC_MAX_LINE];
    const int written = nx_ipc_format_response(&response, line, sizeof line);
    NX_CHECK(written > 0);
    if (written > 0) {
        NX_CHECK(count_newlines(line, (size_t)written) == 1);
        NX_CHECK(line[written - 1] == '\n');

        nx_ipc_response parsed;
        memset(&parsed, 0, sizeof parsed);
        NX_CHECK(nx_ipc_parse_response(line, (size_t)written, &parsed) == NX_IPC_OK);
        NX_CHECK(parsed.code == NX_IPC_ERR_MANAGER);
        NX_CHECK_STR(parsed.message, "bad unit demo  trailing junk third");
    }

    memset(&response, 0, sizeof response);
    response.code = NX_IPC_OK;
    (void)snprintf(response.payload, sizeof response.payload, "first\nsecond");
    const int ok_written = nx_ipc_format_response(&response, line, sizeof line);
    NX_CHECK(ok_written > 0);
    if (ok_written > 0) {
        NX_CHECK(count_newlines(line, (size_t)ok_written) == 1);
        nx_ipc_response parsed;
        memset(&parsed, 0, sizeof parsed);
        NX_CHECK(nx_ipc_parse_response(line, (size_t)ok_written, &parsed) == NX_IPC_OK);
        NX_CHECK_STR(parsed.payload, "first second");
    }
}

/* 请求帧同样不能靠字段里夹带空白/控制字符去伪造额外 token */
static void test_request_frame_rejects_framing_breaks(void)
{
    nx_ipc_request request;
    memset(&request, 0, sizeof request);
    request.op = NX_IPC_OP_START;
    request.timeout_ms = 500;

    char line[NX_IPC_MAX_LINE];

    (void)snprintf(request.unit, sizeof request.unit, "demo");
    const int good = nx_ipc_format_request(&request, line, sizeof line);
    NX_CHECK(good > 0);
    if (good > 0) {
        nx_ipc_request parsed;
        memset(&parsed, 0, sizeof parsed);
        NX_CHECK(nx_ipc_parse_request(line, (size_t)good, &parsed) == NX_IPC_OK);
        NX_CHECK(parsed.op == NX_IPC_OP_START);
        NX_CHECK_STR(parsed.unit, "demo");
        NX_CHECK(parsed.timeout_ms == 500);
    }

    (void)snprintf(request.unit, sizeof request.unit, "demo 500");
    NX_CHECK(nx_ipc_format_request(&request, line, sizeof line) < 0);

    (void)snprintf(request.unit, sizeof request.unit, "demo\nunit");
    NX_CHECK(nx_ipc_format_request(&request, line, sizeof line) < 0);

    (void)snprintf(request.unit, sizeof request.unit, "demo\tunit");
    NX_CHECK(nx_ipc_format_request(&request, line, sizeof line) < 0);
}

static void test_client_argument_validation(void)
{
    nx_ipc_request request;
    memset(&request, 0, sizeof request);
    request.op = NX_IPC_OP_PING;
    request.timeout_ms = 10;
    nx_ipc_response response;

    NX_CHECK(nx_ipc_client_call(nullptr, &request, &response, 20) == NX_IPC_ERR_BAD_REQUEST);
    NX_CHECK(nx_ipc_client_call("", &request, &response, 20) == NX_IPC_ERR_BAD_REQUEST);
    NX_CHECK(nx_ipc_client_call("/tmp/nx-ipc-path-missing.sock", nullptr, &response, 20) ==
             NX_IPC_ERR_BAD_REQUEST);
    NX_CHECK(nx_ipc_client_call("/tmp/nx-ipc-path-missing.sock", &request, nullptr, 20) ==
             NX_IPC_ERR_BAD_REQUEST);
    NX_CHECK(nx_ipc_client_call("/tmp/nx-ipc-path-missing.sock", &request, &response, 0) ==
             NX_IPC_ERR_BAD_REQUEST);
}

int main(void)
{
    test_socket_path_bound_is_enforced();
    test_response_frame_stays_single_line();
    test_request_frame_rejects_framing_breaks();
    test_client_argument_validation();
    return nx_test_result();
}
