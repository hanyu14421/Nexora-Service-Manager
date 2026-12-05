#define _POSIX_C_SOURCE 200809L

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <nx/ipc.h>

static bool nx_next_token(const char **cursor, char *dst, size_t cap)
{
    while (**cursor == ' ' || **cursor == '\t') {
        (*cursor)++;
    }
    if (**cursor == '\0' || **cursor == '\n' || **cursor == '\r') {
        return false;
    }
    size_t used = 0;
    while (**cursor != '\0' && **cursor != ' ' && **cursor != '\t' &&
           **cursor != '\n' && **cursor != '\r') {
        if (used + 1 >= cap) {
            return false;
        }
        dst[used++] = **cursor;
        (*cursor)++;
    }
    dst[used] = '\0';
    return used > 0;
}

static bool nx_unit_charset_ok(const char *unit)
{
    if (unit[0] == '\0') {
        return false;
    }
    for (const char *p = unit; *p != '\0'; ++p) {
        const char c = *p;
        const bool allowed = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                             (c >= '0' && c <= '9') || c == '_' || c == '-' ||
                             c == '.' || c == ':' || c == '@';
        if (!allowed) {
            return false;
        }
    }
    return true;
}

static bool nx_parse_op(const char *token, nx_ipc_op *op)
{
    if (strcmp(token, "ping") == 0) {
        *op = NX_IPC_OP_PING;
    } else if (strcmp(token, "version") == 0) {
        *op = NX_IPC_OP_VERSION;
    } else if (strcmp(token, "status") == 0) {
        *op = NX_IPC_OP_STATUS;
    } else if (strcmp(token, "start") == 0) {
        *op = NX_IPC_OP_START;
    } else if (strcmp(token, "stop") == 0) {
        *op = NX_IPC_OP_STOP;
    } else if (strcmp(token, "restart") == 0) {
        *op = NX_IPC_OP_RESTART;
    } else if (strcmp(token, "reload") == 0) {
        *op = NX_IPC_OP_RELOAD;
    } else if (strcmp(token, "list") == 0) {
        *op = NX_IPC_OP_LIST;
    } else if (strcmp(token, "reset") == 0) {
        *op = NX_IPC_OP_RESET;
    } else if (strcmp(token, "daemon-reload") == 0) {
        *op = NX_IPC_OP_DAEMON_RELOAD;
    } else if (strcmp(token, "inspect") == 0) {
        *op = NX_IPC_OP_INSPECT;
    } else if (strcmp(token, "failures") == 0) {
        *op = NX_IPC_OP_FAILURES;
    } else if (strcmp(token, "try-restart") == 0) {
        *op = NX_IPC_OP_TRY_RESTART;
    } else if (strcmp(token, "dependencies") == 0) {
        *op = NX_IPC_OP_DEPENDENCIES;
    } else if (strcmp(token, "enable") == 0) {
        *op = NX_IPC_OP_ENABLE;
    } else if (strcmp(token, "disable") == 0) {
        *op = NX_IPC_OP_DISABLE;
    } else if (strcmp(token, "is-enabled") == 0) {
        *op = NX_IPC_OP_IS_ENABLED;
    } else if (strcmp(token, "capabilities") == 0) {
        *op = NX_IPC_OP_CAPABILITIES;
    } else {
        return false;
    }
    return true;
}

static bool nx_parse_request_id(const char *token, uint64_t *out)
{
    if (token == nullptr || out == nullptr || strncmp(token, "id=", 3) != 0) {
        return false;
    }
    const char *p = token + 3;
    if (*p == '\0') {
        return false;
    }
    uint64_t value = 0;
    for (; *p != '\0'; ++p) {
        if (*p < '0' || *p > '9') {
            return false;
        }
        const uint64_t digit = (uint64_t)(*p - '0');
        if (value > (UINT64_MAX - digit) / 10u) {
            return false;
        }
        value = value * 10u + digit;
    }
    *out = value;
    return true;
}

