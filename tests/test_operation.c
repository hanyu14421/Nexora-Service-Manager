#include <string.h>

#include <nx/operation.h>

#include "test_util.h"

static void expect_sequence(nx_operation_kind kind, const nx_operation_phase *phases,
                            size_t count, uint64_t expected_generation,
                            uint64_t *generation_counter)
{
    nx_operation op;
    nx_operation_init(&op);
    NX_CHECK(nx_operation_is_terminal(&op));

    NX_CHECK(nx_operation_begin(&op, kind, generation_counter) == NX_STATUS_OK);
    NX_CHECK(op.kind == kind);
    NX_CHECK(op.generation == expected_generation);
    NX_CHECK(op.phase == phases[0]);
    NX_CHECK(!nx_operation_is_terminal(&op));

    for (size_t i = 1; i < count; ++i) {
        NX_CHECK(nx_operation_advance(&op, phases[i]) == NX_STATUS_OK);
        NX_CHECK(op.phase == phases[i]);
    }

    NX_CHECK(nx_operation_is_terminal(&op));
}

static void test_start_sequence(void)
{
    static const nx_operation_phase phases[] = {
        NX_PHASE_VALIDATE,
        NX_PHASE_WAIT_DEPS,
        NX_PHASE_PREPARE,
        NX_PHASE_EXEC_START,
        NX_PHASE_WAIT_READY,
        NX_PHASE_START_COMPLETE,
    };
    uint64_t generation = 0;
    expect_sequence(NX_OP_KIND_START, phases,
                    sizeof(phases) / sizeof(phases[0]), 1, &generation);
    NX_CHECK(generation == 1);
}

static void test_stop_sequence(void)
{
    static const nx_operation_phase phases[] = {
        NX_PHASE_QUIESCE,
        NX_PHASE_EXEC_STOP,
        NX_PHASE_SEND_TERM,
        NX_PHASE_WAIT_EXIT,
        NX_PHASE_SEND_KILL,
        NX_PHASE_REAP,
        NX_PHASE_RELEASE,
        NX_PHASE_STOP_COMPLETE,
    };
    uint64_t generation = 1;
    expect_sequence(NX_OP_KIND_STOP, phases,
                    sizeof(phases) / sizeof(phases[0]), 2, &generation);
    NX_CHECK(generation == 2);
}

static void test_reload_sequence_does_not_advance_generation(void)
{
    static const nx_operation_phase phases[] = {
        NX_PHASE_VALIDATE,
        NX_PHASE_RELOAD_EXEC,
        NX_PHASE_RELOAD_COMPLETE,
    };
    uint64_t generation = 9;
    expect_sequence(NX_OP_KIND_RELOAD, phases,
                    sizeof(phases) / sizeof(phases[0]), 9, &generation);
    NX_CHECK(generation == 9);
}

static void test_invalid_phase_transitions(void)
{
    nx_operation op;
    uint64_t generation = 0;
    nx_operation_init(&op);

    NX_CHECK(nx_operation_begin(&op, NX_OP_KIND_START, &generation) == NX_STATUS_OK);
    NX_CHECK(nx_operation_advance(&op, NX_PHASE_PREPARE) == NX_ERR_ILLEGAL_PHASE);
    NX_CHECK(op.phase == NX_PHASE_VALIDATE);
    NX_CHECK(nx_operation_advance(&op, NX_PHASE_WAIT_DEPS) == NX_STATUS_OK);
    NX_CHECK(nx_operation_advance(&op, NX_PHASE_VALIDATE) == NX_ERR_ILLEGAL_PHASE);
    NX_CHECK(op.phase == NX_PHASE_WAIT_DEPS);

    NX_CHECK(nx_operation_fail(&op) == NX_STATUS_OK);
    NX_CHECK(op.phase == NX_PHASE_FAILED);
    NX_CHECK(nx_operation_is_terminal(&op));
    NX_CHECK(nx_operation_advance(&op, NX_PHASE_PREPARE) == NX_ERR_ILLEGAL_PHASE);
    NX_CHECK(nx_operation_fail(&op) == NX_ERR_ILLEGAL_PHASE);
}

static void test_generation_validation(void)
{
    nx_operation op;
    uint64_t generation = 4;
    nx_operation_init(&op);

    NX_CHECK(nx_operation_begin(&op, NX_OP_KIND_START, &generation) == NX_STATUS_OK);
    NX_CHECK(generation == 5);
    NX_CHECK(nx_operation_charge(&op, 5) == NX_STATUS_OK);
    NX_CHECK(nx_operation_charge(&op, 4) == NX_ERR_STALE_GENERATION);
    NX_CHECK(nx_operation_charge(&op, 0) == NX_ERR_INVALID_ARGUMENT);
    NX_CHECK(nx_operation_charge(nullptr, 5) == NX_ERR_INVALID_ARGUMENT);
}

