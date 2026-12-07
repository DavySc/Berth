#include "layout.h"
#include "check.h"
#include <string.h>

#define RATIO_MIN 0.1f
#define RATIO_MAX 0.9f

static float clamp_ratio(float r) {
  if (!(r >= RATIO_MIN)) return RATIO_MIN;  /* also catches NaN */
  return r > RATIO_MAX ? RATIO_MAX : r;
}

static int alloc_node(Layout *l) {
  for (int i = 0; i < LAYOUT_MAX_NODES; i++)
    if (!l->node[i].used) {
      memset(&l->node[i], 0, sizeof l->node[i]);
      l->node[i].used = true;
      l->node[i].parent = l->node[i].a = l->node[i].b = -1;
      return i;
    }
  return -1;
}

static int find_leaf(const Layout *l, int pane) {
  for (int i = 0; i < LAYOUT_MAX_NODES; i++)
    if (l->node[i].used && l->node[i].a < 0 && l->node[i].pane == pane) return i;
  return -1;
}

/* Counts the nodes under n, or returns -1 if something is wrong. `depth` stops
 * a cycle from recursing for ever. */
static int check_node(const Layout *l, int n, int parent, int depth, int *leaves) {
  if (n < 0 || n >= LAYOUT_MAX_NODES || depth > LAYOUT_MAX_NODES) return -1;
  const Node *nd = &l->node[n];
  if (!nd->used || nd->parent != parent) return -1;
  if (nd->a < 0) return ++*leaves <= LAYOUT_MAX_PANES ? 1 : -1;
  if (nd->a == nd->b || !(nd->ratio >= RATIO_MIN && nd->ratio <= RATIO_MAX)) return -1;
  int a = check_node(l, nd->a, n, depth + 1, leaves);
  int b = a < 0 ? -1 : check_node(l, nd->b, n, depth + 1, leaves);
  return b < 0 ? -1 : a + b + 1;
}

bool layout_check(const Layout *l) {
  int used = 0, leaves = 0;
  for (int i = 0; i < LAYOUT_MAX_NODES; i++)
    if (l->node[i].used) used++;
  if (l->root < 0) return used == 0;
  return check_node(l, l->root, -1, 0, &leaves) == used;
}

void layout_init(Layout *l, int pane) {
  memset(l, 0, sizeof *l);
  l->root = alloc_node(l);
  ASSERT(l->root == 0);
  l->node[l->root].pane = pane;
  l->node[l->root].parent = -1;
}

int layout_count(const Layout *l) {
  int n = 0;
  for (int i = 0; i < LAYOUT_MAX_NODES; i++)
    if (l->node[i].used && l->node[i].a < 0) n++;
  return n;
}

bool layout_split(Layout *l, int pane, int fresh, bool side_by_side) {
  int leaf = find_leaf(l, pane);
  if (leaf < 0 || layout_count(l) >= LAYOUT_MAX_PANES) return false;
  int a = alloc_node(l);
  int b = a >= 0 ? alloc_node(l) : -1;
  if (b < 0) { if (a >= 0) l->node[a].used = false; return false; }
  l->node[a].parent = l->node[b].parent = leaf;
  l->node[a].pane = pane;
  l->node[b].pane = fresh;
  l->node[a].box = l->node[b].box = l->node[leaf].box;
  l->node[leaf].a = a;
  l->node[leaf].b = b;
  l->node[leaf].side_by_side = side_by_side;
  l->node[leaf].ratio = 0.5f;
  l->node[leaf].pane = 0;
  ASSERT(layout_check(l));
  return true;
}

static int first_leaf(const Layout *l, int n) {
  while (l->node[n].a >= 0) n = l->node[n].a;
  return n;
}

int layout_remove(Layout *l, int pane) {
  int leaf = find_leaf(l, pane);
  if (leaf < 0) return 0;
  int p = l->node[leaf].parent;
  if (p < 0) { l->node[leaf].used = false; l->root = -1; ASSERT(layout_check(l)); return 0; }
  int sib = l->node[p].a == leaf ? l->node[p].b : l->node[p].a;
  int grand = l->node[p].parent;
  if (sib < 0 || sib >= LAYOUT_MAX_NODES) return 0;
  /* the sibling takes the parent's place */
  l->node[sib].parent = grand;
  if (grand < 0) l->root = sib;
  else if (l->node[grand].a == p) l->node[grand].a = sib;
  else l->node[grand].b = sib;
  l->node[leaf].used = false;
  l->node[p].used = false;
  ASSERT(layout_check(l));
  return l->node[first_leaf(l, sib)].pane;
}

