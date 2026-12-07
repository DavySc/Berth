/* queue.h - bytes handed from threads that must not wait to one that may.
 *
 * Any number of producers, one consumer. The consumer takes everything there is
 * as one batch and says how far it has got with it. Two buffers trade places, so
 * a steady stream allocates nothing.
 *
 * Thread: any, except queue_take and queue_done: the one consumer.
 * Locks: its own; nothing is called while it is held.
 * Owns: its two buffers; push copies into them.
 *
 * Invariants:
 *   - bytes leave in the order they entered, and one push is never split
 *     between two batches
 *   - pushed - done = what is waiting + the unfinished part of the batch
 *   - after queue_stop nothing enters or leaves, and nobody stays waiting */
#ifndef BERTH_QUEUE_H
#define BERTH_QUEUE_H

#include "win.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
  SRWLOCK lock;
  CONDITION_VARIABLE more, less; /* something to take; something finished */
  uint8_t *in;                   /* being filled */
  size_t len, cap;
  uint8_t *out;                  /* the consumer's batch, until the next take */
  size_t out_cap;
  uint64_t pushed, done;         /* bytes, since the start */
  size_t max;
  bool stopped;
} Queue;

void queue_init(Queue *q, size_t max); /* max: bytes waiting and unfinished */
void queue_free(Queue *q);             /* nobody may be using it anymore */

/* Appends head and then data as one piece. Never waits. False if the queue is
 * stopped, would exceed its max, or there is no memory. */
bool queue_push(Queue *q, const void *head, size_t nhead, const void *data, size_t len);
/* Waits up to `ms` for bytes. Returns their number, 0 if none came or the queue
 * is stopped. The batch stays valid until the next queue_take. */
size_t queue_take(Queue *q, const uint8_t **batch, DWORD ms);
void queue_done(Queue *q, size_t n);   /* n more bytes of the batch are finished */

size_t queue_pending(Queue *q);        /* waiting and unfinished; 0 once stopped */
/* Waits until at most `level` bytes are pending. False on timeout or stop. */
bool queue_wait_below(Queue *q, size_t level, DWORD ms);
uint64_t queue_pushed(Queue *q);       /* with queue_finished: "has X left yet?" */
uint64_t queue_finished(Queue *q);
void queue_stop(Queue *q);             /* wakes every waiter; safe to repeat */

#endif
