#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <nx/ipc.h>

#include "test_util.h"

static void test_request_roundtrip(void)
{
    nx_ipc_request req = {.op = NX_IPC_OP_START, .unit = "demo", .timeout_ms = 15000};
    char line[NX_IPC_MAX_LINE];
    const int written = nx_ipc_format_request(&req, line, sizeof(line));
    NX_CHECK(written > 0);
    NX_CHECK_STR(line, "NXIP/1 start demo 15000\n");

    nx_ipc_request parsed;
    NX_CHECK(nx_ipc_parse_request(line, (size_t)written, &parsed) == NX_IPC_OK);
    NX_CHECK(parsed.op == NX_IPC_OP_START);
    NX_CHECK_STR(parsed.unit, "demo");
    NX_CHECK(parsed.timeout_ms == 15000);
    NX_CHECK(nx_ipc_parse_request("\n", 1, &parsed) == NX_IPC_ERR_BAD_REQUEST);
    NX_CHECK(nx_ipc_parse_request("NXIP/1 ping - 1\n", strlen("NXIP/1 ping - 1\n"), &parsed) == NX_IPC_OK);
    NX_CHECK(parsed.unit[0] == '\0');
}

static void test_request_rejects(void)
{
    nx_ipc_request parsed;
    const char *cases[] = {
        "NXIP/0 start demo 10\n",
        "NXIP/1 unknown demo 10\n",
        "NXIP/1 start - 10\n",
        "NXIP/1 start demo -1\n",
        "NXIP/1 start demo 60001\n",
        "NXIP/1 start demo ten\n",
        "NXIP/1 status demo 10 extra\n",
        "NXIP/1 status ../demo 10\n",
        "NXIP/1 status demo 10\n",
        "NXIP/1 reload - 10\n",
        "NXIP/1 reload demo 10\n",
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        const size_t length = strlen(cases[i]);
        const nx_ipc_code code = nx_ipc_parse_request(cases[i], length, &parsed);
        if (i == 8 || i == 10) {
            NX_CHECK(code == NX_IPC_OK);
            if (i == 10) {
                NX_CHECK(parsed.op == NX_IPC_OP_RELOAD);
                NX_CHECK_STR(parsed.unit, "demo");
            }
        } else {
            NX_CHECK(code == NX_IPC_ERR_BAD_REQUEST);
        }
    }

    char large[NX_IPC_MAX_LINE + 1];
    memset(large, 'a', sizeof(large));
    NX_CHECK(nx_ipc_parse_request(large, sizeof(large), &parsed) == NX_IPC_ERR_BAD_REQUEST);
    NX_CHECK(nx_ipc_format_request(nullptr, large, sizeof(large)) == -1);
}

static void test_request_failure_is_atomic(void)
{
    nx_ipc_request parsed;
    memset(&parsed, 0xA5, sizeof parsed);
    const nx_ipc_request before = parsed;
    static const char malformed[] = "NXIP/1 start changed-unit 500 trailing\n";
    NX_CHECK(nx_ipc_parse_request(malformed, sizeof malformed - 1, &parsed) ==
             NX_IPC_ERR_BAD_REQUEST);
    NX_CHECK(memcmp(&parsed, &before, sizeof parsed) == 0);

    static const char invalid_unit[] = "NXIP/1 start ../escape 500\n";
    NX_CHECK(nx_ipc_parse_request(invalid_unit, sizeof invalid_unit - 1, &parsed) ==
             NX_IPC_ERR_BAD_REQUEST);
    NX_CHECK(memcmp(&parsed, &before, sizeof parsed) == 0);

    static const char valid[] = "NXIP/1 status demo 500\n";
    NX_CHECK(nx_ipc_parse_request(valid, sizeof valid - 1, &parsed) == NX_IPC_OK);
    NX_CHECK(parsed.op == NX_IPC_OP_STATUS);
    NX_CHECK_STR(parsed.unit, "demo");
    NX_CHECK(parsed.timeout_ms == 500);
}

static void test_request_length_and_integer_boundaries(void)
{
    nx_ipc_request parsed;
    static const char overflow_timeout[] = "NXIP/1 start demo 999999999999999999999999999999\n";
    NX_CHECK(nx_ipc_parse_request(overflow_timeout, sizeof overflow_timeout - 1, &parsed) ==
             NX_IPC_ERR_BAD_REQUEST);

    static const char embedded_nul[] = {
        'N','X','I','P','/','1',' ','p','i','n','g',' ','-',' ','1','\0',
        ' ','s','t','a','r','t',' ','d','e','m','o',' ','1','\n'
    };
    NX_CHECK(nx_ipc_parse_request(embedded_nul, sizeof embedded_nul, &parsed) ==
             NX_IPC_ERR_BAD_REQUEST);

    static const char zero_timeout[] = "NXIP/1 start demo 0\n";
    NX_CHECK(nx_ipc_parse_request(zero_timeout, sizeof zero_timeout - 1, &parsed) == NX_IPC_OK);
    NX_CHECK(parsed.timeout_ms == 0);

    static const char max_timeout[] = "NXIP/1 start demo 60000\n";
    NX_CHECK(nx_ipc_parse_request(max_timeout, sizeof max_timeout - 1, &parsed) == NX_IPC_OK);
    NX_CHECK(parsed.timeout_ms == 60000);
}

