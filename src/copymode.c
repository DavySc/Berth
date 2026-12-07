/* copymode.c - select and copy with the keyboard, vi style.
 *
 * The cursor and the other end of the selection are tracked references, so they
 * stay on their text while output scrolls it. Positions are "screen"
 * coordinates: row 0 is the oldest line of scrollback. */
#include "copymode.h"
#include "app.h"
#include "find.h"
#include "term.h"
#include "text.h"

#define ROW_MAX 1000 /* the widest terminal the wire allows */

typedef enum { SELECT_NONE, SELECT_CHARS, SELECT_LINES, SELECT_BLOCK } Select;

static struct {
  int pane; /* 0: off */
  GhosttyTrackedGridRef at, from;
  GhosttyTerminalScreen screen;
  Select select;
  int want_x; /* the column up and down try to keep */
  LONG seen_seq;
} copy;

typedef struct {
  int x, y, cols, rows;      /* cursor, width, rows including scrollback */
  GhosttyTerminalScrollbar view;
} Where;

static Pane *target(void) { return copy.pane ? pane_by_id(copy.pane) : NULL; }

int copy_pane(void) { return copy.pane; }
bool copy_selecting(void) { return copy.select != SELECT_NONE; }

static void release(void) {
  if (copy.at) ghostty_tracked_grid_ref_free(copy.at);
  if (copy.from) ghostty_tracked_grid_ref_free(copy.from);
  memset(&copy, 0, sizeof copy);
}

void copy_forget(Pane *p) {
  if (copy.pane == p->id) release();
}

