/* pty.h - one program in a pseudo console: ConPTY, process, job object, a reader
 * thread and a writer thread. Used by the session host.
 *
 * Thread: any may write or resize; two threads of its own read and write.
 * Locks: its own.  Owns: the pseudo console, the process and its job. */
#ifndef BERTH_PTY_H
#define BERTH_PTY_H

#include "win.h"
#include <stdbool.h>
#include <stdint.h>

typedef struct Pty Pty;

typedef struct {
  void (*output)(void *ctx, const uint8_t *data, size_t len); /* reader thread */
  void (*exited)(void *ctx, DWORD code);                      /* a pool thread */
  void *ctx;
} PtyEvents;

/* *out is set before either callback can run. On failure *out is NULL.
 * bundled: use conpty.dll beside the exe, if it is there. */
/* folder: where the program starts; NULL for the home folder. */
/* who: the pane's number and its session's name, which the program finds in BERTH_PANE and
 * BERTH_SESSION, and the host process's id, as BERTH_HOST (envblock.h). */
bool pty_start(Pty **out, const wchar_t *cmdline, const wchar_t *folder, int cols, int rows, bool bundled,
               int pane, const wchar_t *session, uint64_t host, PtyEvents events);
void pty_write(Pty *p, const void *data, size_t len); /* never blocks */
void pty_resize(Pty *p, int cols, int rows);
bool pty_busy(Pty *p);  /* the program has children of its own */
/* Kills the program and its children but leaves the pty open: the exit is then reported as usual. */
void pty_terminate(Pty *p);
/* Kills the whole process tree and waits for both threads and callbacks. */
void pty_close(Pty *p);

#endif
