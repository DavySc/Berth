/* workspace.h - what a window looks like, saved in the session host so the next
 * window can put it back. Pure C, unit tested and fuzzed.
 *
 *   berth-workspace 1
 *   window X Y W H MAXIMIZED
 *   current N
 *   tab FOCUS ZOOMED TREE          TREE := p ID | v PERMILLE TREE TREE (side by side)
 *                                                | h PERMILLE TREE TREE (stacked)
 *   name N UNIT...                 only after a tab that was given a name
 *
 * Thread: any; no state.  Locks: none.  Owns: nothing. */
#ifndef BERTH_WORKSPACE_H
#define BERTH_WORKSPACE_H

#include <stdbool.h>
#include <stddef.h>

#include "layout.h"

#define MAX_TABS 24
#define WORKSPACE_MAX_TEXT 16384
#define TAB_NAME_MAX 32

typedef struct {
  Layout layout;
  int focus;     /* pane id */
  bool zoomed;
  wchar_t name[TAB_NAME_MAX]; /* empty: the program's title */
} Tab;

typedef struct {
  Tab tab[MAX_TABS];
  int ntabs, cur;
  int x, y, w, h; /* restored window rectangle; w == 0 when unknown */
  bool maximized;
} Workspace;

/* Returns the length written (without NUL), or 0 if cap is too small. */
size_t workspace_format(const Workspace *w, char *out, size_t cap);
/* False (and an empty workspace) if the text is not a valid workspace. */
bool workspace_parse(Workspace *w, const char *text, size_t len);
/* Makes the workspace show exactly the panes in `ids`: unknown panes are dropped
 * from their tabs, panes in no tab get one of their own (up to MAX_TABS). */
void workspace_reconcile(Workspace *w, const int *ids, int n);

#endif
