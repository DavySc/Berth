/* find.c - search through a pane's scrollback.
 *
 * libghostty-vt does the matching. Everything here happens on the UI thread and
 * on the window's copy of the terminal. The library reads the terminal only in
 * "feed", which does a bounded amount of work, so the pane lock is held briefly
 * and a long scrollback is searched a few milliseconds at a time.
 *
 * Which match is current is ours to keep, as a tracked reference. The library
 * has a selection of its own, but in 1.0.3 it jumps to the newest match when the
 * selected one scrolls from the screen into history. */
#include "find.h"
#include "app.h"
#include "copymode.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define NEEDLE_MAX 127
#define SLICE_MS 3 /* of searching per turn of the main loop */

static struct {
  int pane;              /* 0: no search */
  bool shown;            /* the bar takes the keyboard */
  bool from_copy;        /* opened with / in copy mode: Enter goes there */
  GhosttySearch search;
  wchar_t text[NEEDLE_MAX + 1];
  int len;
  bool want_select;      /* jump to the newest match as soon as there is one */
  GhosttyTrackedGridRef current; /* start of the match you are on */
  GhosttyTerminalScreen screen;  /* the screen it is on */
  size_t total, index;   /* index: 0 is the newest match */
  bool busy, stale;      /* stale: index needs working out again */
  ULONGLONG counted;
  LONG seen_seq;
  /* what the terminal and view looked like at the last feed */
  bool fed;
  LONG fed_seq;
  uint64_t fed_offset, fed_rows;
  int fed_cols, fed_height;
} find;

/* The library's lists of matches, copied out when we need positions. */
typedef struct {
  GhosttySelection *at;
  size_t cap;
} List;
static List all, on_screen; /* every match; those on the pages in view */

static Pane *target(void) { return find.pane ? pane_by_id(find.pane) : NULL; }

bool find_shown(void) { return find.shown; }
int find_pane(void) { return find.pane; }

/* A place in the whole screen as one number, for comparing. */
static bool place(Pane *p, const GhosttyGridRef *ref, uint64_t *out) {
  GhosttyPointCoordinate c;
  if (ghostty_terminal_point_from_grid_ref(p->term, ref, GHOSTTY_POINT_TAG_SCREEN, &c) != GHOSTTY_SUCCESS)
    return false;
  *out = ((uint64_t)c.y << 16) | c.x;
  return true;
}

static bool current_place(uint64_t *out) {
  GhosttyPointCoordinate c;
  if (!find.current ||
      ghostty_tracked_grid_ref_point(find.current, GHOSTTY_POINT_TAG_SCREEN, &c) != GHOSTTY_SUCCESS)
    return false;
  *out = ((uint64_t)c.y << 16) | c.x;
  return true;
}

static void drop_current(void) {
  if (find.current) ghostty_tracked_grid_ref_free(find.current);
  find.current = NULL;
}

static GhosttyTerminalScreen active_screen(Pane *p) {
  GhosttyTerminalScreen s = GHOSTTY_TERMINAL_SCREEN_PRIMARY;
  ghostty_terminal_get(p->term, GHOSTTY_TERMINAL_DATA_ACTIVE_SCREEN, &s);
  return s;
}

/* A feed costs time in proportion to the number of matches (40 ms at 200,000),
 * and one is only needed after output, scrolling or resizing. Caller holds the
 * pane lock. */
static bool feed(Pane *p) {
  pane_assert_locked(p);
  GhosttyTerminalScrollbar view = { 0 };
  ghostty_terminal_get(p->term, GHOSTTY_TERMINAL_DATA_SCROLLBAR, &view);
  LONG seq = p->output_seq;
  if (find.fed && seq == find.fed_seq && view.offset == find.fed_offset && view.total == find.fed_rows &&
      p->cols == find.fed_cols && p->rows == find.fed_height)
    return true;
  /* positions on one screen say nothing about the other */
  if (find.current && active_screen(p) != find.screen) drop_current();
  if (ghostty_search_feed(find.search) != GHOSTTY_SUCCESS) return false;
  find.fed = true;
  find.fed_seq = seq;
  find.fed_offset = view.offset;
  find.fed_rows = view.total;
  find.fed_cols = p->cols;
  find.fed_height = p->rows;
  return true;
}

/* One of the search's lists: all matches (newest first) or those around the
 * view. Caller holds the pane lock and has just fed the search: the entries are
 * only good until the terminal changes. Returns how many. */
