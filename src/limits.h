/* limits.h - the sizes more than one module has to agree on.
 *
 * Thread: -.  Locks: -.  Owns: nothing.
 *
 * Limits one module alone enforces stay with it: layout.h (panes per tab),
 * workspace.h (tabs), status.h (records), wire.h (message sizes). */
#ifndef BERTH_LIMITS_H
#define BERTH_LIMITS_H

#define MAX_PANES 64       /* in one session: the host's table and the window's */
#define PANE_TITLE_MAX 256 /* UTF-16 units, the terminator included */

/* A terminal's size in cells. wire.c refuses anything outside 1..MAX. */
#define TERM_MIN_COLS 2 /* a wide character needs two */
#define TERM_MAX_COLS 1000
#define TERM_MAX_ROWS 500


/* Control connections (session.h). */
#define CTL_CONNS 4                           /* at once */
#define CTL_WAITS_PER_CONN 16
#define CTL_QUEUE_MAX (1024u * 1024u)         /* bytes waiting for a control; past it, no progress for CTL_STUCK_MS drops it */
#define CTL_QUEUE_HARD (8u * 1024u * 1024u)   /* past this it is dropped at once */
#define CTL_STUCK_MS 10000
#define CTL_CAPTURE_MAX (64u * 1024u * 1024u) /* what one capture may hold: the scrollback's size */
#define CTL_CAPTURE_ROWS 32768u              /* rows one capture may read: it runs on the thread that serves every pane */

#endif
