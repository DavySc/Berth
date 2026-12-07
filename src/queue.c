#include "queue.h"
#include "check.h"
#include <stdlib.h>
#include <string.h>

/* A buffer that grew for one large message (a snapshot) is not kept. */
#define KEEP ((size_t)1 << 20)

void queue_init(Queue *q, size_t max) {
  memset(q, 0, sizeof *q);
  InitializeSRWLock(&q->lock);
  InitializeConditionVariable(&q->more);
  InitializeConditionVariable(&q->less);
  q->max = max;
}

void queue_free(Queue *q) {
  free(q->in);
  free(q->out);
  q->in = q->out = NULL;
}

static size_t pending_locked(const Queue *q) {
  ASSERT(q->done <= q->pushed);
  return q->stopped ? 0 : (size_t)(q->pushed - q->done);
}

bool queue_push(Queue *q, const void *head, size_t nhead, const void *data, size_t len) {
  AcquireSRWLockExclusive(&q->lock);
  size_t pending = pending_locked(q);
  bool ok = !q->stopped && pending <= q->max && nhead <= q->max - pending && len <= q->max - pending - nhead;
  size_t need = ok ? q->len + nhead + len : 0;
  if (ok && need > q->cap) {
    size_t cap = q->cap ? q->cap : 4096;
    while (cap < need) cap *= 2;
    uint8_t *grown = realloc(q->in, cap);
    if (grown) { q->in = grown; q->cap = cap; }
    else ok = false;
  }
  if (ok && need) {
    if (nhead) memcpy(q->in + q->len, head, nhead);
    if (len) memcpy(q->in + q->len + nhead, data, len);
    q->len = need;
    q->pushed += nhead + len;
    ASSERT(q->len <= q->cap);
    WakeConditionVariable(&q->more);
  }
  ReleaseSRWLockExclusive(&q->lock);
  return ok;
}

size_t queue_take(Queue *q, const uint8_t **batch, DWORD ms) {
  ULONGLONG until = GetTickCount64() + ms;
  *batch = NULL;
  AcquireSRWLockExclusive(&q->lock);
  /* the batch before must be finished: its buffer is about to be filled again */
  ASSERT(q->stopped || q->pushed - q->done == q->len);
  while (!q->len && !q->stopped) {
    ULONGLONG now = GetTickCount64();
    if (ms != INFINITE && now >= until) break;
    SleepConditionVariableSRW(&q->more, &q->lock, ms == INFINITE ? INFINITE : (DWORD)(until - now), 0);
  }
  size_t n = q->stopped ? 0 : q->len;
  if (n) {
    if (q->out_cap > KEEP) {
      free(q->out);
      q->out = NULL;
      q->out_cap = 0;
    }
    uint8_t *full = q->in;
    size_t full_cap = q->cap;
    q->in = q->out;
    q->cap = q->out_cap;
    q->len = 0;
    q->out = full;
    q->out_cap = full_cap;
    *batch = full;
  }
  ReleaseSRWLockExclusive(&q->lock);
  return n;
}

void queue_done(Queue *q, size_t n) {
  AcquireSRWLockExclusive(&q->lock);
  ASSERT(n <= q->pushed - q->done - q->len);
  q->done += n;
  ReleaseSRWLockExclusive(&q->lock);
  WakeAllConditionVariable(&q->less);
}

size_t queue_pending(Queue *q) {
  AcquireSRWLockShared(&q->lock);
  size_t n = pending_locked(q);
  ReleaseSRWLockShared(&q->lock);
  return n;
}

bool queue_wait_below(Queue *q, size_t level, DWORD ms) {
  ULONGLONG until = GetTickCount64() + ms;
  AcquireSRWLockExclusive(&q->lock);
  while (!q->stopped && pending_locked(q) > level) {
    ULONGLONG now = GetTickCount64();
    if (ms != INFINITE && now >= until) break;
    SleepConditionVariableSRW(&q->less, &q->lock, ms == INFINITE ? INFINITE : (DWORD)(until - now), 0);
  }
  bool ok = !q->stopped && pending_locked(q) <= level;
  ReleaseSRWLockExclusive(&q->lock);
  return ok;
}

uint64_t queue_pushed(Queue *q) {
  AcquireSRWLockShared(&q->lock);
  uint64_t n = q->pushed;
  ReleaseSRWLockShared(&q->lock);
  return n;
}

uint64_t queue_finished(Queue *q) {
  AcquireSRWLockShared(&q->lock);
  uint64_t n = q->done;
  ReleaseSRWLockShared(&q->lock);
  return n;
}

void queue_stop(Queue *q) {
  AcquireSRWLockExclusive(&q->lock);
  q->stopped = true;
  ReleaseSRWLockExclusive(&q->lock);
  WakeAllConditionVariable(&q->more);
  WakeAllConditionVariable(&q->less);
}
