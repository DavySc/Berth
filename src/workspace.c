#include "workspace.h"
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* ------------------------------------------------------------------ writing */
typedef struct {
  char *out;
  size_t cap, len;
  bool full;
} Out;

static void put(Out *o, const char *word, int a, int count) {
  char line[64];
  int n = count ? snprintf(line, sizeof line, "%s%d", word, a) : snprintf(line, sizeof line, "%s", word);
  if (n < 0 || o->full || (size_t)n >= o->cap - o->len) { o->full = true; return; }
  memcpy(o->out + o->len, line, (size_t)n);
  o->len += (size_t)n;
  o->out[o->len] = 0;
}

static void put_tree(Out *o, const Layout *l, int n) {
  const Node *nd = &l->node[n];
  if (nd->a < 0) { put(o, " p ", nd->pane, 1); return; }
  put(o, nd->side_by_side ? " v " : " h ", (int)(nd->ratio * 1000.0f + 0.5f), 1);
  put_tree(o, l, nd->a);
  put_tree(o, l, nd->b);
}

/* As numbers, so that any name reads back as it was written. */
static void put_name(Out *o, const wchar_t *name) {
  int n = 0;
  while (n < TAB_NAME_MAX - 1 && name[n]) n++;
  if (!n) return;
  put(o, "name ", n, 1);
  for (int i = 0; i < n; i++) put(o, " ", (int)(uint16_t)name[i], 1);
  put(o, "\n", 0, 0);
}

size_t workspace_format(const Workspace *w, char *out, size_t cap) {
  if (!cap) return 0;
  Out o = { out, cap, 0, false };
  out[0] = 0;
  put(&o, "berth-workspace 1\nwindow ", w->x, 1);
  put(&o, " ", w->y, 1);
  put(&o, " ", w->w, 1);
  put(&o, " ", w->h, 1);
  put(&o, " ", w->maximized, 1);
  put(&o, "\ncurrent ", w->cur, 1);
  put(&o, "\n", 0, 0);
  for (int t = 0; t < w->ntabs; t++) {
    if (w->tab[t].layout.root < 0) continue;
    put(&o, "tab ", w->tab[t].focus, 1);
    put(&o, " ", w->tab[t].zoomed, 1);
    put_tree(&o, &w->tab[t].layout, w->tab[t].layout.root);
    put(&o, "\n", 0, 0);
    put_name(&o, w->tab[t].name);
  }
  return o.full ? 0 : o.len;
}

/* ------------------------------------------------------------------ reading */
typedef struct {
  const char *p, *end;
  bool bad;
} In;

static void skip_space(In *in) {
  while (in->p < in->end && (*in->p == ' ' || *in->p == '\n' || *in->p == '\r')) in->p++;
}

static bool word(In *in, const char *expect) {
  skip_space(in);
  size_t n = strlen(expect);
  if ((size_t)(in->end - in->p) < n || memcmp(in->p, expect, n) != 0) return false;
  in->p += n;
  return true;
}

static int number(In *in, int min, int max) {
  skip_space(in);
  bool negative = in->p < in->end && *in->p == '-';
  if (negative) in->p++;
  long v = 0;
  int digits = 0;
  while (in->p < in->end && *in->p >= '0' && *in->p <= '9' && digits < 9) {
    v = v * 10 + (*in->p++ - '0');
    digits++;
  }
  if (negative) v = -v;
  if (!digits || v < min || v > max || (in->p < in->end && *in->p >= '0' && *in->p <= '9')) {
    in->bad = true;
    return min;
  }
  return (int)v;
}

typedef struct {
  int id[MAX_TABS * LAYOUT_MAX_PANES];
  int n;
} Seen;