void copy_end(bool to_bottom) {
  Pane *p = target();
  if (!copy.pane) return;
  if (find_pane() == copy.pane) find_close();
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

/* Everything below up to the key handling runs with the pane lock held. */
static bool locate(Pane *p, Where *w) {
  GhosttyPointCoordinate c;
  GhosttyTerminalScreen screen;
  uint16_t cols = 0;
  if (ghostty_terminal_get(p->term, GHOSTTY_TERMINAL_DATA_ACTIVE_SCREEN, &screen) != GHOSTTY_SUCCESS ||
      screen != copy.screen || /* a full-screen program came or went */
      ghostty_terminal_get(p->term, GHOSTTY_TERMINAL_DATA_COLS, &cols) != GHOSTTY_SUCCESS ||
      ghostty_terminal_get(p->term, GHOSTTY_TERMINAL_DATA_SCROLLBAR, &w->view) != GHOSTTY_SUCCESS ||
      ghostty_tracked_grid_ref_point(copy.at, GHOSTTY_POINT_TAG_SCREEN, &c) != GHOSTTY_SUCCESS)
    return false;
  w->x = c.x;
  w->y = (int)c.y;
  w->cols = cols < ROW_MAX ? cols : ROW_MAX;
  w->rows = (int)w->view.total;
  return w->cols > 0 && w->rows > 0;
}

static GhosttyPoint screen_point(int x, int y) {
  GhosttyPoint pt = { .tag = GHOSTTY_POINT_TAG_SCREEN };
  pt.value.coordinate.x = (uint16_t)x;
  pt.value.coordinate.y = (uint32_t)y;
  return pt;
}

static void keep_visible(Pane *p) {
  Where w;
  if (!locate(p, &w)) return;
  GhosttyTerminalScrollViewport v = { .tag = GHOSTTY_TERMINAL_SCROLL_VIEWPORT_DELTA };
  intptr_t top = (intptr_t)w.view.offset, bottom = top + (intptr_t)w.view.len - 1;
  if (w.y < top) v.value.delta = w.y - top;
  else if (w.y > bottom) v.value.delta = w.y - bottom;
  else return;
  ghostty_terminal_scroll_viewport(p->term, v);
}

/* The terminal's own selection is what gets drawn and copied. */
static void apply_selection(Pane *p) {
  GhosttySelection sel = { 0 };
  GhosttyPointCoordinate a, b;
  Where w;
  if (copy.select == SELECT_NONE || !locate(p, &w) ||
      ghostty_tracked_grid_ref_point(copy.from, GHOSTTY_POINT_TAG_SCREEN, &a) != GHOSTTY_SUCCESS ||
      ghostty_tracked_grid_ref_point(copy.at, GHOSTTY_POINT_TAG_SCREEN, &b) != GHOSTTY_SUCCESS) {
    ghostty_terminal_set(p->term, GHOSTTY_TERMINAL_OPT_SELECTION, NULL);
    return;
  }
  if (copy.select == SELECT_LINES) {
    bool forward = a.y <= b.y;
    a.x = forward ? 0 : (uint16_t)(w.cols - 1);
    b.x = forward ? (uint16_t)(w.cols - 1) : 0;
  }
  if (ghostty_terminal_grid_ref(p->term, screen_point(a.x, (int)a.y), &sel.start) != GHOSTTY_SUCCESS ||
      ghostty_terminal_grid_ref(p->term, screen_point(b.x, (int)b.y), &sel.end) != GHOSTTY_SUCCESS)
    return;
  sel.rectangle = copy.select == SELECT_BLOCK;
  ghostty_terminal_set(p->term, GHOSTTY_TERMINAL_OPT_SELECTION, &sel);
}

static void move_to(Pane *p, int x, int y, int cols, int rows) {
  if (x < 0) x = 0;
  if (x >= cols) x = cols - 1;
  if (y < 0) y = 0;
  if (y >= rows) y = rows - 1;
  ghostty_tracked_grid_ref_set(copy.at, p->term, screen_point(x, y));
}

/* The last column of row y with something in it, or 0. */
static int line_end(const uint32_t *cells, int n) {
  while (n > 1 && (cells[n - 1] == 0 || cells[n - 1] == ' ' || cells[n - 1] == TERM_TAIL)) n--;
  return n - 1;
}

static void word_move(Pane *p, const Where *w, WordMove move) {
  static uint32_t cells[ROW_MAX];
  int x = w->x, y = w->y;
  for (int tries = 0; tries < 200; tries++) { /* across at most this many blank rows */
    int n = term_row(p->term, (uint32_t)y, cells, w->cols, NULL, NULL);
    for (int i = 0; i < n; i++) /* the second half of a wide character belongs to its word */
      if (cells[i] == TERM_TAIL && i) cells[i] = cells[i - 1];
    int to = text_word(cells, n, x, move);
    if (to >= 0) { move_to(p, to, y, w->cols, w->rows); return; }
    int next = move == WORD_PREV ? y - 1 : y + 1;
    if (next < 0 || next >= w->rows) return;
    y = next;
    x = move == WORD_PREV ? w->cols : -1;
  }
}

/* ------------------------------------------------------------------ entry points */
void copy_start(Pane *p) {
  copy_end(false);
  find_close();
  pane_lock(p);
  uint16_t cx = 0, cy = 0;
  GhosttyTerminalScrollbar view = { 0 };
  ghostty_terminal_get(p->term, GHOSTTY_TERMINAL_DATA_CURSOR_X, &cx);
  ghostty_terminal_get(p->term, GHOSTTY_TERMINAL_DATA_CURSOR_Y, &cy);
  ghostty_terminal_get(p->term, GHOSTTY_TERMINAL_DATA_SCROLLBAR, &view);
  GhosttyPoint pt = { .tag = GHOSTTY_POINT_TAG_ACTIVE };
  pt.value.coordinate.x = cx;
  pt.value.coordinate.y = cy;
  if (view.offset + view.len < view.total) { /* scrolled back: start on what is visible */
    pt.tag = GHOSTTY_POINT_TAG_VIEWPORT;
    pt.value.coordinate.x = 0;
    pt.value.coordinate.y = view.len ? (uint32_t)view.len - 1 : 0;
  }
  ghostty_terminal_set(p->term, GHOSTTY_TERMINAL_OPT_SELECTION, NULL);
  if (ghostty_terminal_get(p->term, GHOSTTY_TERMINAL_DATA_ACTIVE_SCREEN, &copy.screen) == GHOSTTY_SUCCESS &&
      ghostty_terminal_grid_ref_track(p->term, pt, &copy.at) == GHOSTTY_SUCCESS) {
    copy.pane = p->id;
    copy.want_x = pt.value.coordinate.x;
    copy.seen_seq = p->output_seq;
  } else release();
  pane_unlock(p);
  app_redraw();
}

void copy_to_match(void) {
  Pane *p = target();
  if (!p || find_pane() != copy.pane) return;
  GhosttyGridRef ref;
  GhosttyPointCoordinate c;
  Where w;
  pane_lock(p);
  if (find_current(&ref) && locate(p, &w) &&
      ghostty_terminal_point_from_grid_ref(p->term, &ref, GHOSTTY_POINT_TAG_SCREEN, &c) == GHOSTTY_SUCCESS) {
    move_to(p, c.x, (int)c.y, w.cols, w.rows);
    copy.want_x = c.x;
    apply_selection(p);
    keep_visible(p);
  }
  pane_unlock(p);
  app_redraw();
}

void copy_follow(Pane *p) {
  if (copy.pane != p->id) return;
  Where w;
  if (!locate(p, &w)) return;
  LONG seq = p->output_seq;
  if (seq != copy.seen_seq) { /* output must not carry the cursor out of view */
    copy.seen_seq = seq;
    keep_visible(p);
  }
  apply_selection(p);
}

/* The cursor's cell. Pane lock held. */
int copy_spans(Pane *p, Span *out, int cap) {
  if (copy.pane != p->id) return 0;
  Where w;
  if (!locate(p, &w)) return 0;
  GhosttyPointCoordinate c;
  if (cap < 1 || ghostty_tracked_grid_ref_point(copy.at, GHOSTTY_POINT_TAG_VIEWPORT, &c) != GHOSTTY_SUCCESS ||
      (int)c.y >= p->rows)
    return 0;
  out[0] = (Span){ (int)c.y, c.x, c.x, SPAN_CURSOR };
  return 1;
}

/* True while the screen the cursor was on is still the one shown. */
bool copy_valid(void) {
  Pane *p = target();
  if (!p) return false;
  Where w;
  pane_lock(p);
  bool ok = locate(p, &w);
  pane_unlock(p);
  return ok;
}

static void yank(Pane *p) {
  if (copy.select == SELECT_NONE) {
    app_toast(L"Nothing selected: v, V or Ctrl+V starts a selection");
    return;
  }
  pane_lock(p);
  apply_selection(p);
  pane_unlock(p);
  if (input_copy(p)) copy_end(true); /* or keep the selection to try again */
}

static void toggle(Pane *p, Select kind) {
  if (copy.select == kind) copy.select = SELECT_NONE;
  else {
    if (copy.select == SELECT_NONE) {
      GhosttyPointCoordinate c;
      if (ghostty_tracked_grid_ref_point(copy.at, GHOSTTY_POINT_TAG_SCREEN, &c) != GHOSTTY_SUCCESS) return;
      if (copy.from) ghostty_tracked_grid_ref_free(copy.from);
      copy.from = NULL;
      if (ghostty_terminal_grid_ref_track(p->term, screen_point(c.x, (int)c.y), &copy.from) != GHOSTTY_SUCCESS) return;
    }
    copy.select = kind;
  }
}

typedef enum {
  M_NONE, M_LEFT, M_RIGHT, M_UP, M_DOWN, M_START, M_FIRST, M_END, M_WORD, M_BACK, M_WORD_END,
  M_TOP, M_BOTTOM, M_PAGE_UP, M_PAGE_DOWN, M_HALF_UP, M_HALF_DOWN, M_HIGH, M_MIDDLE, M_LOW
} Motion;

static Motion motion_of(const KeyPress *k, bool ctrl) {
  if (ctrl) return k->vk == 'U' ? M_HALF_UP : k->vk == 'D' ? M_HALF_DOWN : M_NONE;
  switch (k->vk) {
    case VK_LEFT: return M_LEFT;
    case VK_RIGHT: return M_RIGHT;
    case VK_UP: return M_UP;
    case VK_DOWN: return M_DOWN;
    case VK_HOME: return M_START;
    case VK_END: return M_END;
    case VK_PRIOR: return M_PAGE_UP;
    case VK_NEXT: return M_PAGE_DOWN;
    default: break;
  }
  switch (k->ntext ? k->text[0] : 0) {
    case L'h': return M_LEFT;
    case L'l': return M_RIGHT;
    case L'k': return M_UP;
    case L'j': return M_DOWN;
    case L'0': return M_START;
    case L'^': return M_FIRST;
    case L'$': return M_END;
    case L'w': return M_WORD;
    case L'b': return M_BACK;
    case L'e': return M_WORD_END;
    case L'g': return M_TOP;
    case L'G': return M_BOTTOM;
    case L'H': return M_HIGH;
    case L'M': return M_MIDDLE;
    case L'L': return M_LOW;
    default: return M_NONE;
  }
}

static void motion(Pane *p, Motion m) {
  static uint32_t cells[ROW_MAX];
  Where w;
  if (!locate(p, &w)) return;
  int page = (int)w.view.len > 1 ? (int)w.view.len - 1 : 1, top = (int)w.view.offset;
  int x = w.x, y = w.y;
  bool vertical = false;
  switch (m) {
    case M_WORD: word_move(p, &w, WORD_NEXT); goto done;
    case M_BACK: word_move(p, &w, WORD_PREV); goto done;
    case M_WORD_END: word_move(p, &w, WORD_END); goto done;
    case M_LEFT:
      x--;
      if (x > 0 && term_row(p->term, (uint32_t)y, cells, w.cols, NULL, NULL) > x && cells[x] == TERM_TAIL) x--;
      break;
    case M_RIGHT:
      x++;
      if (x < w.cols - 1 && term_row(p->term, (uint32_t)y, cells, w.cols, NULL, NULL) > x && cells[x] == TERM_TAIL) x++;
      break;
    case M_UP: y--; vertical = true; break;
    case M_DOWN: y++; vertical = true; break;
    case M_PAGE_UP: y -= page; vertical = true; break;
    case M_PAGE_DOWN: y += page; vertical = true; break;
    case M_HALF_UP: y -= page / 2 + 1; vertical = true; break;
    case M_HALF_DOWN: y += page / 2 + 1; vertical = true; break;
    case M_TOP: y = 0; x = 0; break;
    case M_BOTTOM: y = w.rows - 1; x = 0; break;
    case M_HIGH: y = top; break;
    case M_MIDDLE: y = top + (int)w.view.len / 2; break;
    case M_LOW: y = top + (int)w.view.len - 1; break;
    case M_START: x = 0; break;
    case M_FIRST:
    case M_END: {
      int n = term_row(p->term, (uint32_t)y, cells, w.cols, NULL, NULL);
      if (m == M_END) x = line_end(cells, n);
      else for (x = 0; x < n - 1 && (cells[x] == 0 || cells[x] == ' '); x++) {}
      break;
    }
    default: return;
  }
  move_to(p, vertical ? copy.want_x : x, y, w.cols, w.rows);
done:
  if (!vertical && locate(p, &w)) copy.want_x = w.x;
}

/* True when copy mode used the key; false leaves it to the key bindings. */
bool copy_key(const KeyPress *k) {
  Pane *p = target();
  if (!p) return false;
  bool ctrl = (k->mods & GHOSTTY_MODS_CTRL) != 0, alt = (k->mods & GHOSTTY_MODS_ALT) != 0;
  bool shift = (k->mods & GHOSTTY_MODS_SHIFT) != 0;
  if (alt && !(ctrl && k->ntext)) return false;
  if (ctrl && !alt) {
    if (shift) return false;
    if (k->vk == 'C') { yank(p); return true; }
    if (k->vk != 'U' && k->vk != 'D' && k->vk != 'V') return false;
  }
  wchar_t c = !ctrl && k->ntext ? k->text[0] : 0;
  if (k->vk == VK_ESCAPE) {
    if (copy.select == SELECT_NONE) { copy_end(true); return true; }
    copy.select = SELECT_NONE;
  } else if (c == L'q') { copy_end(true); return true; }
  else if (c == L'y') { yank(p); return true; }
  else if (k->vk == VK_RETURN) {
    if (copy.select == SELECT_NONE) copy_end(true);
    else yank(p);
    return true;
  } else if (c == L'/' || c == L'?') { find_open(p, true); return true; }
  else if (c == L'n' || c == L'N') {
    if (find_pane() == copy.pane && find_step(c == L'n')) copy_to_match();
    return true;
  }
  pane_lock(p);
  if (c == L'v') toggle(p, SELECT_CHARS);
  else if (c == L'V') toggle(p, SELECT_LINES);
  else if (ctrl && k->vk == 'V') toggle(p, SELECT_BLOCK);
  else motion(p, motion_of(k, ctrl && !alt));
  apply_selection(p);
  keep_visible(p);
  pane_unlock(p);
  app_redraw();
  return true;
}