static void test_response_roundtrip(void)
{
    nx_ipc_response resp = {.code = NX_IPC_OK, .payload = "name=demo state=RUNNING"};
    char line[NX_IPC_MAX_LINE];
    const int written = nx_ipc_format_response(&resp, line, sizeof(line));
    NX_CHECK(written > 0);
    NX_CHECK_STR(line, "NXIP/1 OK name=demo state=RUNNING\n");

    nx_ipc_response parsed;
    NX_CHECK(nx_ipc_parse_response(line, (size_t)written, &parsed) == NX_IPC_OK);
    NX_CHECK(parsed.code == NX_IPC_OK);
    NX_CHECK_STR(parsed.payload, "name=demo state=RUNNING");
    NX_CHECK(parsed.message[0] == '\0');

    resp.code = NX_IPC_ERR_MANAGER;
    (void)strcpy(resp.message, "start failed");
    const int error_written = nx_ipc_format_response(&resp, line, sizeof(line));
    NX_CHECK(nx_ipc_parse_response(line, (size_t)error_written, &parsed) == NX_IPC_OK);
    NX_CHECK(parsed.code == NX_IPC_ERR_MANAGER);
    NX_CHECK_STR(parsed.message, "start failed");
    NX_CHECK(parsed.payload[0] == '\0');
}

static void test_request_response_correlation_ids(void)
{
    nx_ipc_request req = {
        .op = NX_IPC_OP_STOP,
        .unit = "demo",
        .timeout_ms = 250,
        .request_id = UINT64_C(0x123456789abcdef0),
    };
    char line[NX_IPC_MAX_LINE];
    const int written = nx_ipc_format_request(&req, line, sizeof(line));
    NX_CHECK(written > 0);
    NX_CHECK(strstr(line, " id=1311768467463790320\n") != nullptr);

    nx_ipc_request parsed;
    NX_CHECK(nx_ipc_parse_request(line, (size_t)written, &parsed) == NX_IPC_OK);
    NX_CHECK(parsed.request_id == req.request_id);

    static const char bad_empty[] = "NXIP/1 ping - 1 id=\n";
    static const char bad_suffix[] = "NXIP/1 ping - 1 id=12x\n";
    static const char overflow[] = "NXIP/1 ping - 1 id=18446744073709551616\n";
    NX_CHECK(nx_ipc_parse_request(bad_empty, sizeof bad_empty - 1, &parsed) ==
             NX_IPC_ERR_BAD_REQUEST);
    NX_CHECK(nx_ipc_parse_request(bad_suffix, sizeof bad_suffix - 1, &parsed) ==
             NX_IPC_ERR_BAD_REQUEST);
    NX_CHECK(nx_ipc_parse_request(overflow, sizeof overflow - 1, &parsed) ==
             NX_IPC_ERR_BAD_REQUEST);

    nx_ipc_response response = {
        .code = NX_IPC_ERR_MANAGER,
        .message = "stop failed",
        .request_id = req.request_id,
    };
    const int response_length = nx_ipc_format_response(&response, line, sizeof(line));
    NX_CHECK(response_length > 0);
    NX_CHECK_STR(line, "NXIP/1 id=1311768467463790320 ERR 5 stop failed\n");
    nx_ipc_response parsed_response;
    NX_CHECK(nx_ipc_parse_response(line, (size_t)response_length, &parsed_response) ==
             NX_IPC_OK);
    NX_CHECK(parsed_response.request_id == req.request_id);
    NX_CHECK(parsed_response.code == NX_IPC_ERR_MANAGER);
    NX_CHECK_STR(parsed_response.message, "stop failed");

    response.code = NX_IPC_OK;
    response.payload[0] = '\0';
    (void)snprintf(response.payload, sizeof response.payload, "state=RUNNING");
    const int ok_length = nx_ipc_format_response(&response, line, sizeof(line));
    NX_CHECK(nx_ipc_parse_response(line, (size_t)ok_length, &parsed_response) == NX_IPC_OK);
    NX_CHECK(parsed_response.request_id == req.request_id);
    NX_CHECK_STR(parsed_response.payload, "state=RUNNING");
}

static void test_trace_flag_requires_exact_one(void)
{
    NX_CHECK(!nx_ipc_trace_enabled());
    NX_CHECK(setenv("NX_IPC_TRACE", "0", 1) == 0);
    NX_CHECK(!nx_ipc_trace_enabled());
    NX_CHECK(setenv("NX_IPC_TRACE", "yes", 1) == 0);
    NX_CHECK(!nx_ipc_trace_enabled());
    NX_CHECK(setenv("NX_IPC_TRACE", "1", 1) == 0);
    NX_CHECK(nx_ipc_trace_enabled());
    NX_CHECK(unsetenv("NX_IPC_TRACE") == 0);
    NX_CHECK(!nx_ipc_trace_enabled());
}

