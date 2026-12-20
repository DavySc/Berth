#include "undoclose.h"

#include <string.h>

/* The nearest pane in the layout tree: a pane of the sibling branch. */
void undoclose_where(const Layout *l, int pane, UndoClose *out) {
  out->neighbor = 0;
  out->side_by_side = true;
  for (int i = 0; i < LAYOUT_MAX_NODES; i++) {
    const Node *n = &l->node[i];
    if (!n->used || n->a >= 0 || n->pane != pane || n->parent < 0) continue;
    const Node *parent = &l->node[n->parent];
    int sib = parent->a == i ? parent->b : parent->a;
    while (sib >= 0 && l->node[sib].a >= 0) sib = l->node[sib].a; /* its first leaf */
    if (sib < 0) return;
    out->neighbor = l->node[sib].pane;
    out->side_by_side = parent->side_by_side;
    return;
  }
}

int undoclose_put(UndoClose *u, const UndoClose *item, uint64_t now) {
  int old = u->set ? u->pane : 0;
  *u = *item;
  u->set = true;
  u->expires = now + UNDO_CLOSE_MS;
  return old;
}

bool undoclose_take(UndoClose *u, uint64_t now, UndoClose *out) {
  bool ok = u->set && now < u->expires;
  if (ok) *out = *u;
  memset(u, 0, sizeof *u);
  return ok;
}

int undoclose_expired(UndoClose *u, uint64_t now) {
  if (!u->set || now < u->expires) return 0;
  int pane = u->pane;
  memset(u, 0, sizeof *u);
  return pane;
}

int undoclose_flush(UndoClose *u) {
  int pane = u->set ? u->pane : 0;
  memset(u, 0, sizeof *u);
  return pane;
}

bool undoclose_restore(Layout *l, const UndoClose *item) {
  if (!item->neighbor) return false;
  return layout_split(l, item->neighbor, item->pane, item->side_by_side);
}
