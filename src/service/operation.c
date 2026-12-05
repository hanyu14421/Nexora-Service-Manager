#include <stddef.h>

#include <nx/operation.h>

#define NX_ARRAY_LEN(a) ((size_t)(sizeof(a) / sizeof((a)[0])))

static const nx_operation_phase start_sequence[] = {
    NX_PHASE_VALIDATE,
    NX_PHASE_WAIT_DEPS,
    NX_PHASE_PREPARE,
    NX_PHASE_EXEC_START,
    NX_PHASE_WAIT_READY,
    NX_PHASE_START_COMPLETE,
};

static const nx_operation_phase reload_sequence[] = {
    NX_PHASE_VALIDATE,
    NX_PHASE_RELOAD_EXEC,
    NX_PHASE_RELOAD_COMPLETE,
};

static const nx_operation_phase stop_sequence[] = {
    NX_PHASE_QUIESCE,
    NX_PHASE_EXEC_STOP,
    NX_PHASE_SEND_TERM,
    NX_PHASE_WAIT_EXIT,
    NX_PHASE_SEND_KILL,
    NX_PHASE_REAP,
    NX_PHASE_RELEASE,
    NX_PHASE_STOP_COMPLETE,
};

static const nx_operation_phase *nx_sequence_for(nx_operation_kind kind, size_t *length)
{
    switch (kind) {
    case NX_OP_KIND_START:
        *length = NX_ARRAY_LEN(start_sequence);
        return start_sequence;
    case NX_OP_KIND_STOP:
        *length = NX_ARRAY_LEN(stop_sequence);
        return stop_sequence;
    case NX_OP_KIND_RELOAD:
        *length = NX_ARRAY_LEN(reload_sequence);
        return reload_sequence;
    default:
        *length = 0;
        return nullptr;
    }
}

static size_t nx_phase_index(const nx_operation_phase *sequence, size_t length,
                             nx_operation_phase phase)
{
    for (size_t i = 0; i < length; ++i) {
        if (sequence[i] == phase) {
            return i;
        }
    }
    return length;
}

void nx_operation_init(nx_operation *op)
{
    if (op == nullptr) {
        return;
    }
    op->kind = NX_OP_KIND_NONE;
    op->phase = NX_PHASE_NONE;
    op->generation = 0;
}

nx_status nx_operation_begin(nx_operation *op, nx_operation_kind kind, uint64_t *generation_counter)
{
    if (op == nullptr || generation_counter == nullptr) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (kind != NX_OP_KIND_START && kind != NX_OP_KIND_STOP &&
        kind != NX_OP_KIND_RELOAD) {
        return NX_ERR_UNSUPPORTED;
    }

    size_t length = 0;
    const nx_operation_phase *sequence = nx_sequence_for(kind, &length);
    if (sequence == nullptr || length == 0) {
        return NX_ERR_UNSUPPORTED;
    }

    /* At most one lifecycle operation may be in flight. STOP is the sole
     * exception: it supersedes an active START (cancelling a starting unit),
     * because the stop path immediately takes ownership of any hook/process
     * the START still holds. Allowing any other overwrite would orphan a
     * handle whose generation the new operation does not own. */
    if (op->phase != NX_PHASE_NONE && !nx_operation_is_terminal(op)) {
        const bool stop_cancels_start = kind == NX_OP_KIND_STOP &&
                                       op->kind == NX_OP_KIND_START;
        if (!stop_cancels_start) {
            return NX_ERR_ILLEGAL_TRANSITION;
        }
    }

    if (kind != NX_OP_KIND_RELOAD && *generation_counter == UINT64_MAX) {
        /* Overflow would wrap a live generation back to zero and let stale
         * callbacks match the new operation. Reject without touching state. */
        return NX_ERR_ILLEGAL_TRANSITION;
    }
    if (kind != NX_OP_KIND_RELOAD) {
        *generation_counter += 1;
    }
    op->kind = kind;
    op->generation = *generation_counter;
    op->phase = sequence[0];
    return NX_STATUS_OK;
}

nx_status nx_operation_advance(nx_operation *op, nx_operation_phase next)
{
    if (op == nullptr) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (op->phase == NX_PHASE_FAILED) {
        return NX_ERR_ILLEGAL_PHASE;
    }

    size_t length = 0;
    const nx_operation_phase *sequence = nx_sequence_for(op->kind, &length);
    if (sequence == nullptr) {
        return NX_ERR_ILLEGAL_PHASE;
    }

    size_t index = nx_phase_index(sequence, length, op->phase);
    if (index >= length || index + 1 >= length) {
        return NX_ERR_ILLEGAL_PHASE;
    }
    if (next != sequence[index + 1]) {
        return NX_ERR_ILLEGAL_PHASE;
    }

    op->phase = next;
    return NX_STATUS_OK;
}

nx_status nx_operation_charge(nx_operation *op, uint64_t generation)
{
    if (op == nullptr || generation == 0) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (op->generation != generation) {
        return NX_ERR_STALE_GENERATION;
    }
    return NX_STATUS_OK;
}

nx_status nx_operation_fail(nx_operation *op)
{
    if (op == nullptr) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (op->phase == NX_PHASE_FAILED || op->phase == NX_PHASE_NONE ||
        nx_operation_is_terminal(op)) {
        /* A late failure after START_COMPLETE/STOP_COMPLETE must not rewrite a
         * successful terminal result. */
        return NX_ERR_ILLEGAL_PHASE;
    }
    op->phase = NX_PHASE_FAILED;
    return NX_STATUS_OK;
}

bool nx_operation_is_terminal(const nx_operation *op)
{
    if (op == nullptr) {
        return true;
    }
    return op->phase == NX_PHASE_START_COMPLETE ||
           op->phase == NX_PHASE_STOP_COMPLETE ||
           op->phase == NX_PHASE_RELOAD_COMPLETE ||
           op->phase == NX_PHASE_FAILED ||
           op->phase == NX_PHASE_NONE;
}

static const char *const nx_kind_names[] = {
    "NONE", "START", "STOP", "RESTART", "RELOAD",
};

static const char *const nx_phase_names[] = {
    "NONE", "VALIDATE", "WAIT_DEPS", "PREPARE", "EXEC_START", "WAIT_READY",
    "START_COMPLETE", "QUIESCE", "EXEC_STOP", "SEND_TERM", "WAIT_EXIT",
    "SEND_KILL", "REAP", "RELEASE", "STOP_COMPLETE", "RELOAD_EXEC",
    "RELOAD_COMPLETE", "FAILED",
};

const char *nx_operation_kind_name(nx_operation_kind kind)
{
    if ((int)kind < 0 || (int)kind >= (int)NX_ARRAY_LEN(nx_kind_names)) {
        return "<invalid>";
    }
    return nx_kind_names[kind];
}

const char *nx_operation_phase_name(nx_operation_phase phase)
{
    if ((int)phase < 0 || (int)phase >= (int)NX_ARRAY_LEN(nx_phase_names)) {
        return "<invalid>";
    }
    return nx_phase_names[phase];
}
