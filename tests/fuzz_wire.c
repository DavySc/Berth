/* libFuzzer target for what crosses the link: frames, pane state and the saved
 * workspace. The first byte picks the target.
 *   cl /fsanitize=fuzzer /fsanitize=address tests\fuzz_wire.c src\wire.c ^
 *      src\workspace.c src\layout.c */
#include "../src/layout.h"
#include "../src/wire.h"
#include "../src/workspace.h"
#include <stdlib.h>
#include <string.h>

static void frame(const uint8_t *data, size_t size) {
  uint8_t type, again[WIRE_MAX_PAYLOAD_FIXED];
  uint32_t len;
  WireMsg m;
  if (size < WIRE_HEADER) return;
  wire_read_header(data, &type, &len);
  if (!wire_parse(type, data + WIRE_HEADER, size - WIRE_HEADER, &m)) return;
  /* what parsed must encode back to the same fixed fields and data length */
  size_t fixed = wire_fixed(&m, again);
  if (fixed + m.len != size - WIRE_HEADER) abort();
  if (m.len && m.data != data + WIRE_HEADER + fixed) abort();
}

static void state(const uint8_t *data, size_t size) {
  static PaneState s;
  static uint8_t full[sizeof(PaneState)];
  /* repeat the input to fill a whole state, so the checks get exercised */
  if (!size) return;
  for (size_t i = 0; i < sizeof full; i++) full[i] = data[i % size];
  memcpy(full + offsetof(PaneState, status) + offsetof(StatusSet, count), data, size < 4 ? size : 4);
  if (!wire_state(full, sizeof full, &s)) return;
  size_t total = 0;
  for (int i = 0; i < s.status.count; i++)
    total += strlen(s.status.rec[i].id) + strlen(s.status.rec[i].msg);
  status_end_of_program(&s.status);
  if (total > sizeof s) abort();
}

static void workspace(const uint8_t *data, size_t size) {
  static Workspace w, again;
  static char text[WORKSPACE_MAX_TEXT];
  if (!workspace_parse(&w, (const char *)data, size)) return;
  size_t n = workspace_format(&w, text, sizeof text);
  if (n && !workspace_parse(&again, text, n)) abort();
  int ids[8];
  int count = (int)(size % 8);
  for (int i = 0; i < count; i++) ids[i] = 1 + data[i] % 12 + i * 12;
  workspace_reconcile(&w, ids, count);
  for (int t = 0; t < w.ntabs; t++) {
    if (!layout_check(&w.tab[t].layout)) abort();
    layout_arrange(&w.tab[t].layout, (Box){ 0, 0, 800, 600 }, 1);
    if (!layout_count(&w.tab[t].layout)) abort();
  }
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
  if (!size) return 0;
  const uint8_t *rest = data + 1;
  size_t n = size - 1;
  if (data[0] % 3 == 0) frame(rest, n);
  else if (data[0] % 3 == 1) state(rest, n);
  else workspace(rest, n);
  return 0;
}