/* Builds node `n` and everything below it. Depth is bounded by the node count. */
static void read_tree(In *in, Layout *l, int n, int parent, int *used, int *leaves, Seen *seen) {
  Node *nd = &l->node[n];
  nd->used = true;
  nd->parent = parent;
  nd->a = nd->b = -1;
  if (word(in, "p ")) {
    nd->pane = number(in, 1, 999999999);
    for (int i = 0; i < seen->n; i++)
      if (seen->id[i] == nd->pane) in->bad = true; /* one pane, one place */
    if (++*leaves > LAYOUT_MAX_PANES || seen->n >= MAX_TABS * LAYOUT_MAX_PANES) in->bad = true;
    else seen->id[seen->n++] = nd->pane;
    return;
  }
  if (word(in, "v ")) nd->side_by_side = true;
  else if (word(in, "h ")) nd->side_by_side = false;
  else { in->bad = true; return; }
  nd->ratio = (float)number(in, 100, 900) / 1000.0f;
  if (in->bad || *used + 2 > LAYOUT_MAX_NODES) { in->bad = true; return; }
  int a = (*used)++, b = (*used)++;
  nd->a = a;
  nd->b = b;
  read_tree(in, l, a, n, used, leaves, seen);
  if (!in->bad) read_tree(in, l, b, n, used, leaves, seen);
}

bool workspace_parse(Workspace *w, const char *text, size_t len) {
  memset(w, 0, sizeof *w);
  if (!text || len > WORKSPACE_MAX_TEXT) return false;
  In in = { text, text + len, false };
  Seen seen = { .n = 0 };
  if (!word(&in, "berth-workspace 1") || !word(&in, "window ")) goto bad;
  w->x = number(&in, -100000, 100000);
  w->y = number(&in, -100000, 100000);
  w->w = number(&in, 0, 100000);
  w->h = number(&in, 0, 100000);
  w->maximized = number(&in, 0, 1) != 0;
  if (!word(&in, "current ")) goto bad;
  w->cur = number(&in, 0, MAX_TABS);
  while (!in.bad && word(&in, "tab ")) {
    if (w->ntabs >= MAX_TABS) goto bad;
    Tab *t = &w->tab[w->ntabs++];
    t->focus = number(&in, 0, 999999999);
    t->zoomed = number(&in, 0, 1) != 0;
    int used = 1, leaves = 0;
    t->layout.root = 0;
    read_tree(&in, &t->layout, 0, -1, &used, &leaves, &seen);
    if (!in.bad && word(&in, "name ")) {
      int n = number(&in, 1, TAB_NAME_MAX - 1);
      for (int i = 0; i < n && !in.bad; i++) t->name[i] = (wchar_t)number(&in, 32, 0xFFFF);
    }
  }
  skip_space(&in);
  if (in.bad || in.p != in.end) goto bad;
  if (w->cur >= w->ntabs) w->cur = 0;
  return true;
bad:
  memset(w, 0, sizeof *w);
  return false;
}

/* ------------------------------------------------------------------ reconcile */
static bool listed(const int *ids, int n, int id) {
  for (int i = 0; i < n; i++)
    if (ids[i] == id) return true;
  return false;
}

void workspace_reconcile(Workspace *w, const int *ids, int n) {
  int placed[MAX_TABS * LAYOUT_MAX_PANES];
  int nplaced = 0, kept = 0, cur = 0;
  for (int t = 0; t < w->ntabs; t++) {
    Tab tab = w->tab[t];
    int leaves[LAYOUT_MAX_PANES];
    int count = layout_panes(&tab.layout, leaves, LAYOUT_MAX_PANES);
    for (int i = 0; i < count; i++)
      if (!listed(ids, n, leaves[i])) layout_remove(&tab.layout, leaves[i]);
    count = layout_panes(&tab.layout, leaves, LAYOUT_MAX_PANES);
    if (!count) continue;
    if (!listed(leaves, count, tab.focus)) { tab.focus = leaves[0]; tab.zoomed = false; }
    for (int i = 0; i < count; i++) placed[nplaced++] = leaves[i];
    if (t == w->cur) cur = kept;
    w->tab[kept++] = tab;
  }
  for (int i = 0; i < n && kept < MAX_TABS; i++) {
    if (listed(placed, nplaced, ids[i])) continue;
    Tab *tab = &w->tab[kept++];
    memset(tab, 0, sizeof *tab);
    layout_init(&tab->layout, ids[i]);
    tab->focus = ids[i];
  }
  w->ntabs = kept;
  w->cur = cur < kept ? cur : 0;
}
