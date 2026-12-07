/* layout.h - the split tree of one tab. Pure C, unit tested.
 * Leaves hold a pane id; inner nodes split their rectangle in two.
 *
 * Thread: whoever owns the Layout.  Locks: none.  Owns: nothing. */
#ifndef BERTH_LAYOUT_H
#define BERTH_LAYOUT_H

#include <stdbool.h>

#define LAYOUT_MAX_PANES 16
#define LAYOUT_MAX_NODES (2 * LAYOUT_MAX_PANES - 1)

typedef struct { int x, y, w, h; } Box;
typedef enum { DIR_LEFT, DIR_RIGHT, DIR_UP, DIR_DOWN } Dir;

typedef struct {
  bool used;
  int parent, a, b;  /* node indexes, -1 when absent; leaves have a == -1 */
  bool side_by_side; /* inner node: children left|right, otherwise top/bottom */
  float ratio;       /* share of the first child */
  int pane;          /* leaf: pane id */
  Box box;           /* filled by layout_arrange */
} Node;

typedef struct {
  Node node[LAYOUT_MAX_NODES];
  int root;
} Layout;

/* Invariants, checked by layout_check: used nodes form one tree under `root`
 * (-1 when empty); every inner node has two children that name it as parent and
 * a ratio in range; at most LAYOUT_MAX_PANES leaves. */
bool layout_check(const Layout *l);
void layout_init(Layout *l, int pane);
int layout_count(const Layout *l);
/* Splits the leaf holding `pane`; `fresh` becomes the right/bottom half. */
bool layout_split(Layout *l, int pane, int fresh, bool side_by_side);
/* Removes a leaf. Returns the pane that should get focus, or 0 if the tab is empty. */
int layout_remove(Layout *l, int pane);
void layout_arrange(Layout *l, Box area, int gap);
Box layout_box(const Layout *l, int pane);
/* Lists pane ids in reading order; returns how many were written. */
int layout_panes(const Layout *l, int *out, int cap);
/* The nearest pane in a direction, or 0. Uses boxes from the last arrange. */
int layout_neighbor(const Layout *l, int pane, Dir d);
/* Moves the nearest matching divider of `pane` by `delta` (fraction of the split). */
bool layout_resize(Layout *l, int pane, Dir d, float delta);
/* Divider hit test: returns the inner node index at (x,y), or -1. */
int layout_divider_at(const Layout *l, int x, int y, int slop);
void layout_drag_divider(Layout *l, int node, int x, int y);

#endif
