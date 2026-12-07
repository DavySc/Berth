/* modes.h - search and copy mode in the window: which pane each is on, and
 * doing what search.h and copymode.h ask for (lock, copy, toast, redraw).
 *
 * Thread: UI only.
 * Locks: takes the pane lock itself, except find_spans, copy_spans and
 *        copy_follow, where the caller holds it.
 * Owns: the one Search and the one CopyMode; they borrow their pane's terminal. */
#ifndef BERTH_MODES_H
#define BERTH_MODES_H

#include <stdbool.h>
#include <stddef.h> /* wchar_t; <wchar.h> would have to follow windows.h */

#include "keys.h"
#include "pane.h"
#include "spans.h"

void find_open(Pane *p, bool from_copy);
void find_close(void);
void find_forget(Pane *p);   /* the pane is going away */
bool find_shown(void);       /* the bar has the keyboard */
int find_pane(void);         /* 0: no search */
bool find_key(const KeyPress *k);
bool find_step(bool older);
bool find_pump(void);        /* a few ms of searching; true while there is more */
void find_describe(wchar_t *needle, int needle_cap, wchar_t *count, int count_cap);
int find_spans(Pane *p, Span *out, int cap);

void copy_start(Pane *p);
void copy_end(bool to_bottom);
void copy_forget(Pane *p);   /* the pane is going away */
int copy_pane(void);         /* 0: off */
bool copy_selecting(void);
bool copy_key(const KeyPress *k);
/* Before a frame reads the pane. */
void copy_follow(Pane *p);
int copy_spans(Pane *p, Span *out, int cap);

/* Ends either when its pane no longer has the keyboard, and copy mode when the
 * program switched screens. */
void modes_check(void);

#endif