static void test_rejected_operation_changes_are_atomic(void)
{
    nx_operation op;
    uint64_t generation = 12;
    nx_operation_init(&op);
    NX_CHECK(nx_operation_begin(&op, NX_OP_KIND_START, &generation) == NX_STATUS_OK);

    const nx_operation before_invalid_advance = op;
    NX_CHECK(nx_operation_advance(&op, NX_PHASE_EXEC_START) == NX_ERR_ILLEGAL_PHASE);
    NX_CHECK(op.kind == before_invalid_advance.kind);
    NX_CHECK(op.phase == before_invalid_advance.phase);
    NX_CHECK(op.generation == before_invalid_advance.generation);

    const nx_operation before_stale_charge = op;
    NX_CHECK(nx_operation_charge(&op, generation - 1) == NX_ERR_STALE_GENERATION);
    NX_CHECK(op.kind == before_stale_charge.kind);
    NX_CHECK(op.phase == before_stale_charge.phase);
    NX_CHECK(op.generation == before_stale_charge.generation);

    const uint64_t counter_before_unsupported = generation;
    NX_CHECK(nx_operation_begin(&op, NX_OP_KIND_RESTART, &generation) == NX_ERR_UNSUPPORTED);
    NX_CHECK(generation == counter_before_unsupported);
    NX_CHECK(op.kind == before_stale_charge.kind);
    NX_CHECK(op.phase == before_stale_charge.phase);
    NX_CHECK(op.generation == before_stale_charge.generation);

    NX_CHECK(nx_operation_fail(&op) == NX_STATUS_OK);
    const nx_operation terminal = op;
    NX_CHECK(nx_operation_advance(&op, NX_PHASE_WAIT_DEPS) == NX_ERR_ILLEGAL_PHASE);
    NX_CHECK(op.kind == terminal.kind);
    NX_CHECK(op.phase == terminal.phase);
    NX_CHECK(op.generation == terminal.generation);
    NX_CHECK(nx_operation_fail(&op) == NX_ERR_ILLEGAL_PHASE);
    NX_CHECK(op.kind == terminal.kind);
    NX_CHECK(op.phase == terminal.phase);
    NX_CHECK(op.generation == terminal.generation);
}

static void test_generation_accounting_across_operations(void)
{
    nx_operation op;
    uint64_t generation = 0;
    nx_operation_init(&op);

    NX_CHECK(nx_operation_begin(&op, NX_OP_KIND_START, &generation) == NX_STATUS_OK);
    NX_CHECK(generation == 1);
    NX_CHECK(op.generation == 1);
    NX_CHECK(nx_operation_fail(&op) == NX_STATUS_OK);

    NX_CHECK(nx_operation_begin(&op, NX_OP_KIND_STOP, &generation) == NX_STATUS_OK);
    NX_CHECK(generation == 2);
    NX_CHECK(op.generation == 2);
    NX_CHECK(op.kind == NX_OP_KIND_STOP);

    static const nx_operation_phase stop_tail[] = {
        NX_PHASE_EXEC_STOP, NX_PHASE_SEND_TERM, NX_PHASE_WAIT_EXIT, NX_PHASE_SEND_KILL,
        NX_PHASE_REAP, NX_PHASE_RELEASE, NX_PHASE_STOP_COMPLETE,
    };
    for (size_t i = 0; i < sizeof stop_tail / sizeof stop_tail[0]; ++i) {
        NX_CHECK(nx_operation_advance(&op, stop_tail[i]) == NX_STATUS_OK);
    }
    NX_CHECK(nx_operation_is_terminal(&op));

    NX_CHECK(nx_operation_begin(&op, NX_OP_KIND_RELOAD, &generation) == NX_STATUS_OK);
    NX_CHECK(generation == 2);
    NX_CHECK(op.generation == 2);
    NX_CHECK(op.kind == NX_OP_KIND_RELOAD);
}


static void test_successful_terminal_operations_reject_late_failure(void)
{
    static const nx_operation_phase start_tail[] = {
        NX_PHASE_WAIT_DEPS, NX_PHASE_PREPARE, NX_PHASE_EXEC_START,
        NX_PHASE_WAIT_READY, NX_PHASE_START_COMPLETE,
    };
    static const nx_operation_phase stop_tail[] = {
        NX_PHASE_EXEC_STOP, NX_PHASE_SEND_TERM, NX_PHASE_WAIT_EXIT,
        NX_PHASE_SEND_KILL, NX_PHASE_REAP, NX_PHASE_RELEASE, NX_PHASE_STOP_COMPLETE,
    };

    nx_operation op;
    uint64_t generation = 0;
    nx_operation_init(&op);

    NX_CHECK(nx_operation_begin(&op, NX_OP_KIND_START, &generation) == NX_STATUS_OK);
    for (size_t i = 0; i < sizeof start_tail / sizeof start_tail[0]; ++i) {
        NX_CHECK(nx_operation_advance(&op, start_tail[i]) == NX_STATUS_OK);
    }
    const nx_operation start_complete = op;
    NX_CHECK(nx_operation_is_terminal(&op));
    NX_CHECK(nx_operation_fail(&op) == NX_ERR_ILLEGAL_PHASE);
    NX_CHECK(op.kind == start_complete.kind);
    NX_CHECK(op.phase == start_complete.phase);
    NX_CHECK(op.generation == start_complete.generation);

    NX_CHECK(nx_operation_begin(&op, NX_OP_KIND_STOP, &generation) == NX_STATUS_OK);
    for (size_t i = 0; i < sizeof stop_tail / sizeof stop_tail[0]; ++i) {
        NX_CHECK(nx_operation_advance(&op, stop_tail[i]) == NX_STATUS_OK);
    }
    const nx_operation stop_complete = op;
    NX_CHECK(nx_operation_is_terminal(&op));
    NX_CHECK(nx_operation_fail(&op) == NX_ERR_ILLEGAL_PHASE);
    NX_CHECK(op.kind == stop_complete.kind);
    NX_CHECK(op.phase == stop_complete.phase);
    NX_CHECK(op.generation == stop_complete.generation);
}

