#include <stdint.h>
#include <string.h>

#include <nx/activation.h>

#include "test_util.h"

static nx_activation_request request(nx_activation_source source, const char *unit,
                                     uint64_t trigger, uint64_t deadline)
{
    nx_activation_request req = {
        .source = source,
        .trigger_id = trigger,
        .deadline_ms = deadline,
    };
    (void)snprintf(req.unit, sizeof req.unit, "%s", unit);
    return req;
}

int main(void)
{
    nx_activation_scheduler scheduler;
    nx_activation_scheduler_init(&scheduler);
    NX_CHECK(nx_activation_pending(&scheduler) == 0);
    NX_CHECK(nx_activation_scheduler_valid(&scheduler));

    uint64_t token = 0;
    nx_activation_request manual = request(NX_ACTIVATION_MANUAL, "demo", 0, 0);
    NX_CHECK(nx_activation_submit(&scheduler, &manual, &token) == NX_ACTIVATION_READY);
    NX_CHECK(token != 0);
    const uint64_t first_token = token;
    NX_CHECK(nx_activation_submit(&scheduler, &manual, &token) == NX_ACTIVATION_COALESCED);
    NX_CHECK(token == first_token);
    NX_CHECK(nx_activation_pending(&scheduler) == 1);

    nx_activation_request dependency = request(NX_ACTIVATION_DEPENDENCY, "dep", 7, 0);
    NX_CHECK(nx_activation_submit(&scheduler, &dependency, &token) == NX_ACTIVATION_READY);
    nx_activation_request out;
    NX_CHECK(nx_activation_take(&scheduler, 0, &out, &token) == NX_ACTIVATION_READY);
    NX_CHECK_STR(out.unit, "dep");
    NX_CHECK(nx_activation_pending(&scheduler) == 1);

    nx_activation_request timer = request(NX_ACTIVATION_TIMER, "timer", 9, 1000);
    timer.repeat_ms = 500;
    NX_CHECK(nx_activation_submit(&scheduler, &timer, &token) == NX_ACTIVATION_READY);
    NX_CHECK(nx_activation_take(&scheduler, 999, &out, &token) == NX_ACTIVATION_READY);
    NX_CHECK_STR(out.unit, "demo");
    NX_CHECK(nx_activation_take(&scheduler, 999, &out, &token) == NX_ACTIVATION_NONE);
    NX_CHECK(nx_activation_pending(&scheduler) == 1);
    NX_CHECK(nx_activation_take(&scheduler, 1000, &out, &token) == NX_ACTIVATION_READY);
    NX_CHECK_STR(out.unit, "timer");
    NX_CHECK(out.repeat_ms == 500);
    NX_CHECK(nx_activation_pending(&scheduler) == 0);

    nx_activation_request socket1 = request(NX_ACTIVATION_SOCKET, "svc", 11, 0);
    nx_activation_request socket2 = request(NX_ACTIVATION_SOCKET, "svc", 12, 0);
    NX_CHECK(nx_activation_submit(&scheduler, &socket1, &token) == NX_ACTIVATION_READY);
    NX_CHECK(nx_activation_submit(&scheduler, &socket2, &token) == NX_ACTIVATION_READY);
    NX_CHECK(nx_activation_pending(&scheduler) == 2);
    NX_CHECK(nx_activation_submit(&scheduler, &socket1, &token) == NX_ACTIVATION_COALESCED);

    nx_activation_scheduler priorities;
    nx_activation_scheduler_init(&priorities);
    nx_activation_request dep = request(NX_ACTIVATION_DEPENDENCY, "prio", 1, 0);
    nx_activation_request sock = request(NX_ACTIVATION_SOCKET, "prio", 2, 0);
    nx_activation_request man = request(NX_ACTIVATION_MANUAL, "prio", 3, 0);
    nx_activation_request tim = request(NX_ACTIVATION_TIMER, "prio", 4, 0);
    NX_CHECK(nx_activation_submit(&priorities, &dep, &token) == NX_ACTIVATION_READY);
    NX_CHECK(nx_activation_submit(&priorities, &sock, &token) == NX_ACTIVATION_READY);
    NX_CHECK(nx_activation_submit(&priorities, &man, &token) == NX_ACTIVATION_READY);
    NX_CHECK(nx_activation_submit(&priorities, &tim, &token) == NX_ACTIVATION_READY);
    NX_CHECK(nx_activation_take(&priorities, 0, &out, &token) == NX_ACTIVATION_READY);
    NX_CHECK(out.source == NX_ACTIVATION_DEPENDENCY);
    NX_CHECK(nx_activation_take(&priorities, 0, &out, &token) == NX_ACTIVATION_READY);
    NX_CHECK(out.source == NX_ACTIVATION_SOCKET);
    NX_CHECK(nx_activation_take(&priorities, 0, &out, &token) == NX_ACTIVATION_READY);
    NX_CHECK(out.source == NX_ACTIVATION_MANUAL);
    NX_CHECK(nx_activation_take(&priorities, 0, &out, &token) == NX_ACTIVATION_READY);
    NX_CHECK(out.source == NX_ACTIVATION_TIMER);

    nx_activation_scheduler full;
    nx_activation_scheduler_init(&full);
    for (unsigned i = 0; i < NX_ACTIVATION_CAP; ++i) {
        char name[16];
        (void)snprintf(name, sizeof name, "u%u", i);
        nx_activation_request item = request(NX_ACTIVATION_MANUAL, name, 0, 0);
        NX_CHECK(nx_activation_submit(&full, &item, &token) == NX_ACTIVATION_READY);
    }
    NX_CHECK(nx_activation_submit(&full, &manual, &token) == NX_ACTIVATION_FULL);
    NX_CHECK(nx_activation_pending(&full) == NX_ACTIVATION_CAP);

    nx_activation_scheduler drained;
    nx_activation_scheduler_init(&drained);
    drained.next_token = UINT64_MAX;
    NX_CHECK(nx_activation_submit(&drained, &manual, &token) == NX_ACTIVATION_EXHAUSTED);
    NX_CHECK(nx_activation_pending(&drained) == 0);

    nx_activation_request bad = manual;
    bad.repeat_ms = 10;
    NX_CHECK(nx_activation_submit(&scheduler, &bad, &token) == NX_ACTIVATION_INVALID);
    bad = manual;
    bad.unit[0] = '\0';
    NX_CHECK(nx_activation_submit(&scheduler, &bad, &token) == NX_ACTIVATION_INVALID);
    NX_CHECK(nx_activation_take(nullptr, 0, &out, &token) == NX_ACTIVATION_INVALID);
    NX_CHECK(nx_activation_scheduler_valid(&scheduler));
    return nx_test_result();
}