static void arrange(Layout *l, int n, Box box, int gap) {
  Node *nd = &l->node[n];
  nd->box = box;
  if (nd->a < 0) return;
  Box a = box, b = box;
  int total = (nd->side_by_side ? box.w : box.h) - gap;
  if (total < 0) total = 0;
  int first = (int)((float)total * nd->ratio + 0.5f);
  if (nd->side_by_side) { a.w = first; b.x = box.x + first + gap; b.w = total - first; }
  else { a.h = first; b.y = box.y + first + gap; b.h = total - first; }
  arrange(l, nd->a, a, gap);
  arrange(l, nd->b, b, gap);
}

void layout_arrange(Layout *l, Box area, int gap) {
  if (l->root >= 0) arrange(l, l->root, area, gap);
}

Box layout_box(const Layout *l, int pane) {
  int leaf = find_leaf(l, pane);
  Box none = { 0, 0, 0, 0 };
  return leaf < 0 ? none : l->node[leaf].box;
}

static void collect(const Layout *l, int n, int *out, int cap, int *count) {
  if (l->node[n].a < 0) {
    if (*count < cap) out[(*count)++] = l->node[n].pane;
    return;
  }
  collect(l, l->node[n].a, out, cap, count);
  collect(l, l->node[n].b, out, cap, count);
}

int layout_panes(const Layout *l, int *out, int cap) {
  int count = 0;
  if (l->root >= 0) collect(l, l->root, out, cap, &count);
  return count;
}

int layout_neighbor(const Layout *l, int pane, Dir d) {
  int self = find_leaf(l, pane);
  if (self < 0) return 0;
  Box s = l->node[self].box;
  int best = 0, best_gap = 0, best_overlap = 0;
  for (int i = 0; i < LAYOUT_MAX_NODES; i++) {
    const Node *n = &l->node[i];
    if (!n->used || n->a >= 0 || i == self) continue;
    Box o = n->box;
    int gap, overlap;
    if (d == DIR_LEFT || d == DIR_RIGHT) {
      gap = d == DIR_LEFT ? s.x - (o.x + o.w) : o.x - (s.x + s.w);
      int top = o.y > s.y ? o.y : s.y;
      int bot = o.y + o.h < s.y + s.h ? o.y + o.h : s.y + s.h;
      overlap = bot - top;
    } else {
      gap = d == DIR_UP ? s.y - (o.y + o.h) : o.y - (s.y + s.h);
      int left = o.x > s.x ? o.x : s.x;
      int right = o.x + o.w < s.x + s.w ? o.x + o.w : s.x + s.w;
      overlap = right - left;
    }
    if (gap < 0 || overlap <= 0) continue;
    if (!best || gap < best_gap || (gap == best_gap && overlap > best_overlap)) {
      best = n->pane; best_gap = gap; best_overlap = overlap;
    }
  }
  return best;
}

bool layout_resize(Layout *l, int pane, Dir d, float delta) {
  int n = find_leaf(l, pane);
  if (n < 0) return false;
  bool horizontal = d == DIR_LEFT || d == DIR_RIGHT;
  float sign = d == DIR_LEFT || d == DIR_UP ? -1.0f : 1.0f;
  for (int p = l->node[n].parent; p >= 0; p = l->node[p].parent) {
    if (l->node[p].side_by_side != horizontal) continue;
    l->node[p].ratio = clamp_ratio(l->node[p].ratio + sign * delta);
    return true;
  }
  return false;
}

int layout_divider_at(const Layout *l, int x, int y, int slop) {
  for (int i = 0; i < LAYOUT_MAX_NODES; i++) {
    const Node *n = &l->node[i];
    if (!n->used || n->a < 0) continue;
    Box a = l->node[n->a].box, b = l->node[n->b].box;
    if (n->side_by_side) {
      if (x >= a.x + a.w - slop && x < b.x + slop && y >= n->box.y && y < n->box.y + n->box.h) return i;
    } else {
      if (y >= a.y + a.h - slop && y < b.y + slop && x >= n->box.x && x < n->box.x + n->box.w) return i;
    }
  }
  return -1;
}

void layout_drag_divider(Layout *l, int node, int x, int y) {
  if (node < 0 || node >= LAYOUT_MAX_NODES || !l->node[node].used || l->node[node].a < 0) return;
  Node *n = &l->node[node];
  int size = n->side_by_side ? n->box.w : n->box.h;
  if (size <= 0) return;
  int off = n->side_by_side ? x - n->box.x : y - n->box.y;
  n->ratio = clamp_ratio((float)off / (float)size);
}
