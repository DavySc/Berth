/* link.h - one end of the pipe between a window and the session host.
 *
 * Sending only queues (a thread writes), so neither the UI thread nor a pty
 * reader ever blocks on the other process. Receiving blocks and is done by one
 * thread at a time.
 *
 * Thread: any may send; one at a time receives.  Locks: its own.
 * Owns: the pipe handle and what is queued for it. */
#ifndef BERTH_LINK_H
#define BERTH_LINK_H

#include "win.h"
#include <stdbool.h>
#include <stdint.h>

#include "wire.h"

typedef struct Link Link;

Link *link_new(HANDLE pipe); /* takes the (overlapped) handle, also on failure */
/* False once the link is broken. `data` may be NULL when len is 0. */
bool link_send(Link *l, const WireMsg *m, const void *data, size_t len);
/* 1: a frame is in *buf (grown as needed, caller frees). 0: broken or timed out. */
int link_recv(Link *l, uint8_t *type, uint8_t **buf, size_t *cap, uint32_t *len,
              uint32_t max, DWORD timeout);
size_t link_pending(Link *l);          /* bytes queued but not yet written */
/* For the host: take a hold on the process at the other end, right after it
 * connected, and later ask whether it still runs. Unknown counts as running. */
void link_watch_peer(Link *l);
bool link_peer_alive(const Link *l);
/* Calls fn once, from the writer thread or this one, when everything queued so
 * far has been written. Never, if the link breaks first. One at a time: a later
 * call replaces an earlier one that has not fired. */
void link_when_written(Link *l, void (*fn)(void *ctx), void *ctx);
bool link_flush(Link *l, DWORD timeout);
void link_break(Link *l);              /* wakes every waiter; safe to repeat */
void link_free(Link *l);               /* nobody may be inside link_* anymore */

/* Names and connections. A session name is 1-32 of [A-Za-z0-9_-]. */
bool link_session_ok(const wchar_t *session);
bool link_pipe_name(const wchar_t *session, wchar_t *out, size_t cap);
/* A server end only the current user can open. first: fail if one exists.
 * Returns NULL on every failure, never INVALID_HANDLE_VALUE. */
HANDLE link_listen(const wchar_t *name, bool first);
#ifdef BERTH_TESTING
extern bool link_test_fail_identity; /* tests only: link_listen then fails as a broken token would */
#endif
/* INVALID_HANDLE_VALUE; GetLastError is ERROR_FILE_NOT_FOUND if no host. */
HANDLE link_connect(const wchar_t *name);

#endif
