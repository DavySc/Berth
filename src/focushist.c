#include "focushist.h"

#include <string.h>

void focushist_init(FocusHist *h) {
  h->n = 0;
  h->at = -1;
}

void focushist_visit(FocusHist *h, int pane) {
  if (pane <= 0) return;
  if (h->at >= 0 && h->id[h->at] == pane) return;
  h->n = h->at + 1; /* what lay ahead is gone */
  if (h->n == FOCUSHIST_MAX) {
    memmove(h->id, h->id + 1, (FOCUSHIST_MAX - 1) * sizeof h->id[0]);
    h->n--;
  }
  h->id[h->n++] = pane;
  h->at = h->n - 1;
}

static void drop(FocusHist *h, int i) {
  memmove(h->id + i, h->id + i + 1, (size_t)(h->n - i - 1) * sizeof h->id[0]);
  h->n--;
  if (h->at > i || h->at >= h->n) h->at--;
}

int focushist_step(FocusHist *h, int dir, FocusAlive alive, void *ctx) {
  if (!dir || h->at < 0) return 0;
  int step = dir < 0 ? -1 : 1;
  int i = h->at + step;
  while (i >= 0 && i < h->n) {
    if (h->id[i] != h->id[h->at] && alive(h->id[i], ctx)) {
      h->at = i;
      return h->id[i];
    }
    drop(h, i); /* the next candidate slides into i (forward) or stays before it (back) */
    if (step < 0) i--;
  }
  return 0;
}
