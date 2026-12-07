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
}

void mirror_resize_wanted(GhosttyTerminal t, const WireMsg *m) {
  ghostty_terminal_resize(t, m->cols, m->rows, m->cell_w, m->cell_h);
}
