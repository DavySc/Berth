/* modes.c - search and copy mode in the window. Everything here happens on the
 * UI thread and on the window's copy of the terminal. */
#include "modes.h"
#include "app.h"
#include "copymode.h"
#include "input.h"
#include "search.h"

#define SLICE_MS 3 /* of searching per turn of the main loop */

static struct {
  int pane;   /* 0: no search */
  bool shown; /* the bar takes the keyboard */
  Search s;
} find;

static struct {
  int pane; /* 0: off */
  CopyMode m;
} copy;

static Pane *find_target(void) { return find.pane ? pane_by_id(find.pane) : NULL; }
static Pane *copy_target(void) { return copy.pane ? pane_by_id(copy.pane) : NULL; }

static uint32_t seq(const Pane *p) { return (uint32_t)p->output_seq; }

/* ------------------------------------------------------------------ search */
bool find_shown(void) { return find.shown; }
int find_pane(void) { return find.pane; }

/* Takes the totals from the search and redraws when they changed. */
static void refresh(void) {
  size_t total = find.s.total, index = find.s.index;
  bool busy = find.s.busy;
  search_progress(&find.s);
  Pane *p = find_target();
  uint64_t now = GetTickCount64();
  if (p && search_recount_due(&find.s, now)) {
    pane_lock(p);
    search_recount(&find.s, p->term, seq(p), now);
    pane_unlock(p);
  }
  if (total != find.s.total || index != find.s.index || busy != find.s.busy) app_redraw();
}

static void restart(void) {
  Pane *p = find_target();
  if (!p) return;
  pane_lock(p);
  search_restart(&find.s, seq(p));
  pane_unlock(p);
  refresh();
  app_redraw();
}

void find_close(void) {
  if (!find.pane) return;
  Pane *p = find_target();
  /* freeing the search touches the terminal it belongs to */
  if (p) pane_lock(p);
  search_close(&find.s);
  if (p) pane_unlock(p);
  find.pane = 0;
  find.shown = false;
  app_redraw();
}

void find_forget(Pane *p) {
  if (find.pane != p->id) return;
  search_close(&find.s);
  find.pane = 0;
  find.shown = false;
}

void find_open(Pane *p, bool from_copy) {
  find_close();
  pane_lock(p);
  bool ok = search_open(&find.s, p->term, from_copy);
  pane_unlock(p);
  if (!ok) return;
  find.pane = p->id;
  find.shown = true;
  app_redraw();
}

bool find_step(bool older) {
  Pane *p = find_target();
  if (!p || !find.s.len) return false;
  pane_lock(p);
  bool moved = search_step(&find.s, p->term, seq(p), older);
  pane_unlock(p);
  refresh();
  app_redraw();
  return moved;
}

bool find_pump(void) {
  Pane *p = find_target();
  if (!p || !find.s.len) return false;
  LARGE_INTEGER freq, from, now;
  QueryPerformanceFrequency(&freq);
  QueryPerformanceCounter(&from);
  if (seq(p) != find.s.seen) {
    pane_lock(p);
    search_output(&find.s, p->term, seq(p));
    pane_unlock(p);
  }
  SearchState st;
  for (;;) {
    st = search_state(&find.s);
    if (st == SEARCH_FAILED) return false;
    if (st == SEARCH_COMPLETE) break;
    bool ok;
    if (st == SEARCH_RUNNING) ok = search_tick(&find.s); /* needs no lock */
    else {
      pane_lock(p);
      ok = search_feed(&find.s);
      pane_unlock(p);
    }
    if (!ok) return false;
    QueryPerformanceCounter(&now);
    if ((now.QuadPart - from.QuadPart) * 1000 >= (LONGLONG)SLICE_MS * freq.QuadPart) break;
  }
  refresh();
  if (find.s.want_select && find.s.total) find_step(true); /* the newest first */
  return st != SEARCH_COMPLETE;
}

int find_spans(Pane *p, Span *out, int cap) {
  pane_assert_locked(p);
  if (find.pane != p->id) return 0;
  return search_spans(&find.s, p->term, seq(p), out, cap);
}

void find_describe(wchar_t *needle, int needle_cap, wchar_t *count, int count_cap) {
  search_describe(&find.s, needle, needle_cap, count, count_cap);
}

