/* libFuzzer target for what crosses the link: frames, pane state and the saved
 * workspace. The first byte picks the target.
 *   cl /fsanitize=fuzzer /fsanitize=address tests\fuzz_wire.c src\wire.c ^
 *      src\workspace.c src\layout.c */
#include "../src/layout.h"
#include "../src/wire.h"
#include "../src/workspace.h"
#include <stdlib.h>
#include <string.h>

/* a frame as it crosses the pipe, header included */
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
  if (!wire_is_control(type)) return;
  /* a control message is stricter: the very same bytes, and a list of panes
   * that writes out as it came in */
  if (memcmp(again, data + WIRE_HEADER, fixed)) abort();
  if (type == MSG_CTL_LISTED) {
    static CtlPane panes[MAX_PANES];
    static uint8_t put[WIRE_MAX_CTL_LIST];
    size_t count;
    if (!wire_ctl_panes(m.data, m.len, panes, MAX_PANES, &count)) abort();
    if (wire_ctl_panes_put(panes, count, put) != m.len || memcmp(put, m.data, m.len)) abort();
  }
}

static void state(const uint8_t *data, size_t size) {
  static PaneMeta s, back;
  static uint8_t again[WIRE_MAX_STATE];
  if (!wire_state(data, size, &s)) return;
  /* what parsed must encode back to the same bytes, and parse the same */
  size_t n = wire_state_put(&s, again);
  if (n != size || memcmp(again, data, n)) abort();
  if (!wire_state(again, n, &back) || memcmp(&back, &s, sizeof s)) abort();
  status_end_of_program(&s.status);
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
