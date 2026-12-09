/* search.c - search through scrollback.
 *
 * The library reads the terminal only in "feed", which does a bounded amount of
 * work, so the terminal is held briefly and a long scrollback is searched a few
 * milliseconds at a time.
 *
 * Which match is current is ours to keep, as a tracked reference. The library
 * has a selection of its own, but in 1.0.3 it jumps to the newest match when the
 * selected one scrolls from the screen into history. */
#include "search.h"
#include <assert.h> /* static_assert */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static_assert(sizeof(wchar_t) == 2, "the needle is UTF-16");

static bool high_surrogate(wchar_t c) { return c >= 0xD800 && c <= 0xDBFF; }
static bool low_surrogate(wchar_t c) { return c >= 0xDC00 && c <= 0xDFFF; }

/* The needle as the library takes it. Returns the number of bytes; out has room
 * for the longest needle. A surrogate without its pair becomes U+FFFD. */
static size_t utf8_of(const wchar_t *s, int n, uint8_t *out) {
  size_t w = 0;
  for (int i = 0; i < n; i++) {
    uint32_t cp = s[i];
    if (high_surrogate(s[i]) && i + 1 < n && low_surrogate(s[i + 1])) {
      cp = 0x10000 + ((cp - 0xD800) << 10) + (s[i + 1] - 0xDC00);
      i++;
    } else if (cp >= 0xD800 && cp <= 0xDFFF) cp = 0xFFFD;
    if (cp < 0x80) out[w++] = (uint8_t)cp;
    else if (cp < 0x800) {
      out[w++] = (uint8_t)(0xC0 | (cp >> 6));
      out[w++] = (uint8_t)(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
      out[w++] = (uint8_t)(0xE0 | (cp >> 12));
      out[w++] = (uint8_t)(0x80 | ((cp >> 6) & 0x3F));
      out[w++] = (uint8_t)(0x80 | (cp & 0x3F));
    } else {
      out[w++] = (uint8_t)(0xF0 | (cp >> 18));
      out[w++] = (uint8_t)(0x80 | ((cp >> 12) & 0x3F));
      out[w++] = (uint8_t)(0x80 | ((cp >> 6) & 0x3F));
      out[w++] = (uint8_t)(0x80 | (cp & 0x3F));
    }
  }
  return w;
}

/* A place in the whole screen as one number, for comparing. */
static bool place(GhosttyTerminal t, const GhosttyGridRef *ref, uint64_t *out) {
  GhosttyPointCoordinate c;
  if (ghostty_terminal_point_from_grid_ref(t, ref, GHOSTTY_POINT_TAG_SCREEN, &c) != GHOSTTY_SUCCESS)
    return false;
  *out = ((uint64_t)c.y << 16) | c.x;
  return true;
}

static bool current_place(const Search *s, uint64_t *out) {
  GhosttyPointCoordinate c;
  if (!s->current ||
      ghostty_tracked_grid_ref_point(s->current, GHOSTTY_POINT_TAG_SCREEN, &c) != GHOSTTY_SUCCESS)
    return false;
  *out = ((uint64_t)c.y << 16) | c.x;
  return true;
}

static void drop_current(Search *s) {
  if (s->current) ghostty_tracked_grid_ref_free(s->current);
  s->current = NULL;
}

static GhosttyTerminalScreen active_screen(GhosttyTerminal t) {
  GhosttyTerminalScreen screen = GHOSTTY_TERMINAL_SCREEN_PRIMARY;
  ghostty_terminal_get(t, GHOSTTY_TERMINAL_DATA_ACTIVE_SCREEN, &screen);
  return screen;
}

/* A feed costs time in proportion to the number of matches (40 ms at 200,000),
 * and one is only needed after output, scrolling or resizing. */
static bool feed_if_changed(Search *s, GhosttyTerminal t, uint32_t output_seq) {
  GhosttyTerminalScrollbar view = { 0 };
  uint16_t cols = 0, rows = 0;
  ghostty_terminal_get(t, GHOSTTY_TERMINAL_DATA_SCROLLBAR, &view);
  ghostty_terminal_get(t, GHOSTTY_TERMINAL_DATA_COLS, &cols);
  ghostty_terminal_get(t, GHOSTTY_TERMINAL_DATA_ROWS, &rows);
  if (s->fed && output_seq == s->fed_seq && view.offset == s->fed_offset && view.total == s->fed_rows &&
      cols == s->fed_cols && rows == s->fed_height)
    return true;
  /* positions on one screen say nothing about the other */
  if (s->current && active_screen(t) != s->screen) drop_current(s);
  if (ghostty_search_feed(s->lib) != GHOSTTY_SUCCESS) return false;
  s->fed = true;
  s->fed_seq = output_seq;
  s->fed_offset = view.offset;
  s->fed_rows = view.total;
  s->fed_cols = cols;
  s->fed_height = rows;
  return true;
}

/* One of the search's lists: all matches (newest first) or those around the
 * view. The search has just been fed: the entries are only good until the
 * terminal changes. Returns how many. */
static size_t fetch(Search *s, GhosttySearchData which, SearchList *list) {
  GhosttySelectionBuffer out = { list->at, list->cap, 0 };
  GhosttyResult r = ghostty_search_get(s->lib, which, &out);
  if (r == GHOSTTY_OUT_OF_SPACE) {
    size_t cap = out.len + 256;
    GhosttySelection *grown = realloc(list->at, cap * sizeof *grown);
    if (!grown) return 0;
    list->at = grown;
    list->cap = cap;
    out = (GhosttySelectionBuffer){ list->at, list->cap, 0 };
    r = ghostty_search_get(s->lib, which, &out);
  }
  return r == GHOSTTY_SUCCESS ? out.len : 0;
}

/* How many of the n matches are newer than `at` (they are in order). */
static size_t newer_than(const Search *s, GhosttyTerminal t, size_t n, uint64_t at) {
  size_t lo = 0, hi = n;
  while (lo < hi) {
    size_t mid = lo + (hi - lo) / 2;
    uint64_t here = 0;
    if (place(t, &s->all.at[mid].start, &here) && here > at) lo = mid + 1;
    else hi = mid;
  }
  return lo;
}

bool search_open(Search *s, GhosttyTerminal t, bool from_copy) {
  memset(s, 0, sizeof *s);
  if (ghostty_search_new(NULL, &s->lib, t) != GHOSTTY_SUCCESS) {
    s->lib = NULL;
    return false;
  }
  s->from_copy = from_copy;
  return true;
}

void search_close(Search *s) {
  drop_current(s);
  if (s->lib) ghostty_search_free(s->lib);
  free(s->all.at);
  free(s->in_view.at);
  memset(s, 0, sizeof *s);
}

void search_type(Search *s, const wchar_t *text, int n) {
  int len = s->len;
  for (int i = 0; i < n && len >= 0 && len < SEARCH_NEEDLE_MAX; i++) {
    if (text[i] == L'\r' || text[i] == L'\n') break; /* one line only */
    if (text[i] >= 0x20 && text[i] != 0x7F) s->text[len++] = text[i];
  }
  if (len == SEARCH_NEEDLE_MAX && high_surrogate(s->text[SEARCH_NEEDLE_MAX - 1])) len--;
  if (len >= 0 && len <= SEARCH_NEEDLE_MAX) {
    s->text[len] = 0;
    s->len = len;
  }
}

SearchDo search_key(Search *s, const KeyPress *k) {
  bool ctrl = (k->mods & GHOSTTY_MODS_CTRL) != 0, alt = (k->mods & GHOSTTY_MODS_ALT) != 0;
  bool shift = (k->mods & GHOSTTY_MODS_SHIFT) != 0;
  if ((ctrl && !alt && k->key == GHOSTTY_KEY_V) || (shift && !ctrl && k->key == GHOSTTY_KEY_INSERT))
    return SEARCH_PASTE;
  switch (k->key) {
    case GHOSTTY_KEY_ESCAPE: return SEARCH_CLOSE;
    case GHOSTTY_KEY_ENTER: return s->from_copy ? SEARCH_TO_COPY : shift ? SEARCH_NEWER : SEARCH_OLDER;
    case GHOSTTY_KEY_ARROW_UP: return SEARCH_OLDER;
    case GHOSTTY_KEY_ARROW_DOWN: return SEARCH_NEWER;
    case GHOSTTY_KEY_BACKSPACE:
      if (ctrl) s->len = 0;
      else if (s->len) {
        s->len--;
        if (s->len && low_surrogate(s->text[s->len])) s->len--;
      }
      s->text[s->len] = 0;
      return SEARCH_EDITED;
    default: break;
  }
  /* AltGr arrives as Ctrl+Alt with the character it typed */
  if (k->ntext && k->text[0] >= 0x20 && k->text[0] != 0x7F && ctrl == alt) {
    search_type(s, k->text, k->ntext);
    return SEARCH_EDITED;
  }
  return !ctrl && !alt ? SEARCH_TAKEN : SEARCH_NOT_MINE; /* a stray key must not reach the program */
}

void search_restart(Search *s, uint32_t output_seq) {
  uint8_t utf8[SEARCH_NEEDLE_MAX * 3];
  GhosttyString needle = { utf8, utf8_of(s->text, s->len, utf8) };
  drop_current(s);
  if (ghostty_search_set(s->lib, GHOSTTY_SEARCH_OPT_NEEDLE, needle.len ? &needle : NULL) != GHOSTTY_SUCCESS)
    needle.len = 0;
  s->want_select = needle.len != 0;
  s->total = 0;
  s->index = 0;
  s->fed = false;
  s->seen = output_seq; /* the search asks to be fed by itself */
  s->stale = false;
}

SearchState search_state(const Search *s) {
  GhosttySearchStatus st = GHOSTTY_SEARCH_STATUS_COMPLETE;
  if (ghostty_search_get(s->lib, GHOSTTY_SEARCH_DATA_STATUS, &st) != GHOSTTY_SUCCESS) return SEARCH_FAILED;
  return st == GHOSTTY_SEARCH_STATUS_COMPLETE ? SEARCH_COMPLETE
       : st == GHOSTTY_SEARCH_STATUS_RUNNING ? SEARCH_RUNNING : SEARCH_HUNGRY;
}

bool search_tick(Search *s) {
  GhosttySearchStatus st;
  return ghostty_search_tick(s->lib, &st) == GHOSTTY_SUCCESS;
}

bool search_feed(Search *s) { return ghostty_search_feed(s->lib) == GHOSTTY_SUCCESS; }

void search_output(Search *s, GhosttyTerminal t, uint32_t output_seq) {
  s->seen = output_seq;
  s->stale = true;
  feed_if_changed(s, t, output_seq);
}

/* Makes the match starting at `ref` current and brings it into view. */
static bool go_to(Search *s, GhosttyTerminal t, const GhosttyGridRef *ref) {
  GhosttyPointCoordinate c;
  GhosttyTerminalScrollbar view;
  if (ghostty_terminal_point_from_grid_ref(t, ref, GHOSTTY_POINT_TAG_SCREEN, &c) != GHOSTTY_SUCCESS ||
      ghostty_terminal_get(t, GHOSTTY_TERMINAL_DATA_SCROLLBAR, &view) != GHOSTTY_SUCCESS)
    return false;
  GhosttyPoint pt = { .tag = GHOSTTY_POINT_TAG_SCREEN };
  pt.value.coordinate = c;
  GhosttyResult r = s->current ? ghostty_tracked_grid_ref_set(s->current, t, pt)
                               : ghostty_terminal_grid_ref_track(t, pt, &s->current);
  if (r != GHOSTTY_SUCCESS) return false;
  s->screen = active_screen(t);
  /* out of view, or under the bar in the top rows: bring it to the middle */
  int64_t row = (int64_t)c.y - (int64_t)view.offset;
  if (row < 3 || row >= (int64_t)view.len) {
    GhosttyTerminalScrollViewport v = { .tag = GHOSTTY_TERMINAL_SCROLL_VIEWPORT_DELTA };
    v.value.delta = (intptr_t)(row - (int64_t)view.len / 2);
    ghostty_terminal_scroll_viewport(t, v);
  }
  return true;
}

/* The usual step is to a neighbour on or near the screen, which the library
 * lists cheaply. Only taken when the current match is in that list too, so that
 * nothing can lie between them. */
static bool step_nearby(Search *s, GhosttyTerminal t, bool older) {
  uint64_t at, best = 0, here;
  if (!current_place(s, &at)) return false;
  size_t n = fetch(s, GHOSTTY_SEARCH_DATA_VIEWPORT_MATCHES, &s->in_view);
  bool on = false;
  const GhosttySelection *to = NULL;
  for (size_t i = 0; i < n; i++) {
    if (!place(t, &s->in_view.at[i].start, &here)) continue;
    if (here == at) on = true;
    else if (older ? here < at && (!to || here > best) : here > at && (!to || here < best)) {
      to = &s->in_view.at[i];
      best = here;
    }
  }
  if (!on || !to || !go_to(s, t, &to->start)) return false;
  if (older) s->index++;
  else if (s->index) s->index--;
  return true;
}

bool search_step(Search *s, GhosttyTerminal t, uint32_t output_seq, bool older) {
  if (!s->len) return false;
  s->want_select = false;
  if (!feed_if_changed(s, t, output_seq)) return false;
  if (!s->stale && step_nearby(s, t, older)) return true;
  size_t n = fetch(s, GHOSTTY_SEARCH_DATA_MATCHES, &s->all);
  if (!n) return false;
  uint64_t at = 0, here = 0;
  size_t i = older ? 0 : n - 1; /* nothing current yet */
  if (current_place(s, &at)) {
    i = newer_than(s, t, n, at);
    bool on = i < n && place(t, &s->all.at[i].start, &here) && here == at;
    if (older) i = on ? i + 1 : i;
    else i = i ? i - 1 : n - 1;
    if (i >= n) i = 0;
  }
  if (!go_to(s, t, &s->all.at[i].start)) return false;
  s->index = i;
  s->stale = false;
  return true;
}

void search_progress(Search *s) {
  size_t total = 0;
  if (ghostty_search_get(s->lib, GHOSTTY_SEARCH_DATA_TOTAL_MATCHES, &total) != GHOSTTY_SUCCESS) total = 0;
  SearchState st = s->len ? search_state(s) : SEARCH_COMPLETE;
  s->total = total;
  s->busy = st == SEARCH_RUNNING || st == SEARCH_HUNGRY;
}

/* Only new output moves the current match's number; what the search still finds
 * further back does not. */
bool search_recount_due(const Search *s, uint64_t now_ms) {
  return s->current && s->stale && (s->total < 5000 || now_ms - s->counted_ms >= 500);
}

void search_recount(Search *s, GhosttyTerminal t, uint32_t output_seq, uint64_t now_ms) {
  uint64_t at;
  if (feed_if_changed(s, t, output_seq) && current_place(s, &at)) {
    size_t n = fetch(s, GHOSTTY_SEARCH_DATA_MATCHES, &s->all);
    s->index = newer_than(s, t, n, at);
  }
  s->stale = false;
  s->counted_ms = now_ms;
}

bool search_current(const Search *s, GhosttyGridRef *out) {
  return s->current && ghostty_tracked_grid_ref_snapshot(s->current, out) == GHOSTTY_SUCCESS;
}

int search_spans(Search *s, GhosttyTerminal t, uint32_t output_seq, Span *out, int cap) {
  uint16_t cols = 0, rows = 0;
  if (!s->len || !feed_if_changed(s, t, output_seq) ||
      ghostty_terminal_get(t, GHOSTTY_TERMINAL_DATA_COLS, &cols) != GHOSTTY_SUCCESS ||
      ghostty_terminal_get(t, GHOSTTY_TERMINAL_DATA_ROWS, &rows) != GHOSTTY_SUCCESS)
    return 0;
  size_t count = fetch(s, GHOSTTY_SEARCH_DATA_VIEWPORT_MATCHES, &s->in_view);
  GhosttyPointCoordinate cur = { 0 };
  bool have_current = s->current &&
                      ghostty_tracked_grid_ref_point(s->current, GHOSTTY_POINT_TAG_VIEWPORT, &cur) == GHOSTTY_SUCCESS;
  int n = 0;
  for (size_t i = 0; i < count; i++) {
    GhosttyPointCoordinate a, b;
    if (ghostty_terminal_point_from_grid_ref(t, &s->in_view.at[i].start, GHOSTTY_POINT_TAG_VIEWPORT, &a) != GHOSTTY_SUCCESS ||
        ghostty_terminal_point_from_grid_ref(t, &s->in_view.at[i].end, GHOSTTY_POINT_TAG_VIEWPORT, &b) != GHOSTTY_SUCCESS)
      continue;
    SpanKind kind = have_current && a.x == cur.x && a.y == cur.y ? SPAN_CURRENT : SPAN_MATCH;
    /* a match that wraps covers the end of one row and the start of the next */
    for (uint32_t row = a.y; row <= b.y && row < rows && n < cap; row++)
      out[n++] = (Span){ (int)row, row == a.y ? a.x : 0, row == b.y ? b.x : cols - 1, kind };
  }
  return n;
}

void search_describe(const Search *s, wchar_t *needle, int needle_cap, wchar_t *count, int count_cap) {
  _snwprintf_s(needle, (size_t)needle_cap, _TRUNCATE, L"%ls", s->text);
  if (!s->len) _snwprintf_s(count, (size_t)count_cap, _TRUNCATE, L"");
  else if (!s->total) _snwprintf_s(count, (size_t)count_cap, _TRUNCATE, s->busy ? L"..." : L"no match");
  else if (s->current)
    _snwprintf_s(count, (size_t)count_cap, _TRUNCATE, L"%zu/%zu%ls", s->index + 1, s->total, s->busy ? L"+" : L"");
  else _snwprintf_s(count, (size_t)count_cap, _TRUNCATE, L"%zu", s->total);
}