static bool nx_parse_timeout(const char *token, int32_t *out)
{
    int32_t value = 0;
    size_t digits = 0;
    for (const char *p = token; *p != '\0'; ++p) {
        if (*p < '0' || *p > '9') {
            return false;
        }
        const int digit = *p - '0';
        /* Check before multiplying: a long token must fail as a value error,
         * not overflow signed int on the way to the cap (UB). */
        if (value > (NX_IPC_MAX_TIMEOUT_MS - digit) / 10) {
            return false;
        }
        value = value * 10 + digit;
        digits++;
    }
    if (digits == 0) {
        return false;
    }
    *out = value;
    return true;
}

/* 帧内文本必须是单行：控制字符来自上层错误串时必须被压平成空格 */
static void nx_copy_sanitized(const void *src, size_t src_cap, char *dst, size_t dst_cap)
{
    const char *text = src;
    size_t limit = src_cap;
    for (size_t i = 0; i < src_cap; ++i) {
        if (text[i] == '\0') {
            limit = i;
            break;
        }
    }
    size_t used = 0;
    for (size_t i = 0; i < limit && used + 1 < dst_cap; ++i) {
        const unsigned char c = (unsigned char)text[i];
        dst[used++] = (c < 0x20 || c == 0x7f) ? ' ' : (char)c;
    }
    dst[used] = '\0';
}

static bool nx_field_framing_ok(const char *value, size_t cap)
{
    for (size_t i = 0; i < cap; ++i) {
        const unsigned char c = (unsigned char)value[i];
        if (c == '\0') {
            return true;
        }
        if (c <= 0x20 || c == 0x7f) {
            return false;
        }
    }
    return true;
}

bool nx_ipc_trace_enabled(void)
{
    const char *value = getenv("NX_IPC_TRACE");
    return value != nullptr && strcmp(value, "1") == 0;
}

int nx_ipc_format_request(const nx_ipc_request *req, char *out, size_t cap)
{
    if (req == nullptr || out == nullptr || cap == 0) {
        return -1;
    }
    if (!nx_field_framing_ok(req->unit, sizeof req->unit)) {
        return -1;
    }
    /* Refuse invalid operations and out-of-range timeouts at the producer:
     * letting "<invalid>" reach the server only turns a caller bug into a
     * generic bad-request error. */
    if (strcmp(nx_ipc_op_name(req->op), "<invalid>") == 0 ||
        req->timeout_ms < 0 || req->timeout_ms > NX_IPC_MAX_TIMEOUT_MS) {
        return -1;
    }
    const char *unit = req->unit[0] != '\0' ? req->unit : "-";
    const int written = req->request_id != 0
                            ? snprintf(out, cap, "%s %s %s %d id=%llu\n",
                                       NX_IPC_VERSION_TOKEN, nx_ipc_op_name(req->op), unit,
                                       (int)req->timeout_ms,
                                       (unsigned long long)req->request_id)
                            : snprintf(out, cap, "%s %s %s %d\n", NX_IPC_VERSION_TOKEN,
                                       nx_ipc_op_name(req->op), unit,
                                       (int)req->timeout_ms);
    if (written < 0 || (size_t)written >= cap) {
        return -1;
    }
    return written;
}

