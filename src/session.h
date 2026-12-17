/* session.h - what the session host does, as one state machine.
 *
 * Pure: no Windows, no threads, no clock. Whatever happens is a call below;
 * whatever the session wants done is a call on SessionIo. The same calls in the
 * same order always do the same things, which is what lets tests/sim.c try
 * hundreds of thousands of orders. host.c is the other half: threads and handles.
 *
 * Thread: one at a time. Locks: none.
 * Owns: the panes and their terminals, the settings, the saved layout.
 *
 * A connection is a number the caller never reuses. At most one of them is the
 * window (the "view"); it gets every pane once, oldest first, and from then on
 * whatever happens to it, in order.
 *
 * A window that arrives while the one before it is closing is not turned away:
 * if that process is gone, the newcomer is answered once its connection ends.
 *
 * Control: up to CTL_CONNS other connections may say HELLO_CONTROL (wire.h). They see
 * no output stream: they ask (list, capture, send, paste, wait, kill) and may watch
 * for changes. A control never changes what the window is sent, and one that stops
 * reading is dropped, never waited for.
 *
 * Invariants:
 *   - there is a connection waiting only while there is a view
 *   - a pane the window has been sent gets every later change sent too, and one
 *     it has not been sent gets nothing: so no output is lost or sent twice
 *   - pane ids are unique, and next_id is above every id ever used
 *   - programs that ended well are removed while there is no window
 *   - the revision goes up by one for every pane added, removed, exited, retitled or
 *     given a new status; a watching control is told each such change in that order,
 *     with no gaps in the kinds it asked for
 *   - a wait is answered exactly once: exited, timeout or gone
 *   - at most CTL_CONNS controls, CTL_WAITS_PER_CONN waits each, one capture each */
#ifndef BERTH_SESSION_H
#define BERTH_SESSION_H

#include <ghostty/vt.h>
#include <stdbool.h>
#include <stddef.h> /* wchar_t; <wchar.h> would have to follow windows.h */
#include <stdint.h>

#include "wire.h"

typedef struct Session Session;

typedef struct {
  int pane;
  const wchar_t *cmdline;
  const char *folder;  /* UTF-8, "" for the home folder; a request, unchecked */
  int cols, rows;
  bool bundled;        /* use the ConPTY beside the exe */
  const char *token;   /* OSC7577_TOKEN for the first process, "" or NULL: not offered */
} SessionSpawn;

/* What the session asks of the world. None of these may call back into it. */
typedef struct {
  void *ctx;
  /* Queues a message for a connection. A failure shows up as session_closed. */
  void (*send)(void *ctx, int conn, const WireMsg *m, const void *data, size_t len);
  /* Call session_sent once everything queued for conn so far has left. */
  void (*when_sent)(void *ctx, int conn);
  /* Close conn once what is queued has left; session_closed follows. No frame from conn is
   * passed on after this, and a when_sent for it does nothing. */
  void (*hangup)(void *ctx, int conn);
  bool (*spawn)(void *ctx, const SessionSpawn *what); /* false: nothing started */
  void (*input)(void *ctx, int pane, const void *data, size_t len);
  void (*resize)(void *ctx, int pane, int cols, int rows);
  void (*end)(void *ctx, int pane); /* kill it; nothing more may be heard of it */
  bool (*busy)(void *ctx, int pane); /* it has programs of its own running */
  bool (*alive)(void *ctx, int conn); /* the process at the other end still runs */
  /* Control: end the program but keep the pane; its exit is reported as any other. */
  void (*terminate)(void *ctx, int pane);
  /* Bytes queued for conn that have not left yet. */
  size_t (*pending)(void *ctx, int conn);
  /* Close conn now, dropping what is queued; session_closed follows. No frame from conn is
   * passed on after this, even one already read. */
  void (*drop)(void *ctx, int conn);
  /* A fresh OSC 7577 token (22..64 characters, written and terminated) for one pane's
   * first process; "" when this host does not offer resume. */
  void (*token)(void *ctx, char *out, size_t cap);
} SessionIo;

Session *session_new(const SessionIo *io);
void session_free(Session *s); /* ends every program */

/* From a connection: one frame, the news that it is all sent, its end. */
void session_frame(Session *s, int conn, uint8_t type, const uint8_t *payload, size_t len);
void session_sent(Session *s, int conn);
void session_closed(Session *s, int conn);
/* Time passes: now_ms is any clock that only goes up. Waits time out here, and a control
 * that stops reading is dropped here. Call it at least every second or so. */
void session_tick(Session *s, uint64_t now_ms);
/* The wall clock in milliseconds since the epoch, for a 7577 report's time
 * check. The caller keeps it current the same way it calls session_tick. */
void session_wall(Session *s, uint64_t wall_ms);
/* Whether a program other than the window may be let in at all (it is, to begin with). */
void session_allow_control(Session *s, bool on);
/* From a program. Unknown panes are ignored: news can outlive them. */
void session_output(Session *s, int pane, const uint8_t *data, size_t len);
void session_exited(Session *s, int pane, uint32_t code);

int session_view(const Session *s);      /* the window's connection, or 0 */
bool session_quit(const Session *s);     /* a window asked the host to stop */
bool session_empty(const Session *s);    /* no panes and no window */
bool session_had_view(const Session *s); /* a window has been here */

/* For the simulator, which compares them with a window's copies. */
GhosttyTerminal session_terminal(const Session *s, int pane); /* or NULL */
int session_panes(const Session *s, int *ids, int cap);

/* The 7577 record a pane holds, for the tests and for the saved session. */
bool session_resume_saved(const Session *s, int pane);      /* a record is held */
int session_resume_argc(const Session *s, int pane);        /* 0 when none */
const char *session_resume_argv(const Session *s, int pane, int i); /* "" out of range */
const char *session_resume_cwd(const Session *s, int pane);  /* "" when none */

#endif
