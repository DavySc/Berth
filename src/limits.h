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

#endif