nx_ipc_code nx_ipc_parse_request(const char *line, size_t length, nx_ipc_request *out)
{
    if (line == nullptr || out == nullptr || length == 0 || length >= NX_IPC_MAX_LINE) {
        return NX_IPC_ERR_BAD_REQUEST;
    }
    if (memchr(line, '\0', length) != nullptr) {
        return NX_IPC_ERR_BAD_REQUEST;
    }

    char buffer[NX_IPC_MAX_LINE];
    memcpy(buffer, line, length);
    buffer[length] = '\0';

    const char *cursor = buffer;
    char token[NX_IPC_UNIT_MAX];
    nx_ipc_request parsed = {0};

    if (!nx_next_token(&cursor, token, sizeof token) ||
        strcmp(token, NX_IPC_VERSION_TOKEN) != 0) {
        return NX_IPC_ERR_BAD_REQUEST;
    }

    if (!nx_next_token(&cursor, token, sizeof token) || !nx_parse_op(token, &parsed.op)) {
        return NX_IPC_ERR_BAD_REQUEST;
    }

    if (!nx_next_token(&cursor, parsed.unit, sizeof parsed.unit)) {
        return NX_IPC_ERR_BAD_REQUEST;
    }
    if (strcmp(parsed.unit, "-") == 0) {
        parsed.unit[0] = '\0';
    }

    const bool unit_required = parsed.op == NX_IPC_OP_START || parsed.op == NX_IPC_OP_STOP ||
                              parsed.op == NX_IPC_OP_RESTART || parsed.op == NX_IPC_OP_RELOAD ||
                              parsed.op == NX_IPC_OP_RESET || parsed.op == NX_IPC_OP_INSPECT ||
                              parsed.op == NX_IPC_OP_TRY_RESTART || parsed.op == NX_IPC_OP_DEPENDENCIES ||
                              parsed.op == NX_IPC_OP_ENABLE || parsed.op == NX_IPC_OP_DISABLE ||
                              parsed.op == NX_IPC_OP_IS_ENABLED;
    if (parsed.unit[0] == '\0') {
        if (unit_required) {
            return NX_IPC_ERR_BAD_REQUEST;
        }
    } else if (!nx_unit_charset_ok(parsed.unit)) {
        return NX_IPC_ERR_BAD_REQUEST;
    }

    if (!nx_next_token(&cursor, token, sizeof token) ||
        !nx_parse_timeout(token, &parsed.timeout_ms)) {
        return NX_IPC_ERR_BAD_REQUEST;
    }

    while (*cursor == ' ' || *cursor == '\t') {
        cursor++;
    }
    if (*cursor != '\0' && *cursor != '\n' && *cursor != '\r') {
        char id_token[32];
        if (!nx_next_token(&cursor, id_token, sizeof id_token) ||
            !nx_parse_request_id(id_token, &parsed.request_id)) {
            return NX_IPC_ERR_BAD_REQUEST;
        }
    }

    while (*cursor == ' ' || *cursor == '\t' || *cursor == '\n' || *cursor == '\r') {
        cursor++;
    }
    if (*cursor != '\0') {
        return NX_IPC_ERR_BAD_REQUEST;
    }

    *out = parsed;
    return NX_IPC_OK;
}

int nx_ipc_format_response(const nx_ipc_response *resp, char *out, size_t cap)
{
    if (resp == nullptr || out == nullptr || cap == 0) {
        return -1;
    }
    char message[NX_IPC_MESSAGE_MAX];
    char payload[NX_IPC_PAYLOAD_MAX];
    nx_copy_sanitized(resp->message, sizeof resp->message, message, sizeof message);
    nx_copy_sanitized(resp->payload, sizeof resp->payload, payload, sizeof payload);
    int written = 0;
    if (resp->request_id != 0) {
        if (resp->code == NX_IPC_OK) {
            written = snprintf(out, cap, "%s id=%llu OK %s\n", NX_IPC_VERSION_TOKEN,
                               (unsigned long long)resp->request_id, payload);
        } else {
            written = snprintf(out, cap, "%s id=%llu ERR %d %s\n", NX_IPC_VERSION_TOKEN,
                               (unsigned long long)resp->request_id, (int)resp->code,
                               message);
        }
    } else if (resp->code == NX_IPC_OK) {
        written = snprintf(out, cap, "%s OK %s\n", NX_IPC_VERSION_TOKEN, payload);
    } else {
        written = snprintf(out, cap, "%s ERR %d %s\n", NX_IPC_VERSION_TOKEN,
                           (int)resp->code, message);
    }
    if (written < 0 || (size_t)written >= cap) {
        return -1;
    }
    return written;
}

/* A response is exactly one line. Accept LF or CRLF as its terminator, and
 * reject any byte after it: trailing data may be a second frame or injection. */
static bool nx_response_line_end(const char *cursor)
{
    if (*cursor == '\r') {
        cursor++;
    }
    if (*cursor != '\n') {
        return false;
    }
    return cursor[1] == '\0';
}

