/* find.h - scrollback search.
 *
 * Thread: UI only.
 * Locks: takes the pane lock itself, except find_spans and find_current, where
 *        the caller holds it.
 * Owns: the one search and its matches; borrows the pane's terminal. */
#ifndef BERTH_FIND_H
#define BERTH_FIND_H

#include <ghostty/vt.h>
#include <stdbool.h>

#include "input.h"
#include "pane.h"
#include "spans.h"

void find_open(Pane *p, bool from_copy);
void find_close(void);
void find_forget(Pane *p);   /* the pane is going away */
bool find_shown(void);       /* the bar has the keyboard */
int find_pane(void);         /* 0: no search */
bool find_key(const KeyPress *k);
bool find_step(bool older);
bool find_current(GhosttyGridRef *out);
bool find_pump(void);        /* a few ms of searching; true while there is more */
void find_describe(wchar_t *needle, int needle_cap, wchar_t *count, int count_cap);
int find_spans(Pane *p, Span *out, int cap);

#endif