static void test_response_rejects(void)
{
    nx_ipc_response parsed;
    NX_CHECK(nx_ipc_parse_response("NXIP/1 WHAT\n", strlen("NXIP/1 WHAT\n"), &parsed) == NX_IPC_ERR_PROTOCOL);
    NX_CHECK(nx_ipc_parse_response("NXIP/1 OK\n", strlen("NXIP/1 OK\n"), &parsed) == NX_IPC_OK);
    NX_CHECK(nx_ipc_parse_response("NXIP/1 ERR message\n", strlen("NXIP/1 ERR message\n"), &parsed) == NX_IPC_ERR_PROTOCOL);
    NX_CHECK(nx_ipc_parse_response("", 0, &parsed) == NX_IPC_ERR_PROTOCOL);

    static const char embedded_nul[] = {
        'N','X','I','P','/','1',' ','O','K','\0',' ','a','d','d','i','t','i','o','n','a','l','\n'
    };
    NX_CHECK(nx_ipc_parse_response(embedded_nul, sizeof embedded_nul, &parsed) ==
             NX_IPC_ERR_PROTOCOL);
}


/* Response parsing is a trust boundary: a valid prefix must not turn a
 * truncated field or a second frame into a successful response. */
static void test_response_rejects_truncation_and_trailing_frames(void)
{
    nx_ipc_response parsed;
    char frame[NX_IPC_MAX_LINE];

    int prefix = snprintf(frame, sizeof frame, "NXIP/1 OK ");
    NX_CHECK(prefix > 0);
    memset(frame + prefix, 'p', NX_IPC_PAYLOAD_MAX - 1);
    frame[prefix + NX_IPC_PAYLOAD_MAX - 1] = '\n';
    size_t length = (size_t)prefix + NX_IPC_PAYLOAD_MAX;
    NX_CHECK(nx_ipc_parse_response(frame, length, &parsed) == NX_IPC_OK);
    NX_CHECK(strlen(parsed.payload) == NX_IPC_PAYLOAD_MAX - 1);

    memset(frame + prefix, 'p', NX_IPC_PAYLOAD_MAX);
    frame[prefix + NX_IPC_PAYLOAD_MAX] = '\n';
    length = (size_t)prefix + NX_IPC_PAYLOAD_MAX + 1;
    NX_CHECK(nx_ipc_parse_response(frame, length, &parsed) == NX_IPC_ERR_PROTOCOL);

    prefix = snprintf(frame, sizeof frame, "NXIP/1 ERR %d ",
                      (int)NX_IPC_ERR_MANAGER);
    NX_CHECK(prefix > 0);
    memset(frame + prefix, 'm', NX_IPC_MESSAGE_MAX - 1);
    frame[prefix + NX_IPC_MESSAGE_MAX - 1] = '\n';
    length = (size_t)prefix + NX_IPC_MESSAGE_MAX;
    NX_CHECK(nx_ipc_parse_response(frame, length, &parsed) == NX_IPC_OK);
    NX_CHECK(strlen(parsed.message) == NX_IPC_MESSAGE_MAX - 1);

    memset(frame + prefix, 'm', NX_IPC_MESSAGE_MAX);
    frame[prefix + NX_IPC_MESSAGE_MAX] = '\n';
    length = (size_t)prefix + NX_IPC_MESSAGE_MAX + 1;
    NX_CHECK(nx_ipc_parse_response(frame, length, &parsed) == NX_IPC_ERR_PROTOCOL);

    NX_CHECK(nx_ipc_parse_response("NXIP/1 OK first\ntrailing",
                                   strlen("NXIP/1 OK first\ntrailing"), &parsed) ==
             NX_IPC_ERR_PROTOCOL);
    NX_CHECK(nx_ipc_parse_response("NXIP/1 OK first\nNXIP/1 OK second\n",
                                   strlen("NXIP/1 OK first\nNXIP/1 OK second\n"), &parsed) ==
             NX_IPC_ERR_PROTOCOL);
    NX_CHECK(nx_ipc_parse_response("NXIP/1 ERR 5 failed\r\nextra",
                                   strlen("NXIP/1 ERR 5 failed\r\nextra"), &parsed) ==
             NX_IPC_ERR_PROTOCOL);
}

static void test_names(void)
{
    NX_CHECK_STR(nx_ipc_op_name(NX_IPC_OP_DAEMON_RELOAD), "daemon-reload");
    NX_CHECK_STR(nx_ipc_code_name(NX_IPC_ERR_TIMEOUT), "TIMEOUT");
}

int main(void)
{
    test_request_roundtrip();
    test_request_rejects();
    test_request_length_and_integer_boundaries();
    test_request_failure_is_atomic();
    test_response_roundtrip();
    test_request_response_correlation_ids();
    test_trace_flag_requires_exact_one();
    test_response_rejects();
    test_response_rejects_truncation_and_trailing_frames();
    test_names();
    return nx_test_result();
}