nx_ipc_code nx_ipc_parse_response(const char *line, size_t length, nx_ipc_response *out)
{
    if (line == nullptr || out == nullptr || length == 0 || length >= NX_IPC_MAX_LINE) {
        return NX_IPC_ERR_PROTOCOL;
    }
    if (memchr(line, '\0', length) != nullptr) {
        return NX_IPC_ERR_PROTOCOL;
    }

    char buffer[NX_IPC_MAX_LINE];
    memcpy(buffer, line, length);
    buffer[length] = '\0';

    const char *cursor = buffer;
    char token[NX_IPC_UNIT_MAX];

    if (!nx_next_token(&cursor, token, sizeof token) ||
        strcmp(token, NX_IPC_VERSION_TOKEN) != 0) {
        return NX_IPC_ERR_PROTOCOL;
    }

    if (!nx_next_token(&cursor, token, sizeof token)) {
        return NX_IPC_ERR_PROTOCOL;
    }

    uint64_t request_id = 0;
    if (strncmp(token, "id=", 3) == 0) {
        if (!nx_parse_request_id(token, &request_id) ||
            !nx_next_token(&cursor, token, sizeof token)) {
            return NX_IPC_ERR_PROTOCOL;
        }
    }

    char payload[NX_IPC_PAYLOAD_MAX] = {0};
    char message[NX_IPC_MESSAGE_MAX] = {0};

    if (strcmp(token, "OK") == 0) {
        while (*cursor == ' ' || *cursor == '\t') {
            cursor++;
        }
        size_t used = 0;
        while (*cursor != '\0' && *cursor != '\n' && *cursor != '\r') {
            if (used + 1 >= sizeof payload) {
                return NX_IPC_ERR_PROTOCOL;
            }
            payload[used++] = *cursor++;
        }
        payload[used] = '\0';
        if (!nx_response_line_end(cursor)) {
            return NX_IPC_ERR_PROTOCOL;
        }
        out->code = NX_IPC_OK;
        (void)memcpy(out->payload, payload, used + 1);
        out->message[0] = '\0';
        out->request_id = request_id;
        return NX_IPC_OK;
    }

    if (strcmp(token, "ERR") != 0) {
        return NX_IPC_ERR_PROTOCOL;
    }

    int32_t code = 0;
    if (!nx_next_token(&cursor, token, sizeof token) || !nx_parse_timeout(token, &code) ||
        code == 0 || code > (int32_t)NX_IPC_ERR_BUSY) {
        return NX_IPC_ERR_PROTOCOL;
    }

    while (*cursor == ' ' || *cursor == '\t') {
        cursor++;
    }
    size_t used = 0;
    while (*cursor != '\0' && *cursor != '\n' && *cursor != '\r') {
        if (used + 1 >= sizeof message) {
            return NX_IPC_ERR_PROTOCOL;
        }
        message[used++] = *cursor++;
    }
    message[used] = '\0';
    if (!nx_response_line_end(cursor)) {
        return NX_IPC_ERR_PROTOCOL;
    }

    out->code = (nx_ipc_code)code;
    (void)memcpy(out->message, message, used + 1);
    out->payload[0] = '\0';
    out->request_id = request_id;
    return NX_IPC_OK;
}

static const char *const nx_op_names[] = {"ping", "version", "status", "start", "stop", "restart", "reload", "list", "reset", "daemon-reload", "inspect", "failures", "try-restart", "dependencies", "enable", "disable", "is-enabled", "capabilities"};

static const char *const nx_code_names[] = {
    "OK", "BAD_REQUEST", "UNSUPPORTED", "TIMEOUT", "PERMISSION",
    "MANAGER", "CONNECT", "PROTOCOL", "IO", "BUSY",
};

const char *nx_ipc_op_name(nx_ipc_op op)
{
    if ((int)op < 0 || (int)op >= (int)(sizeof(nx_op_names) / sizeof(nx_op_names[0]))) {
        return "<invalid>";
    }
    return nx_op_names[op];
}

const char *nx_ipc_code_name(nx_ipc_code code)
{
    if ((int)code < 0 || (int)code >= (int)(sizeof(nx_code_names) / sizeof(nx_code_names[0]))) {
        return "<invalid>";
    }
    return nx_code_names[code];
}
