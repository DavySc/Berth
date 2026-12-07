/* copymode.c - the copy cursor.
 *
 * The cursor and the other end of the selection are tracked references, so they
 * stay on their text while output scrolls it. Positions are "screen"
 * coordinates: row 0 is the oldest line of scrollback. */
#include "copymode.h"
#include "term.h"
#include "text.h"
#include <string.h>

#define ROW_MAX 1000 /* the widest terminal the wire allows */

typedef struct {
  int x, y, cols, rows;      /* cursor, width, rows including scrollback */
  GhosttyTerminalScrollbar view;
} Where;

static bool locate(const CopyMode *c, GhosttyTerminal t, Where *w) {
  GhosttyPointCoordinate at;
  GhosttyTerminalScreen screen;
  uint16_t cols = 0;
  if (ghostty_terminal_get(t, GHOSTTY_TERMINAL_DATA_ACTIVE_SCREEN, &screen) != GHOSTTY_SUCCESS ||
      screen != c->screen || /* a full-screen program came or went */
      ghostty_terminal_get(t, GHOSTTY_TERMINAL_DATA_COLS, &cols) != GHOSTTY_SUCCESS ||
      ghostty_terminal_get(t, GHOSTTY_TERMINAL_DATA_SCROLLBAR, &w->view) != GHOSTTY_SUCCESS ||
      ghostty_tracked_grid_ref_point(c->at, GHOSTTY_POINT_TAG_SCREEN, &at) != GHOSTTY_SUCCESS)
    return false;
  w->x = at.x;
  w->y = (int)at.y;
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

static void keep_visible(const CopyMode *c, GhosttyTerminal t) {
  Where w;
  if (!locate(c, t, &w)) return;
  GhosttyTerminalScrollViewport v = { .tag = GHOSTTY_TERMINAL_SCROLL_VIEWPORT_DELTA };
  intptr_t top = (intptr_t)w.view.offset, bottom = top + (intptr_t)w.view.len - 1;
  if (w.y < top) v.value.delta = w.y - top;
  else if (w.y > bottom) v.value.delta = w.y - bottom;
  else return;
  ghostty_terminal_scroll_viewport(t, v);
}

/* The terminal's own selection is what gets drawn and copied. */
static void apply_selection(const CopyMode *c, GhosttyTerminal t) {
  GhosttySelection sel = { 0 };
  GhosttyPointCoordinate a, b;
  Where w;
  if (c->select == SELECT_NONE || !locate(c, t, &w) ||
      ghostty_tracked_grid_ref_point(c->from, GHOSTTY_POINT_TAG_SCREEN, &a) != GHOSTTY_SUCCESS ||
      ghostty_tracked_grid_ref_point(c->at, GHOSTTY_POINT_TAG_SCREEN, &b) != GHOSTTY_SUCCESS) {
    ghostty_terminal_set(t, GHOSTTY_TERMINAL_OPT_SELECTION, NULL);
    return;
  }
  if (c->select == SELECT_LINES) {
    bool forward = a.y <= b.y;
    a.x = forward ? 0 : (uint16_t)(w.cols - 1);
    b.x = forward ? (uint16_t)(w.cols - 1) : 0;
  }
  if (ghostty_terminal_grid_ref(t, screen_point(a.x, (int)a.y), &sel.start) != GHOSTTY_SUCCESS ||
      ghostty_terminal_grid_ref(t, screen_point(b.x, (int)b.y), &sel.end) != GHOSTTY_SUCCESS)
    return;
  sel.rectangle = c->select == SELECT_BLOCK;
  ghostty_terminal_set(t, GHOSTTY_TERMINAL_OPT_SELECTION, &sel);
}

static void move_to(CopyMode *c, GhosttyTerminal t, int x, int y, int cols, int rows) {
  if (x < 0) x = 0;
  if (x >= cols) x = cols - 1;
  if (y < 0) y = 0;
  if (y >= rows) y = rows - 1;
  ghostty_tracked_grid_ref_set(c->at, t, screen_point(x, y));
}

/* The last column of row y with something in it, or 0. */
static int line_end(const uint32_t *cells, int n) {
  while (n > 1 && (cells[n - 1] == 0 || cells[n - 1] == ' ' || cells[n - 1] == TERM_TAIL)) n--;
  return n - 1;
}

static void word_move(CopyMode *c, GhosttyTerminal t, const Where *w, WordMove move) {
  static uint32_t cells[ROW_MAX];
  int x = w->x, y = w->y;
  for (int tries = 0; tries < 200; tries++) { /* across at most this many blank rows */
    int n = term_row(t, (uint32_t)y, cells, w->cols, NULL, NULL);
    for (int i = 0; i < n; i++) /* the second half of a wide character belongs to its word */
      if (cells[i] == TERM_TAIL && i) cells[i] = cells[i - 1];
    int to = text_word(cells, n, x, move);
    if (to >= 0) { move_to(c, t, to, y, w->cols, w->rows); return; }
    int next = move == WORD_PREV ? y - 1 : y + 1;
    if (next < 0 || next >= w->rows) return;
    y = next;
    x = move == WORD_PREV ? w->cols : -1;
  }
}

static void toggle(CopyMode *c, GhosttyTerminal t, CopySelect kind) {
  if (c->select == kind) c->select = SELECT_NONE;
  else {
    if (c->select == SELECT_NONE) {
      GhosttyPointCoordinate at;
      if (ghostty_tracked_grid_ref_point(c->at, GHOSTTY_POINT_TAG_SCREEN, &at) != GHOSTTY_SUCCESS) return;
      if (c->from) ghostty_tracked_grid_ref_free(c->from);
      c->from = NULL;
      if (ghostty_terminal_grid_ref_track(t, screen_point(at.x, (int)at.y), &c->from) != GHOSTTY_SUCCESS) return;
    }
    c->select = kind;
  }
}

typedef enum {
  M_NONE, M_LEFT, M_RIGHT, M_UP, M_DOWN, M_START, M_FIRST, M_END, M_WORD, M_BACK, M_WORD_END,
  M_TOP, M_BOTTOM, M_PAGE_UP, M_PAGE_DOWN, M_HALF_UP, M_HALF_DOWN, M_HIGH, M_MIDDLE, M_LOW
} Motion;

static Motion motion_of(const KeyPress *k, bool ctrl) {
  if (ctrl) return k->key == GHOSTTY_KEY_U ? M_HALF_UP : k->key == GHOSTTY_KEY_D ? M_HALF_DOWN : M_NONE;
  switch (k->key) {
    case GHOSTTY_KEY_ARROW_LEFT: return M_LEFT;
    case GHOSTTY_KEY_ARROW_RIGHT: return M_RIGHT;
    case GHOSTTY_KEY_ARROW_UP: return M_UP;
    case GHOSTTY_KEY_ARROW_DOWN: return M_DOWN;
    case GHOSTTY_KEY_HOME: return M_START;
    case GHOSTTY_KEY_END: return M_END;
    case GHOSTTY_KEY_PAGE_UP: return M_PAGE_UP;
    case GHOSTTY_KEY_PAGE_DOWN: return M_PAGE_DOWN;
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

static void motion(CopyMode *c, GhosttyTerminal t, Motion m) {
  static uint32_t cells[ROW_MAX];
  Where w;
  if (!locate(c, t, &w)) return;
  int page = (int)w.view.len > 1 ? (int)w.view.len - 1 : 1, top = (int)w.view.offset;
  int x = w.x, y = w.y;
  bool vertical = false;
  switch (m) {
    case M_WORD: word_move(c, t, &w, WORD_NEXT); goto done;
    case M_BACK: word_move(c, t, &w, WORD_PREV); goto done;
    case M_WORD_END: word_move(c, t, &w, WORD_END); goto done;
    case M_LEFT:
      x--;
      if (x > 0 && term_row(t, (uint32_t)y, cells, w.cols, NULL, NULL) > x && cells[x] == TERM_TAIL) x--;
      break;
    case M_RIGHT:
      x++;
      if (x < w.cols - 1 && term_row(t, (uint32_t)y, cells, w.cols, NULL, NULL) > x && cells[x] == TERM_TAIL) x++;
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
      int n = term_row(t, (uint32_t)y, cells, w.cols, NULL, NULL);
      if (m == M_END) x = line_end(cells, n);
      else for (x = 0; x < n - 1 && (cells[x] == 0 || cells[x] == ' '); x++) {}
      break;
    }
    default: return;
  }
  move_to(c, t, vertical ? c->want_x : x, y, w.cols, w.rows);
done:
  if (!vertical && locate(c, t, &w)) c->want_x = w.x;
}

/* ------------------------------------------------------------------ entry points */
bool copymode_start(CopyMode *c, GhosttyTerminal t, uint32_t output_seq) {
  uint16_t cx = 0, cy = 0;
  GhosttyTerminalScrollbar view = { 0 };
  ghostty_terminal_get(t, GHOSTTY_TERMINAL_DATA_CURSOR_X, &cx);
  ghostty_terminal_get(t, GHOSTTY_TERMINAL_DATA_CURSOR_Y, &cy);
  ghostty_terminal_get(t, GHOSTTY_TERMINAL_DATA_SCROLLBAR, &view);
  GhosttyPoint pt = { .tag = GHOSTTY_POINT_TAG_ACTIVE };
  pt.value.coordinate.x = cx;
  pt.value.coordinate.y = cy;
  if (view.offset + view.len < view.total) { /* scrolled back: start on what is visible */
    pt.tag = GHOSTTY_POINT_TAG_VIEWPORT;
    pt.value.coordinate.x = 0;
    pt.value.coordinate.y = view.len ? (uint32_t)view.len - 1 : 0;
  }
  ghostty_terminal_set(t, GHOSTTY_TERMINAL_OPT_SELECTION, NULL);
  if (ghostty_terminal_get(t, GHOSTTY_TERMINAL_DATA_ACTIVE_SCREEN, &c->screen) != GHOSTTY_SUCCESS ||
      ghostty_terminal_grid_ref_track(t, pt, &c->at) != GHOSTTY_SUCCESS) {
    copymode_free(c);
    return false;
  }
  c->want_x = pt.value.coordinate.x;
  c->seen = output_seq;
  return true;
}

void copymode_free(CopyMode *c) {
  if (c->at) ghostty_tracked_grid_ref_free(c->at);
  if (c->from) ghostty_tracked_grid_ref_free(c->from);
  memset(c, 0, sizeof *c);
}

void copymode_goto(CopyMode *c, GhosttyTerminal t, const GhosttyGridRef *ref) {
  GhosttyPointCoordinate to;
  Where w;
  if (!locate(c, t, &w) ||
      ghostty_terminal_point_from_grid_ref(t, ref, GHOSTTY_POINT_TAG_SCREEN, &to) != GHOSTTY_SUCCESS)
    return;
  move_to(c, t, to.x, (int)to.y, w.cols, w.rows);
  c->want_x = to.x;
  apply_selection(c, t);
  keep_visible(c, t);
}

void copymode_follow(CopyMode *c, GhosttyTerminal t, uint32_t output_seq) {
  Where w;
  if (!c->at || !locate(c, t, &w)) return;
  if (output_seq != c->seen) {
    c->seen = output_seq;
    keep_visible(c, t);
  }
  apply_selection(c, t);
}

bool copymode_valid(const CopyMode *c, GhosttyTerminal t) {
  Where w;
  return c->at && locate(c, t, &w);
}

int copymode_spans(const CopyMode *c, GhosttyTerminal t, Span *out, int cap) {
  Where w;
  GhosttyPointCoordinate at;
  if (cap < 1 || !c->at || !locate(c, t, &w) ||
      ghostty_tracked_grid_ref_point(c->at, GHOSTTY_POINT_TAG_VIEWPORT, &at) != GHOSTTY_SUCCESS ||
      at.y >= w.view.len)
    return 0;
  out[0] = (Span){ (int)at.y, at.x, at.x, SPAN_CURSOR };
  return 1;
}

static CopyDo yank(const CopyMode *c, GhosttyTerminal t) {
  if (c->select == SELECT_NONE) return COPY_NOTHING_SELECTED;
  apply_selection(c, t);
  return COPY_YANK;
}

CopyDo copymode_key(CopyMode *c, GhosttyTerminal t, const KeyPress *k) {
  bool ctrl = (k->mods & GHOSTTY_MODS_CTRL) != 0, alt = (k->mods & GHOSTTY_MODS_ALT) != 0;
  bool shift = (k->mods & GHOSTTY_MODS_SHIFT) != 0;
  if (!c->at || (alt && !(ctrl && k->ntext))) return COPY_NOT_MINE; /* AltGr types a character */
  if (ctrl && !alt) {
    if (shift) return COPY_NOT_MINE;
    if (k->key == GHOSTTY_KEY_C) return yank(c, t);
    if (k->key != GHOSTTY_KEY_U && k->key != GHOSTTY_KEY_D && k->key != GHOSTTY_KEY_V) return COPY_NOT_MINE;
  }
  wchar_t ch = !ctrl && k->ntext ? k->text[0] : 0;
  if (k->key == GHOSTTY_KEY_ESCAPE) {
    if (c->select == SELECT_NONE) return COPY_LEAVE;
    c->select = SELECT_NONE;
  } else if (ch == L'q') return COPY_LEAVE;
  else if (ch == L'y') return yank(c, t);
  else if (k->key == GHOSTTY_KEY_ENTER) return c->select == SELECT_NONE ? COPY_LEAVE : yank(c, t);
  else if (ch == L'/' || ch == L'?') return COPY_SEARCH;
  else if (ch == L'n') return COPY_NEXT_MATCH;
  else if (ch == L'N') return COPY_PREV_MATCH;
  else if (ch == L'v') toggle(c, t, SELECT_CHARS);
  else if (ch == L'V') toggle(c, t, SELECT_LINES);
  else if (ctrl && k->key == GHOSTTY_KEY_V) toggle(c, t, SELECT_BLOCK);
  else motion(c, t, motion_of(k, ctrl && !alt));
  apply_selection(c, t);
  keep_visible(c, t);
  return COPY_DONE;
}