static size_t fetch(GhosttySearchData which, List *list) {
  GhosttySelectionBuffer out = { list->at, list->cap, 0 };
  GhosttyResult r = ghostty_search_get(find.search, which, &out);
  if (r == GHOSTTY_OUT_OF_SPACE) {
    size_t cap = out.len + 256;
    GhosttySelection *grown = realloc(list->at, cap * sizeof *grown);
    if (!grown) return 0;
    list->at = grown;
    list->cap = cap;
    out = (GhosttySelectionBuffer){ list->at, list->cap, 0 };
    r = ghostty_search_get(find.search, which, &out);
  }
  return r == GHOSTTY_SUCCESS ? out.len : 0;
}

/* How many of the n matches are newer than `at` (they are in order). */
static size_t newer_than(Pane *p, size_t n, uint64_t at) {
  size_t lo = 0, hi = n;
  while (lo < hi) {
    size_t mid = lo + (hi - lo) / 2;
    uint64_t here = 0;
    if (place(p, &all.at[mid].start, &here) && here > at) lo = mid + 1;
    else hi = mid;
  }
  return lo;
}

static void refresh_counts(void) {
  size_t total = 0, index = find.index;
  GhosttySearchStatus st = GHOSTTY_SEARCH_STATUS_COMPLETE;
  if (ghostty_search_get(find.search, GHOSTTY_SEARCH_DATA_TOTAL_MATCHES, &total) != GHOSTTY_SUCCESS) total = 0;
  bool busy = find.len && ghostty_search_get(find.search, GHOSTTY_SEARCH_DATA_STATUS, &st) == GHOSTTY_SUCCESS &&
              st != GHOSTTY_SEARCH_STATUS_COMPLETE;
  /* only new output moves the current match's position; what the search still
   * finds further back does not. Counting copies every match: ration it. */
  Pane *p = target();
  if (p && find.current && find.stale && (total < 5000 || GetTickCount64() - find.counted >= 500)) {
    uint64_t at;
    pane_lock(p);
    if (feed(p) && current_place(&at)) {
      size_t n = fetch(GHOSTTY_SEARCH_DATA_MATCHES, &all);
      index = newer_than(p, n, at);
    }
    pane_unlock(p);
    find.stale = false;
    find.counted = GetTickCount64();
  }
  if (total == find.total && index == find.index && busy == find.busy) return;
  find.total = total;
  find.index = index;
  find.busy = busy;
  app_redraw();
}

static void set_needle(void) {
  Pane *p = target();
  if (!p) return;
  char utf8[NEEDLE_MAX * 4];
  int n = find.len ? WideCharToMultiByte(CP_UTF8, 0, find.text, find.len, utf8, (int)sizeof utf8, NULL, NULL) : 0;
  GhosttyString needle = { (const uint8_t *)utf8, n > 0 ? (size_t)n : 0 };
  pane_lock(p);
  drop_current();
  if (ghostty_search_set(find.search, GHOSTTY_SEARCH_OPT_NEEDLE, n > 0 ? &needle : NULL) != GHOSTTY_SUCCESS) needle.len = 0;
  pane_unlock(p);
  find.want_select = needle.len != 0;
  find.total = 0;
  find.index = 0;
  find.fed = false;
  find.seen_seq = p->output_seq; /* the search asks to be fed by itself */
  find.stale = false;
  refresh_counts();
  app_redraw();
}

void find_close(void) {
  if (!find.pane) return;
  Pane *p = target();
  /* freeing the search touches the terminal it belongs to */
  if (p) pane_lock(p);
  drop_current();
  ghostty_search_free(find.search);
  if (p) pane_unlock(p);
  free(all.at);
  free(on_screen.at);
  all = on_screen = (List){ NULL, 0 };
  memset(&find, 0, sizeof find);
  app_redraw();
}

void find_forget(Pane *p) {
  if (find.pane != p->id) return;
  drop_current();
  ghostty_search_free(find.search);
  memset(&find, 0, sizeof find);
}

void find_open(Pane *p, bool from_copy) {
  find_close();
  pane_lock(p);
  GhosttyResult r = ghostty_search_new(NULL, &find.search, p->term);
  pane_unlock(p);
  if (r != GHOSTTY_SUCCESS) { find.search = NULL; return; }
  find.pane = p->id;
  find.shown = true;
  find.from_copy = from_copy;
  app_redraw();
}

