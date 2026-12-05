#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <nx/operation_queue.h>

#include "test_util.h"

static nx_operation_request request(nx_operation_command command, const char *unit)
{
    nx_operation_request req = {.command = command};
    (void)snprintf(req.unit, sizeof req.unit, "%s", unit);
    return req;
}

int main(void)
{
    nx_operation_queue queue;
    nx_operation_queue_init(&queue);
    NX_CHECK(nx_operation_queue_pending(&queue) == 0);
    NX_CHECK(nx_operation_queue_valid(&queue));

    uint64_t token = 0;
    nx_operation_request start = request(NX_OPERATION_COMMAND_START, "alpha");
    NX_CHECK(nx_operation_queue_push(&queue, &start, &token) == NX_OPERATION_QUEUE_READY);
    NX_CHECK(token != 0);
    const uint64_t alpha_token = token;
    nx_operation_request stop = request(NX_OPERATION_COMMAND_STOP, "alpha");
    NX_CHECK(nx_operation_queue_push(&queue, &stop, &token) == NX_OPERATION_QUEUE_COALESCED);
    NX_CHECK(token == alpha_token);
    NX_CHECK(nx_operation_queue_pending(&queue) == 1);
    NX_CHECK(nx_operation_queue_contains(&queue, "alpha"));

    nx_operation_request beta = request(NX_OPERATION_COMMAND_STOP, "beta");
    NX_CHECK(nx_operation_queue_push(&queue, &beta, &token) == NX_OPERATION_QUEUE_READY);
    NX_CHECK(nx_operation_queue_pending(&queue) == 2);
    nx_operation_request out;
    NX_CHECK(nx_operation_queue_take(&queue, &out, &token) == NX_OPERATION_QUEUE_READY);
    NX_CHECK_STR(out.unit, "alpha");
    NX_CHECK(out.command == NX_OPERATION_COMMAND_STOP);
    NX_CHECK(nx_operation_queue_take(&queue, &out, &token) == NX_OPERATION_QUEUE_READY);
    NX_CHECK_STR(out.unit, "beta");
    NX_CHECK(nx_operation_queue_pending(&queue) == 0);
    NX_CHECK(nx_operation_queue_take(&queue, &out, &token) == NX_OPERATION_QUEUE_NONE);

    nx_operation_queue full;
    nx_operation_queue_init(&full);
    for (unsigned i = 0; i < NX_OPERATION_QUEUE_CAP; ++i) {
        char name[16];
        (void)snprintf(name, sizeof name, "u%u", i);
        nx_operation_request item = request(NX_OPERATION_COMMAND_STOP, name);
        NX_CHECK(nx_operation_queue_push(&full, &item, &token) == NX_OPERATION_QUEUE_READY);
    }
    NX_CHECK(nx_operation_queue_push(&full, &beta, &token) == NX_OPERATION_QUEUE_FULL);
    NX_CHECK(nx_operation_queue_pending(&full) == NX_OPERATION_QUEUE_CAP);

    nx_operation_queue exhausted;
    nx_operation_queue_init(&exhausted);
    exhausted.next_token = UINT64_MAX;
    NX_CHECK(nx_operation_queue_push(&exhausted, &beta, &token) ==
             NX_OPERATION_QUEUE_EXHAUSTED);
    NX_CHECK(nx_operation_queue_pending(&exhausted) == 0);

    nx_operation_request bad = start;
    bad.command = NX_OPERATION_COMMAND_COUNT;
    NX_CHECK(nx_operation_queue_push(&queue, &bad, &token) == NX_OPERATION_QUEUE_INVALID);
    bad = start;
    bad.unit[0] = '\0';
    NX_CHECK(nx_operation_queue_push(&queue, &bad, &token) == NX_OPERATION_QUEUE_INVALID);
    NX_CHECK(nx_operation_queue_take(nullptr, &out, &token) == NX_OPERATION_QUEUE_INVALID);
    NX_CHECK(nx_operation_queue_valid(&queue));
    NX_CHECK(strcmp(nx_operation_command_name(NX_OPERATION_COMMAND_RESTART), "restart") == 0);
    return nx_test_result();
}
