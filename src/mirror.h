/* mirror.h - what a window does to its copy of a pane's terminal, and when.
 *
 * The host's terminal is the real one. A copy stays equal to it only if it goes
 * through the same changes in the same order, so every change goes through here,
 * where the simulator (tests/sim.c) exercises it against session.c.
 *
 * Pure: no Windows. Thread: the caller holds whatever guards the terminal. */
#ifndef BERTH_MIRROR_H
#define BERTH_MIRROR_H

#include <ghostty/vt.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "wire.h"

/* The terminal in a MSG_SNAPSHOT. The caller sets its callbacks and frees it. */
bool mirror_decode(const uint8_t *snapshot, size_t len, GhosttyTerminal *out);
/* A message from the host about the pane this terminal copies. */
void mirror_frame(GhosttyTerminal t, const WireMsg *m);
/* The window wants its pane to be another size; m is the MSG_RESIZE it sends. */
void mirror_resize_wanted(GhosttyTerminal t, const WireMsg *m);

#endif