/* Makes the match starting at `ref` current and brings it into view. */
static bool go_to(Pane *p, const GhosttyGridRef *ref) {
  GhosttyPointCoordinate c;
  GhosttyTerminalScrollbar view;
  if (ghostty_terminal_point_from_grid_ref(p->term, ref, GHOSTTY_POINT_TAG_SCREEN, &c) != GHOSTTY_SUCCESS ||
      ghostty_terminal_get(p->term, GHOSTTY_TERMINAL_DATA_SCROLLBAR, &view) != GHOSTTY_SUCCESS)
    return false;
  GhosttyPoint pt = { .tag = GHOSTTY_POINT_TAG_SCREEN };
  pt.value.coordinate = c;
  GhosttyResult r = find.current ? ghostty_tracked_grid_ref_set(find.current, p->term, pt)
                                 : ghostty_terminal_grid_ref_track(p->term, pt, &find.current);
  if (r != GHOSTTY_SUCCESS) return false;
  find.screen = active_screen(p);
  /* out of view, or under the bar in the top rows: bring it to the middle */
  int64_t row = (int64_t)c.y - (int64_t)view.offset;
  if (row < 3 || row >= (int64_t)view.len) {
    GhosttyTerminalScrollViewport v = { .tag = GHOSTTY_TERMINAL_SCROLL_VIEWPORT_DELTA };
    v.value.delta = (intptr_t)(row - (int64_t)view.len / 2);
    ghostty_terminal_scroll_viewport(p->term, v);
  }
  return true;
}

/* The usual step is to a neighbour on or near the screen, which the library
 * lists cheaply. Only taken when the current match is in that list too, so that
 * nothing can lie between them. */
static bool step_nearby(Pane *p, bool older) {
  uint64_t at, best = 0, here;
  if (!current_place(&at)) return false;
  size_t n = fetch(GHOSTTY_SEARCH_DATA_VIEWPORT_MATCHES, &on_screen);
  bool on = false;
  const GhosttySelection *to = NULL;
  for (size_t i = 0; i < n; i++) {
    if (!place(p, &on_screen.at[i].start, &here)) continue;
    if (here == at) on = true;
    else if (older ? here < at && (!to || here > best) : here > at && (!to || here < best)) {
      to = &on_screen.at[i];
      best = here;
    }
  }
  if (!on || !to || !go_to(p, &to->start)) return false;
  if (older) find.index++;
  else if (find.index) find.index--;
  return true;
}

/* Older (up) or newer (down); wraps around. False when nothing matches. */
bool find_step(bool older) {
  Pane *p = target();
  if (!p || !find.len) return false;
  bool moved = false;
  pane_lock(p);
  bool fed = feed(p);
  if (fed && !find.stale && step_nearby(p, older)) moved = true;
  size_t n = fed && !moved ? fetch(GHOSTTY_SEARCH_DATA_MATCHES, &all) : 0;
  if (n) {
    uint64_t at = 0, here = 0;
    size_t i = older ? 0 : n - 1; /* nothing current yet */
    if (current_place(&at)) {
      i = newer_than(p, n, at);
      bool on = i < n && place(p, &all.at[i].start, &here) && here == at;
      if (older) i = on ? i + 1 : i;
      else i = i ? i - 1 : n - 1;
      if (i >= n) i = 0;
    }
    moved = go_to(p, &all.at[i].start);
    if (moved) {
      find.index = i;
      find.stale = false;
    }
  }
  pane_unlock(p);
  find.want_select = false;
  refresh_counts();
  app_redraw();
  return moved;
}

/* Where the current match starts. Caller holds the pane lock. */
bool find_current(GhosttyGridRef *out) {
  return find.current && ghostty_tracked_grid_ref_snapshot(find.current, out) == GHOSTTY_SUCCESS;
}

bool find_pump(void) {
  Pane *p = target();
  if (!p || !find.len) return false;
  LARGE_INTEGER freq, from, now;
  QueryPerformanceFrequency(&freq);
  QueryPerformanceCounter(&from);
  LONG seq = p->output_seq;
  if (seq != find.seen_seq) { /* new output is only seen by feeding */
    find.seen_seq = seq;
    find.stale = true;
    pane_lock(p);
    feed(p);
    pane_unlock(p);
  }
  GhosttySearchStatus st = GHOSTTY_SEARCH_STATUS_COMPLETE;
  for (;;) {
    if (ghostty_search_get(find.search, GHOSTTY_SEARCH_DATA_STATUS, &st) != GHOSTTY_SUCCESS) return false;
    if (st == GHOSTTY_SEARCH_STATUS_COMPLETE) break;
    GhosttyResult r;
    if (st == GHOSTTY_SEARCH_STATUS_RUNNING) {
      r = ghostty_search_tick(find.search, &st); /* needs no lock */
    } else {
      pane_lock(p);
      r = ghostty_search_feed(find.search);
      pane_unlock(p);
    }
    if (r != GHOSTTY_SUCCESS) return false;
    QueryPerformanceCounter(&now);
    if ((now.QuadPart - from.QuadPart) * 1000 >= (LONGLONG)SLICE_MS * freq.QuadPart) break;
  }
  refresh_counts();
  if (find.want_select && find.total) find_step(true); /* the newest first */
  return st != GHOSTTY_SEARCH_STATUS_COMPLETE;
}

