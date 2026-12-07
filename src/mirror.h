/* mirror.h - what a window does to its copy of a pane's terminal, and when.
 *
 * The host's terminal is the real one. A copy stays equal to it only if it goes
 * through the same changes in the same order, so every change goes through here,
 * where the simulator (tests/sim.c) exercises it against session.c.
 *
 * Pure: no Windows.
 *
 * Thread: whoever guards the terminal or the MirrorAsk.  Locks: none.
 * Owns: nothing; borrows both. */
#ifndef BERTH_MIRROR_H
#define BERTH_MIRROR_H

#include <ghostty/vt.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "wire.h"

/* The terminal in a MSG_SNAPSHOT. The caller sets its callbacks and frees it. */
bool mirror_decode(const uint8_t *snapshot, size_t len, GhosttyTerminal *out);
/* A message from the host about the pane this terminal copies: output, or a
 * change of size. A window never resizes its copy on its own: it asks the host,
 * and does it when MSG_RESIZED comes back in its place among the output. */
void mirror_frame(GhosttyTerminal t, const WireMsg *m);

/* Asking for sizes, one at a time per pane. A drag changes the size faster than
 * a long scrollback can be reflowed; sending every size would leave the text
 * trailing further and further behind the mouse. So the next one is sent when
 * the last is answered, and it is whatever is wanted by then. Starts zeroed.
 * Thread: the one that owns the pane's layout. */
typedef struct {
  uint16_t cols, rows, cell_w, cell_h; /* wanted */
  bool waiting; /* a MSG_RESIZE is unanswered */
  bool behind;  /* what is wanted changed since it was sent */
} MirrorAsk;

/* Both return true when *m is a MSG_RESIZE to send now. mirror_answered is for
 * the arrival of MSG_RESIZED. */
bool mirror_want(MirrorAsk *a, uint32_t pane, int cols, int rows, int cell_w, int cell_h, WireMsg *m);
bool mirror_answered(MirrorAsk *a, uint32_t pane, WireMsg *m);

#endif
