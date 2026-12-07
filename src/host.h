/* host.h - the session host: a windowless berth process that owns the programs,
 * so they keep running when the window closes.
 *
 * Thread: runs a process of its own.  Locks: one, around the session.
 * Owns: the pseudo consoles and the pipe; the rest is session.h. */
#ifndef BERTH_HOST_H
#define BERTH_HOST_H

#include <stddef.h> /* wchar_t; <wchar.h> would have to follow windows.h */

/* Runs until nothing is left to keep, or a window asks it to stop.
 * Returns nonzero if it could not start (for instance: already running). */
int host_run(const wchar_t *session);

#endif