/* Puts the copy cursor on the current match. */
static void copy_to_match(void) {
  Pane *p = copy_target();
  if (!p || find.pane != copy.pane) return;
  GhosttyGridRef ref;
  pane_lock(p);
  if (search_current(&find.s, &ref)) copymode_goto(&copy.m, p->term, &ref);
  pane_unlock(p);
  app_redraw();
}

bool find_key(const KeyPress *k) {
  switch (search_key(&find.s, k)) {
    case SEARCH_NOT_MINE: return false;
    case SEARCH_TAKEN: break;
    case SEARCH_EDITED: restart(); break;
    case SEARCH_PASTE: {
      wchar_t clip[SEARCH_NEEDLE_MAX + 1];
      search_type(&find.s, clip, input_clipboard(clip, SEARCH_NEEDLE_MAX + 1));
      restart();
      break;
    }
    case SEARCH_CLOSE: find_close(); break;
    case SEARCH_OLDER: find_step(true); break;
    case SEARCH_NEWER: find_step(false); break;
    case SEARCH_TO_COPY:
      if (find.s.want_select) find_step(true);
      find.shown = false;
      copy_to_match();
      app_redraw();
      break;
  }
  return true;
}

/* ------------------------------------------------------------------ copy mode */
int copy_pane(void) { return copy.pane; }
bool copy_selecting(void) { return copy.m.select != SELECT_NONE; }

static void release(void) {
  copymode_free(&copy.m);
  copy.pane = 0;
}

void copy_forget(Pane *p) {
  if (copy.pane == p->id) release();
}

void copy_end(bool to_bottom) {
  Pane *p = copy_target();
  if (!copy.pane) return;
  if (find.pane == copy.pane) find_close();
  if (p) {
    GhosttyTerminalScrollViewport bottom = { .tag = GHOSTTY_TERMINAL_SCROLL_VIEWPORT_BOTTOM };
    pane_lock(p);
    ghostty_terminal_set(p->term, GHOSTTY_TERMINAL_OPT_SELECTION, NULL);
    if (to_bottom) ghostty_terminal_scroll_viewport(p->term, bottom);
    release();
    pane_unlock(p);
  } else release();
  app_redraw();
}

void copy_start(Pane *p) {
  copy_end(false);
  find_close();
  pane_lock(p);
  if (copymode_start(&copy.m, p->term, seq(p))) copy.pane = p->id;
  pane_unlock(p);
  app_redraw();
}

void copy_follow(Pane *p) {
  pane_assert_locked(p);
  if (copy.pane == p->id) copymode_follow(&copy.m, p->term, seq(p));
}

int copy_spans(Pane *p, Span *out, int cap) {
  pane_assert_locked(p);
  return copy.pane == p->id ? copymode_spans(&copy.m, p->term, out, cap) : 0;
}

bool copy_key(const KeyPress *k) {
  Pane *p = copy_target();
  if (!p) return false;
  pane_lock(p);
  CopyDo what = copymode_key(&copy.m, p->term, k);
  pane_unlock(p);
  switch (what) {
    case COPY_NOT_MINE: return false;
    case COPY_DONE: app_redraw(); break;
    case COPY_LEAVE: copy_end(true); break;
    case COPY_YANK:
      if (input_copy(p)) copy_end(true); /* or keep the selection to try again */
      break;
    case COPY_NOTHING_SELECTED: app_toast(L"Nothing selected: v, V or Ctrl+V starts a selection"); break;
    case COPY_SEARCH: find_open(p, true); break;
    case COPY_NEXT_MATCH:
    case COPY_PREV_MATCH:
      if (find.pane == copy.pane && find_step(what == COPY_NEXT_MATCH)) copy_to_match();
      break;
  }
  return true;
}

/* ------------------------------------------------------------------ both */
void modes_check(void) {
  Pane *p = focused_pane();
  int id = p ? p->id : 0;
  if (copy.pane) {
    bool valid = false;
    if (copy.pane == id) {
      pane_lock(p);
      valid = copymode_valid(&copy.m, p->term);
      pane_unlock(p);
    }
    if (!valid) copy_end(false);
  }
  if (find.pane && find.pane != id) find_close();
}
