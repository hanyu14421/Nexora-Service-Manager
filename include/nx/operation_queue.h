#ifndef NX_OPERATION_QUEUE_H
#define NX_OPERATION_QUEUE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NX_OPERATION_QUEUE_CAP 32
#define NX_OPERATION_QUEUE_UNIT_MAX 64

/* Control-plane commands, not FSM operations. RESTART is still executed as a
 * STOP+START transaction; the queue only sequences the request. */
typedef enum {
    NX_OPERATION_COMMAND_START = 0,
    NX_OPERATION_COMMAND_STOP,
    NX_OPERATION_COMMAND_RESTART,
    NX_OPERATION_COMMAND_RELOAD,
    NX_OPERATION_COMMAND_RESET,
    NX_OPERATION_COMMAND_TRY_RESTART,
    NX_OPERATION_COMMAND_COUNT
} nx_operation_command;

typedef struct {
    nx_operation_command command;
    char unit[NX_OPERATION_QUEUE_UNIT_MAX];
    uint64_t request_id;
} nx_operation_request;

typedef enum {
    NX_OPERATION_QUEUE_NONE = 0,
    NX_OPERATION_QUEUE_READY,
    NX_OPERATION_QUEUE_COALESCED,
    NX_OPERATION_QUEUE_FULL,
    NX_OPERATION_QUEUE_INVALID,
    NX_OPERATION_QUEUE_EXHAUSTED
} nx_operation_queue_decision;

typedef struct {
    nx_operation_request request;
    uint64_t token;
    uint64_t sequence;
    bool occupied;
} nx_operation_queue_slot;

typedef struct {
    nx_operation_queue_slot slots[NX_OPERATION_QUEUE_CAP];
    uint64_t next_token;
    uint64_t next_sequence;
    size_t pending;
} nx_operation_queue;

const char *nx_operation_command_name(nx_operation_command command);
bool nx_operation_request_valid(const nx_operation_request *request);
void nx_operation_queue_init(nx_operation_queue *queue);

/* Latest-wins per Unit: a new command replaces the pending command for that
 * Unit and keeps its token, so a burst of start/stop/restart cannot grow the
 * queue without bound. Across Units the queue is FIFO by creation order;
 * coalescing a Unit keeps its original position, so it cannot starve. */
nx_operation_queue_decision nx_operation_queue_push(nx_operation_queue *queue,
                                                    const nx_operation_request *request,
                                                    uint64_t *out_token);
nx_operation_queue_decision nx_operation_queue_take(nx_operation_queue *queue,
                                                    nx_operation_request *out,
                                                    uint64_t *out_token);
bool nx_operation_queue_contains(const nx_operation_queue *queue, const char *unit);
size_t nx_operation_queue_pending(const nx_operation_queue *queue);
bool nx_operation_queue_valid(const nx_operation_queue *queue);

#ifdef __cplusplus
}
#endif

#endif