static void test_generation_exhaustion_is_rejected_atomically(void)
{
    static const nx_operation_kind exhausted_kinds[] = {
        NX_OP_KIND_START,
        NX_OP_KIND_STOP,
    };

    for (size_t i = 0; i < sizeof exhausted_kinds / sizeof exhausted_kinds[0]; ++i) {
        nx_operation op;
        nx_operation_init(&op);
        uint64_t generation = UINT64_MAX;
        const nx_operation before = op;

        NX_CHECK(nx_operation_begin(&op, exhausted_kinds[i], &generation) ==
                 NX_ERR_ILLEGAL_TRANSITION);
        NX_CHECK(generation == UINT64_MAX);
        NX_CHECK(op.kind == before.kind);
        NX_CHECK(op.phase == before.phase);
        NX_CHECK(op.generation == before.generation);
    }

    /* The final nonzero generation is valid exactly once. The next lifecycle
     * operation must fail without replacing the currently active operation. */
    nx_operation op;
    nx_operation_init(&op);
    uint64_t generation = UINT64_MAX - 1;
    NX_CHECK(nx_operation_begin(&op, NX_OP_KIND_START, &generation) == NX_STATUS_OK);
    NX_CHECK(generation == UINT64_MAX);
    const nx_operation last_valid = op;
    NX_CHECK(nx_operation_begin(&op, NX_OP_KIND_STOP, &generation) ==
             NX_ERR_ILLEGAL_TRANSITION);
    NX_CHECK(generation == UINT64_MAX);
    NX_CHECK(op.kind == last_valid.kind);
    NX_CHECK(op.phase == last_valid.phase);
    NX_CHECK(op.generation == last_valid.generation);

    /* RELOAD does not consume a lifecycle generation, even at exhaustion. */
    nx_operation_init(&op);
    generation = UINT64_MAX;
    NX_CHECK(nx_operation_begin(&op, NX_OP_KIND_RELOAD, &generation) == NX_STATUS_OK);
    NX_CHECK(generation == UINT64_MAX);
    NX_CHECK(op.kind == NX_OP_KIND_RELOAD);
    NX_CHECK(op.phase == NX_PHASE_VALIDATE);
    NX_CHECK(op.generation == UINT64_MAX);
}

static void test_invalid_arguments_and_kinds(void)
{
    nx_operation op;
    uint64_t generation = 0;
    nx_operation_init(&op);

    NX_CHECK(nx_operation_begin(nullptr, NX_OP_KIND_START, &generation) ==
             NX_ERR_INVALID_ARGUMENT);
    NX_CHECK(nx_operation_begin(&op, NX_OP_KIND_START, nullptr) ==
             NX_ERR_INVALID_ARGUMENT);
    NX_CHECK(nx_operation_begin(&op, NX_OP_KIND_NONE, &generation) == NX_ERR_UNSUPPORTED);
    NX_CHECK(nx_operation_begin(&op, NX_OP_KIND_RESTART, &generation) == NX_ERR_UNSUPPORTED);
    NX_CHECK(nx_operation_begin(&op, (nx_operation_kind)99, &generation) ==
             NX_ERR_UNSUPPORTED);
    NX_CHECK(nx_operation_advance(nullptr, NX_PHASE_VALIDATE) == NX_ERR_INVALID_ARGUMENT);
    NX_CHECK(nx_operation_fail(nullptr) == NX_ERR_INVALID_ARGUMENT);
    NX_CHECK(nx_operation_charge(nullptr, 1) == NX_ERR_INVALID_ARGUMENT);
    NX_CHECK(nx_operation_is_terminal(nullptr));
    NX_CHECK_STR(nx_operation_kind_name(NX_OP_KIND_RELOAD), "RELOAD");
    NX_CHECK_STR(nx_operation_kind_name((nx_operation_kind)99), "<invalid>");
    NX_CHECK_STR(nx_operation_phase_name((nx_operation_phase)99), "<invalid>");
}

int main(void)
{
    test_start_sequence();
    test_stop_sequence();
    test_reload_sequence_does_not_advance_generation();
    test_invalid_phase_transitions();
    test_generation_validation();
    test_invalid_arguments_and_kinds();
    test_rejected_operation_changes_are_atomic();
    test_generation_accounting_across_operations();
    test_successful_terminal_operations_reject_late_failure();
    test_generation_exhaustion_is_rejected_atomically();
    return nx_test_result();
}
