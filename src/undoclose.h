/* undoclose.h - taking back closing a pane. Pure C, unit tested.
 *
 * Closing a pane takes it out of the tab but leaves its program running for a
 * few seconds. Undo puts the same pane (same program, same screen) back beside
 * the pane that was its neighbor, or as a tab of its own if it was alone in
 * one. When the time is up, or a second pane is closed, the program ends. One
 * pane at a time.
 *
 * Thread: UI only.  Locks: none.  Owns: nothing (the pane is the caller's). */
#ifndef BERTH_UNDOCLOSE_H
#define BERTH_UNDOCLOSE_H

#include <stdbool.h>
#include <stdint.h>

#include "layout.h"
#include "workspace.h"

#define UNDO_CLOSE_MS 10000

typedef struct {
  bool set;
  int pane;           /* still running, in no tab */
  int tab;            /* where its tab was */
  int neighbor;       /* the pane it sat next to; 0: it was alone in its tab */
  bool side_by_side;  /* how it splits the neighbor: next to it (true) or below it (false); it
                         comes back right of or below the neighbor, whichever side it was on */
  wchar_t tab_name[TAB_NAME_MAX]; /* the name of the tab it was alone in, or empty */
  uint64_t expires;
} UndoClose;

/* Finds the neighbor to put a pane back beside: a pane of the branch it shared a
 * split with. Call before the pane leaves the layout. Alone: neighbor 0. */
void undoclose_where(const Layout *l, int pane, UndoClose *out);
/* Remembers `item`; returns the pane id of an older entry that must end now, or 0. */
int undoclose_put(UndoClose *u, const UndoClose *item, uint64_t now);
/* The entry, if it is still within its time. Clears it either way. */
bool undoclose_take(UndoClose *u, uint64_t now, UndoClose *out);
/* The pane to end once its time is up, or 0. Clears the entry when it returns one. */
int undoclose_expired(UndoClose *u, uint64_t now);
/* The pane to end now (the window is closing), or 0. */
int undoclose_flush(UndoClose *u);
/* Puts the pane back into `l` beside its neighbor. False when the neighbor is not
 * in `l` or the tab is full; the caller then gives it a tab of its own. */
bool undoclose_restore(Layout *l, const UndoClose *item);

#endif
