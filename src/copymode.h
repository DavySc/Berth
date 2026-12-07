/* copymode.h - selecting with the keyboard, vi style: a cursor on a terminal
 * and what a key does to it. The cursor and the selection live in the terminal;
 * what the window has to do (copy, leave, search) is returned.
 *
 * Thread: any one at a time.
 * Locks: none of its own. The caller guards the terminal for every call.
 * Owns: the two tracked references in a CopyMode. */
#ifndef BERTH_COPYMODE_H
#define BERTH_COPYMODE_H

#include <ghostty/vt.h>
#include <stdbool.h>
#include <stdint.h>

#include "keys.h"
#include "spans.h"

typedef enum { SELECT_NONE, SELECT_CHARS, SELECT_LINES, SELECT_BLOCK } CopySelect;

typedef struct {              /* all zero: off */
  GhosttyTrackedGridRef at;   /* the cursor */
  GhosttyTrackedGridRef from; /* where the selection began */
  GhosttyTerminalScreen screen;
  CopySelect select;
  int want_x;                 /* the column up and down try to keep */
  uint32_t seen;              /* the output already followed */
} CopyMode;

typedef enum {
  COPY_NOT_MINE,         /* a shortcut, perhaps */
  COPY_DONE,             /* cursor or selection changed: draw again */
  COPY_LEAVE,
  COPY_YANK,             /* copy the terminal's selection, then leave */
  COPY_NOTHING_SELECTED, /* asked to copy without a selection */
  COPY_SEARCH,
  COPY_NEXT_MATCH,
  COPY_PREV_MATCH,
} CopyDo;

/* Starts at the terminal's cursor, or on the bottom visible row when scrolled
 * back. c must be off. */
bool copymode_start(CopyMode *c, GhosttyTerminal t, uint32_t output_seq);
/* Releases the references and turns it off. The selection is the caller's to
 * clear. */
void copymode_free(CopyMode *c);
CopyDo copymode_key(CopyMode *c, GhosttyTerminal t, const KeyPress *k);
/* Puts the cursor on a cell found elsewhere (a search match). */
void copymode_goto(CopyMode *c, GhosttyTerminal t, const GhosttyGridRef *ref);
/* Before a frame reads the terminal: new output must not carry the cursor out
 * of view, and the selection follows it. */
void copymode_follow(CopyMode *c, GhosttyTerminal t, uint32_t output_seq);
/* False once the screen the cursor was on is no longer the one shown. */
bool copymode_valid(const CopyMode *c, GhosttyTerminal t);
/* The cursor's cell, when it is in view. */
int copymode_spans(const CopyMode *c, GhosttyTerminal t, Span *out, int cap);

#endif