/* Highlights for the visible rows. Caller holds the pane lock: matches are
 * only good until the terminal next changes. */
int find_spans(Pane *p, Span *out, int cap) {
  pane_assert_locked(p);
  if (find.pane != p->id || !find.len) return 0;
  if (!feed(p)) return 0;
  size_t count = fetch(GHOSTTY_SEARCH_DATA_VIEWPORT_MATCHES, &on_screen);
  GhosttyPointCoordinate cur = { 0 };
  bool have_current = find.current &&
                      ghostty_tracked_grid_ref_point(find.current, GHOSTTY_POINT_TAG_VIEWPORT, &cur) == GHOSTTY_SUCCESS;
  int n = 0;
  for (size_t i = 0; i < count; i++) {
    GhosttyPointCoordinate a, b;
    if (ghostty_terminal_point_from_grid_ref(p->term, &on_screen.at[i].start, GHOSTTY_POINT_TAG_VIEWPORT, &a) != GHOSTTY_SUCCESS ||
        ghostty_terminal_point_from_grid_ref(p->term, &on_screen.at[i].end, GHOSTTY_POINT_TAG_VIEWPORT, &b) != GHOSTTY_SUCCESS)
      continue;
    SpanKind kind = have_current && a.x == cur.x && a.y == cur.y ? SPAN_CURRENT : SPAN_MATCH;
    /* a match that wraps covers the end of one row and the start of the next */
    for (uint32_t row = a.y; row <= b.y && (int)row < p->rows && n < cap; row++)
      out[n++] = (Span){ (int)row, row == a.y ? a.x : 0, row == b.y ? b.x : p->cols - 1, kind };
  }
  return n;
}

void find_describe(wchar_t *needle, int needle_cap, wchar_t *count, int count_cap) {
  _snwprintf_s(needle, (size_t)needle_cap, _TRUNCATE, L"%ls", find.text);
  if (!find.len) _snwprintf_s(count, (size_t)count_cap, _TRUNCATE, L"");
  else if (!find.total) _snwprintf_s(count, (size_t)count_cap, _TRUNCATE, find.busy ? L"..." : L"no match");
  else if (find.current)
    _snwprintf_s(count, (size_t)count_cap, _TRUNCATE, L"%zu/%zu%ls", find.index + 1, find.total, find.busy ? L"+" : L"");
  else _snwprintf_s(count, (size_t)count_cap, _TRUNCATE, L"%zu", find.total);
}

static void append(const wchar_t *s, int n) {
  int len = find.len;
  for (int i = 0; i < n && len >= 0 && len < NEEDLE_MAX; i++) {
    if (s[i] == L'\r' || s[i] == L'\n') break; /* one line only */
    if (s[i] >= 0x20 && s[i] != 0x7F) find.text[len++] = s[i];
  }
  if (len == NEEDLE_MAX && IS_HIGH_SURROGATE(find.text[NEEDLE_MAX - 1])) len--;
  if (len >= 0 && len <= NEEDLE_MAX) {
    find.text[len] = 0;
    find.len = len;
  }
  set_needle();
}

/* True when the bar used the key; false leaves it to the key bindings. */
bool find_key(const KeyPress *k) {
  bool ctrl = (k->mods & GHOSTTY_MODS_CTRL) != 0, alt = (k->mods & GHOSTTY_MODS_ALT) != 0;
  bool shift = (k->mods & GHOSTTY_MODS_SHIFT) != 0;
  if ((ctrl && !alt && k->vk == 'V') || (shift && !ctrl && k->vk == VK_INSERT)) {
    wchar_t clip[NEEDLE_MAX + 1];
    append(clip, input_clipboard(clip, NEEDLE_MAX + 1));
    return true;
  }
  switch (k->vk) {
    case VK_ESCAPE: find_close(); return true;
    case VK_RETURN:
      if (find.from_copy) {
        if (find.want_select) find_step(true);
        find.shown = false;
        copy_to_match();
        app_redraw();
      } else find_step(!shift);
      return true;
    case VK_UP: find_step(true); return true;
    case VK_DOWN: find_step(false); return true;
    case VK_BACK:
      if (ctrl) find.len = 0;
      else if (find.len) {
        find.len--;
        if (find.len && IS_LOW_SURROGATE(find.text[find.len])) find.len--;
      }
      find.text[find.len] = 0;
      set_needle();
      return true;
    default: break;
  }
  /* AltGr arrives as Ctrl+Alt with the character it typed */
  if (k->ntext && k->text[0] >= 0x20 && k->text[0] != 0x7F && ctrl == alt) {
    append(k->text, k->ntext);
    return true;
  }
  return !ctrl && !alt; /* a stray key must not reach the program */
}
