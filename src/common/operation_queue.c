#include <stddef.h>
#include <string.h>

#include <nx/operation_queue.h>

#define NX_ARRAY_LEN(a) ((size_t)(sizeof(a) / sizeof((a)[0])))

static bool nx_operation_command_known(nx_operation_command command)
{
    return (unsigned)command < NX_OPERATION_COMMAND_COUNT;
}

const char *nx_operation_command_name(nx_operation_command command)
{
    static const char *const names[] = {"start", "stop", "restart", "reload", "reset",
                                        "try-restart"};
    if (!nx_operation_command_known(command) || (size_t)command >= NX_ARRAY_LEN(names)) {
        return "<invalid>";
    }
    return names[command];
}

bool nx_operation_request_valid(const nx_operation_request *request)
{
    return request != NULL && nx_operation_command_known(request->command) &&
           request->unit[0] != '\0' &&
           request->unit[NX_OPERATION_QUEUE_UNIT_MAX - 1] == '\0';
}

void nx_operation_queue_init(nx_operation_queue *queue)
{
    if (queue != NULL) {
        memset(queue, 0, sizeof *queue);
    }
}

static nx_operation_queue_slot *nx_operation_queue_find(nx_operation_queue *queue,
                                                        const char *unit)
{
    for (size_t i = 0; i < NX_OPERATION_QUEUE_CAP; ++i) {
        nx_operation_queue_slot *slot = &queue->slots[i];
        if (slot->occupied && strcmp(slot->request.unit, unit) == 0) {
            return slot;
        }
    }
    return NULL;
}

nx_operation_queue_decision nx_operation_queue_push(nx_operation_queue *queue,
                                                    const nx_operation_request *request,
                                                    uint64_t *out_token)
{
    if (queue == NULL || !nx_operation_request_valid(request)) {
        return NX_OPERATION_QUEUE_INVALID;
    }
    nx_operation_queue_slot *slot = nx_operation_queue_find(queue, request->unit);
    if (slot != NULL) {
        slot->request = *request;
        if (out_token != NULL) {
            *out_token = slot->token;
        }
        return NX_OPERATION_QUEUE_COALESCED;
    }
    for (size_t i = 0; i < NX_OPERATION_QUEUE_CAP; ++i) {
        if (!queue->slots[i].occupied) {
            slot = &queue->slots[i];
            break;
        }
    }
    if (slot == NULL) {
        return NX_OPERATION_QUEUE_FULL;
    }
    if (queue->next_token == UINT64_MAX) {
        return NX_OPERATION_QUEUE_EXHAUSTED;
    }
    slot->request = *request;
    slot->token = ++queue->next_token;
    slot->sequence = ++queue->next_sequence;
    slot->occupied = true;
    queue->pending++;
    if (out_token != NULL) {
        *out_token = slot->token;
    }
    return NX_OPERATION_QUEUE_READY;
}

nx_operation_queue_decision nx_operation_queue_take(nx_operation_queue *queue,
                                                    nx_operation_request *out,
                                                    uint64_t *out_token)
{
    if (queue == NULL || out == NULL) {
        return NX_OPERATION_QUEUE_INVALID;
    }
    nx_operation_queue_slot *best = NULL;
    for (size_t i = 0; i < NX_OPERATION_QUEUE_CAP; ++i) {
        nx_operation_queue_slot *slot = &queue->slots[i];
        if (slot->occupied && (best == NULL || slot->sequence < best->sequence)) {
            best = slot;
        }
    }
    if (best == NULL) {
        return NX_OPERATION_QUEUE_NONE;
    }
    *out = best->request;
    if (out_token != NULL) {
        *out_token = best->token;
    }
    best->occupied = false;
    memset(best, 0, sizeof *best);
    queue->pending--;
    return NX_OPERATION_QUEUE_READY;
}

bool nx_operation_queue_contains(const nx_operation_queue *queue, const char *unit)
{
    if (queue == NULL || unit == NULL) {
        return false;
    }
    for (size_t i = 0; i < NX_OPERATION_QUEUE_CAP; ++i) {
        if (queue->slots[i].occupied &&
            strcmp(queue->slots[i].request.unit, unit) == 0) {
            return true;
        }
    }
    return false;
}

size_t nx_operation_queue_pending(const nx_operation_queue *queue)
{
    return queue != NULL ? queue->pending : 0;
}

bool nx_operation_queue_valid(const nx_operation_queue *queue)
{
    if (queue == NULL) {
        return false;
    }
    size_t occupied = 0;
    for (size_t i = 0; i < NX_OPERATION_QUEUE_CAP; ++i) {
        if (!queue->slots[i].occupied) {
            continue;
        }
        occupied++;
        if (!nx_operation_request_valid(&queue->slots[i].request) ||
            queue->slots[i].token == 0) {
            return false;
        }
    }
    return occupied == queue->pending;
}
