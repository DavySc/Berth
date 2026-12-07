#include "mirror.h"

bool mirror_decode(const uint8_t *snapshot, size_t len, GhosttyTerminal *out) {
  GhosttySnapshotDecoder decoder = NULL;
  *out = NULL;
  if (!len || ghostty_snapshot_decoder_new_buf(NULL, &decoder, snapshot, len) != GHOSTTY_SUCCESS) return false;
  if (ghostty_snapshot_decoder_decode(decoder, out) != GHOSTTY_SUCCESS) *out = NULL;
  ghostty_snapshot_decoder_free(decoder);
  return *out != NULL;
}

void mirror_frame(GhosttyTerminal t, const WireMsg *m) {
  if (m->type == MSG_DATA && m->len) ghostty_terminal_vt_write(t, m->data, m->len);
  else if (m->type == MSG_RESIZED) ghostty_terminal_resize(t, m->cols, m->rows, m->cell_w, m->cell_h);
}

static bool ask(MirrorAsk *a, uint32_t pane, WireMsg *m) {
  *m = (WireMsg){ .type = MSG_RESIZE, .id = pane, .cols = a->cols, .rows = a->rows, .cell_w = a->cell_w,
                  .cell_h = a->cell_h };
  a->waiting = true;
  a->behind = false;
  return true;
}

bool mirror_want(MirrorAsk *a, uint32_t pane, int cols, int rows, int cell_w, int cell_h, WireMsg *m) {
  if (cols == a->cols && rows == a->rows && cell_w == a->cell_w && cell_h == a->cell_h) return false;
  a->cols = (uint16_t)cols;
  a->rows = (uint16_t)rows;
  a->cell_w = (uint16_t)cell_w;
  a->cell_h = (uint16_t)cell_h;
  if (!a->waiting) return ask(a, pane, m);
  a->behind = true;
  return false;
}

bool mirror_answered(MirrorAsk *a, uint32_t pane, WireMsg *m) {
  a->waiting = false;
  return a->behind && ask(a, pane, m);
}
