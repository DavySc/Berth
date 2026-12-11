/* focushist.h - where focus has been, for going back and forward like a browser.
 * Pure C, unit tested.
 *
 * Pane ids only; the caller says which panes still exist. A new visit drops
 * what lay ahead, the same id twice in a row is one visit, and the oldest
 * visit falls off when the ring is full.
 *
 * Thread: UI only.  Locks: none.  Owns: nothing. */
#ifndef BERTH_FOCUSHIST_H
#define BERTH_FOCUSHIST_H

#include <stdbool.h>

#define FOCUSHIST_MAX 32

typedef struct {
  int id[FOCUSHIST_MAX];
  int n;   /* visits kept */
  int at;  /* index of the current visit; -1 when empty */
} FocusHist;

typedef bool (*FocusAlive)(int pane, void *ctx);

void focushist_init(FocusHist *h);
/* Records that focus is now on `pane`. */
void focushist_visit(FocusHist *h, int pane);
/* Steps one visit back (dir < 0) or forward (dir > 0), skipping panes `alive`
 * refuses (they are removed). Returns the pane to focus, or 0 if there is none;
 * the position is unchanged then. Visiting the pane it returns changes
 * nothing, so the caller may focus it the usual way. */
int focushist_step(FocusHist *h, int dir, FocusAlive alive, void *ctx);

#endif
