/* urls.c - web addresses on the screen. */
#include "urls.h"
#include "term.h"
#include "text.h"
#include <stdint.h>
#include <string.h>

#define LINE_CELLS 8192 /* an address longer than this is not one */
#define LINK_BYTES 2048

static_assert(sizeof(wchar_t) == sizeof(uint16_t), "addresses are UTF-16");

bool url_written(GhosttyTerminal t, int col, int row, wchar_t *url, Span *spans, int cap, int *nspans) {
  static uint32_t cells[LINE_CELLS], line[1024];
  static struct { uint32_t y; uint16_t x; } from[LINE_CELLS];
  GhosttyTerminalScrollbar view;
  uint16_t cols = 0, rows = 0;
  if (ghostty_terminal_get(t, GHOSTTY_TERMINAL_DATA_COLS, &cols) != GHOSTTY_SUCCESS ||
      ghostty_terminal_get(t, GHOSTTY_TERMINAL_DATA_ROWS, &rows) != GHOSTTY_SUCCESS ||
      col < 0 || col >= cols || row < 0 || row >= rows ||
      ghostty_terminal_get(t, GHOSTTY_TERMINAL_DATA_SCROLLBAR, &view) != GHOSTTY_SUCCESS)
    return false;
  uint32_t y = (uint32_t)view.offset + (uint32_t)row, first = y;
  bool wraps = false, continues = false;
  for (int back = 0; back < 20 && first > 0; back++, first--) {
    if (!term_row(t, first, line, 1024, NULL, &continues) || !continues) break;
  }
  int n = 0, at = -1;
  for (uint32_t r = first; r < first + 40; r++) {
    int width = term_row(t, r, line, 1024, &wraps, NULL);
    for (int x = 0; x < width && n < LINE_CELLS; x++) {
      bool tail = line[x] == TERM_TAIL;
      if (r == y && x == col) at = tail && n ? n - 1 : n;
      if (tail) continue;
      cells[n] = line[x];
      from[n].y = r;
      from[n].x = (uint16_t)x;
      n++;
    }
    if (!width || !wraps) break;
  }
  int a, b;
  if (!text_url_at(cells, n, at, &a, &b)) return false;
  int w = 0;
  for (int i = a; i < b; i++) {
    uint32_t c = cells[i];
    if (w + 3 > URL_UNITS) return false; /* never open a shortened address */
    if (c > 0xFFFF) {
      c -= 0x10000;
      url[w++] = (wchar_t)(0xD800 + (c >> 10));
      url[w++] = (wchar_t)(0xDC00 + (c & 0x3FF));
    } else url[w++] = (wchar_t)c;
  }
  url[w] = 0;
  for (int i = a; spans && i < b; i++) {
    int v = (int)((int64_t)from[i].y - (int64_t)view.offset);
    if (v < 0 || v >= rows) continue;
    Span *last = *nspans ? &spans[*nspans - 1] : NULL;
    if (last && last->row == v) last->x1 = from[i].x;
    else if (*nspans < cap) spans[(*nspans)++] = (Span){ v, from[i].x, from[i].x, SPAN_LINK };
  }
  return true;
}

UrlDo url_click(GhosttyTerminal t, GhosttyPoint cell, bool plain, wchar_t *url) {
  GhosttyGridRef ref;
  uint8_t uri[LINK_BYTES];
  size_t n = 0;
  bool asked = ghostty_terminal_grid_ref(t, cell, &ref) == GHOSTTY_SUCCESS &&
               ghostty_grid_ref_hyperlink_uri(&ref, uri, sizeof uri, &n) == GHOSTTY_SUCCESS;
  /* a cell without a hyperlink answers "success, 0 bytes" */
  if (!asked || !n)
    return plain && url_written(t, cell.value.coordinate.x, (int)cell.value.coordinate.y, url, NULL, 0, NULL)
               ? URL_OPEN : URL_NONE;
  if (n >= sizeof uri) return URL_NONE;
  if (!((n > 7 && memcmp(uri, "http://", 7) == 0) || (n > 8 && memcmp(uri, "https://", 8) == 0)))
    return URL_REFUSED;
  return text_utf16(uri, n, (uint16_t *)url, URL_UNITS) ? URL_OPEN : URL_NONE;
}

bool url_under(GhosttyTerminal t, GhosttyPoint cell, bool plain) {
  static wchar_t url[URL_UNITS];
  GhosttyGridRef ref;
  uint8_t uri[8];
  size_t n = 0;
  if (ghostty_terminal_grid_ref(t, cell, &ref) == GHOSTTY_SUCCESS &&
      ghostty_grid_ref_hyperlink_uri(&ref, uri, sizeof uri, &n) == GHOSTTY_OUT_OF_SPACE)
    return true;
  return plain && url_written(t, cell.value.coordinate.x, (int)cell.value.coordinate.y, url, NULL, 0, NULL);
}
