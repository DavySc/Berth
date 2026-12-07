/* copymode.h - selecting and copying with the keyboard.
 *
 * Thread: UI only.
 * Locks: takes the pane lock itself, except copy_follow and copy_spans (caller
 *        holds it).
 * Owns: the copy cursor; borrows the pane's terminal and selection. */
#ifndef BERTH_COPYMODE_H
#define BERTH_COPYMODE_H

#include <stdbool.h>

#include "input.h"
#include "pane.h"
#include "spans.h"

void copy_start(Pane *p);
void copy_end(bool to_bottom);
void copy_forget(Pane *p);   /* the pane is going away */
int copy_pane(void);         /* 0: off */
bool copy_selecting(void);
bool copy_valid(void);
bool copy_key(const KeyPress *k);
void copy_to_match(void);
/* Before a frame reads the pane: new output must not carry the cursor out of
 * view, and the selection follows it. */
void copy_follow(Pane *p);
int copy_spans(Pane *p, Span *out, int cap);

#endif
