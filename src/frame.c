/* frame.c - panes, tab bar, status bar, settings panel: a FrameInput turned into
 * rectangles and glyphs. Every function gets the canvas it draws on; there is
 * no state of its own, so the same input always gives the same picture. */
#include "frame.h"
#include "check.h"
#include "text.h"
#include "theme.h"
#include <stdio.h>
#include <string.h>
#include <wchar.h>

typedef struct {
  const FrameInput *in;
  const Painter *paint;
  FrameHits *hits;
  FrameBoxes at;
  const Theme *th;
} Canvas;

typedef enum { ALIGN_LEFT, ALIGN_CENTER, ALIGN_RIGHT } Align;

/* ------------------------------------------------------------------ colors */
static uint32_t rgb(unsigned r, unsigned g, unsigned b) { return r | g << 8 | b << 16; }
/* a theme's 0xRRGGBB */
static uint32_t cref(uint32_t c) { return rgb((c >> 16) & 255, (c >> 8) & 255, c & 255); }
static unsigned red(uint32_t c) { return c & 255; }
static unsigned green(uint32_t c) { return (c >> 8) & 255; }
static unsigned blue(uint32_t c) { return (c >> 16) & 255; }

/* t percent of the way from a to b */
static uint32_t mix(uint32_t a, uint32_t b, unsigned t) {
  return rgb((red(a) * (100 - t) + red(b) * t) / 100, (green(a) * (100 - t) + green(b) * t) / 100,
             (blue(a) * (100 - t) + blue(b) * t) / 100);
}

/* ------------------------------------------------------------------ geometry */
/* as MulDiv does it: to the nearest */
int frame_scale(int px, int dpi) { return (px * dpi + (px < 0 ? -48 : 48)) / 96; }

static Box shrink(Box b, int left, int top, int right, int bottom) {
  b.x += left;
  b.y += top;
  b.w -= left + right;
  b.h -= top + bottom;
  if (b.w < 0) b.w = 0;
  if (b.h < 0) b.h = 0;
  return b;
}

FrameBoxes frame_boxes(const Settings *s, int width, int height, int dpi, int ntabs) {
  FrameBoxes b = { 0 };
  bool soft = s->ui_style == STYLE_SOFT;
  int status = s->status_bar ? frame_scale(24, dpi) : 0;
  if (s->tab_single != SINGLE_HIDE || ntabs > 1) {
    /* a sidebar runs the full height; the status bar starts next to it */
    if (s->tab_bar == TABS_LEFT) {
      b.tabbar = (Box){ 0, 0, frame_scale(soft ? 200 : 190, dpi), height };
    } else {
      int h = frame_scale(soft ? 38 : 30, dpi);
      b.tabbar = (Box){ 0, s->tab_bar == TABS_TOP ? 0 : height - status - h, width, h };
    }
  }
  int left = s->tab_bar == TABS_LEFT ? b.tabbar.w : 0;
  b.statusbar = (Box){ left, height - status, width - left, status };

  /* the space the two bars leave over */
  Box body = { 0, 0, width, height - status };
  if (b.tabbar.w) {
    if (s->tab_bar == TABS_LEFT) { body.x += b.tabbar.w; body.w -= b.tabbar.w; }
    else if (s->tab_bar == TABS_TOP) { body.y += b.tabbar.h; body.h -= b.tabbar.h; }
    else body.h -= b.tabbar.h;
  }
  body = shrink(body, 0, 0, 0, 0);
  b.area = body;
  if (s->tab_line == LINE_CARD) {
    int m = frame_scale(6, dpi);
    /* no margin where a bar already leaves room of its own */
    bool beside = b.tabbar.w && s->tab_bar == TABS_LEFT, above = b.tabbar.w && s->tab_bar == TABS_TOP;
    bool below = s->status_bar || (b.tabbar.w && s->tab_bar == TABS_BOTTOM);
    b.card = shrink(body, beside ? 0 : m, above ? 0 : m, m, below ? 0 : m);
    int in = frame_scale(5, dpi); /* keeps the panes' square corners off the round ones */
    b.area = shrink(b.card, in, in, in, in);
  }
  return b;
}

int frame_divider_gap(const Settings *s, int dpi) {
  return frame_scale(s->divider == DIVIDER_THICK ? 4 : s->divider == DIVIDER_GAP ? 10 : 1, dpi);
}

static int hairline_at(int dpi) { int t = frame_scale(1, dpi); return t > 0 ? t : 1; }

int frame_dividers(const Settings *s, int dpi, const Layout *l, const FrameBoxes *f, Box out[LAYOUT_MAX_NODES]) {
  Box area = f->area, card = f->card, status = f->statusbar;
  int left = area.x, top = area.y, right = area.x + area.w, bottom = area.y + area.h;
  if (card.w) { /* to the card's outline */
    int t = hairline_at(dpi);
    left = card.x + t;
    top = card.y + t;
    right = card.x + card.w - t;
    bottom = card.y + card.h - t;
  } else if (status.h && !(f->tabbar.w && s->tab_bar == TABS_BOTTOM)) {
    bottom = status.y + status.h; /* the status bar has no line of its own */
  }
  int n = 0;
  for (int i = 0; i < LAYOUT_MAX_NODES; i++) {
    const Node *nd = &l->node[i];
    if (!nd->used || nd->a < 0) continue;
    Box a = l->node[nd->a].box, b = l->node[nd->b].box, d = nd->box;
    if (nd->side_by_side) {
      d.x = a.x + a.w;
      d.w = b.x - d.x;
      if (nd->box.y + nd->box.h == area.y + area.h) d.h = bottom - d.y;
      if (nd->box.y == area.y) { d.h += d.y - top; d.y = top; }
    } else {
      d.y = a.y + a.h;
      d.h = b.y - d.y;
      if (nd->box.x + nd->box.w == area.x + area.w) d.w = right - d.x;
      if (nd->box.x == area.x) { d.w += d.x - left; d.x = left; }
    }
    out[n++] = d;
  }
  return n;
}

/* ------------------------------------------------------------------ canvas */
static int scale(const Canvas *c, int px) { return frame_scale(px, c->in->dpi); }
static int hairline(const Canvas *c) { return hairline_at(c->in->dpi); }

static void fill(Canvas *c, int x, int y, int w, int h, uint32_t color) {
  c->paint->quad(x, y, w, h, FRAME_SOLID, 0, color);
}

static void rounded(Canvas *c, Box b, int radius, uint32_t color) {
  c->paint->round(b.x, b.y, b.w, b.h, radius, 0, color, 255);
}

static void panel(Canvas *c, Box b, int radius, uint32_t inside, uint32_t edge) {
  int t = hairline(c);
  rounded(c, b, radius, edge);
  rounded(c, (Box){ b.x + t, b.y + t, b.w - 2 * t, b.h - 2 * t }, radius - t, inside);
}

static void shadow(Canvas *c, Box b, int radius, int blur, uint32_t bg) {
  /* a light theme needs much less to read as depth */
  int alpha = red(bg) + green(bg) + blue(bg) > 384 ? 45 : 130;
  c->paint->round(b.x, b.y + blur / 3, b.w, b.h, radius, blur, 0, alpha);
}

static void outline(Canvas *c, Box b, int t, uint32_t color) {
  fill(c, b.x, b.y, b.w, t, color);
  fill(c, b.x, b.y + b.h - t, b.w, t, color);
  fill(c, b.x, b.y, t, b.h, color);
  fill(c, b.x + b.w - t, b.y, t, b.h, color);
}

static void put_glyph(Canvas *c, const Glyph *g, int x, int y, uint32_t color) {
  if (g->w) c->paint->quad(x + g->ox, y + g->oy, g->w, g->h, g->u, g->v, color);
}

/* ------------------------------------------------------------------ chrome text */
static uint32_t next_codepoint(const wchar_t **s) {
  uint32_t c = *(*s)++;
  if (c >= 0xD800 && c <= 0xDBFF && **s >= 0xDC00 && **s <= 0xDFFF)
    c = 0x10000 + ((c - 0xD800) << 10) + (*(*s)++ - 0xDC00);
  return c;
}

static int text_width(Canvas *c, const wchar_t *s, bool bold) {
  int w = 0;
  while (*s) w += c->paint->ui(next_codepoint(&s), bold)->advance;
  return w;
}

/* Chrome text at (x, y), cut off with an ellipsis past max_w. */
static void draw_text(Canvas *c, int x, int y, int max_w, const wchar_t *s, bool bold, uint32_t color) {
  const Glyph *dots = NULL;
  int pen = 0;
  if (text_width(c, s, bold) > max_w) {
    dots = c->paint->ui(0x2026, bold);
    max_w -= dots->advance;
  }
  while (*s) {
    const Glyph *g = c->paint->ui(next_codepoint(&s), bold);
    if (pen + g->advance > max_w) break;
    put_glyph(c, g, x + pen, y, color);
    pen += g->advance;
  }
  if (dots && max_w >= 0) put_glyph(c, dots, x + pen, y, color);
}

/* One line of text, centred vertically in the box. */
static void label(Canvas *c, Box r, const wchar_t *s, bool bold, uint32_t color, Align align) {
  if (r.w <= 0) return;
  int x = r.x;
  if (align != ALIGN_LEFT) {
    int w = text_width(c, s, bold);
    if (w < r.w) x += align == ALIGN_RIGHT ? r.w - w : (r.w - w) / 2;
  }
  draw_text(c, x, r.y + (r.h - c->paint->ui_height) / 2, r.w, s, bold, color);
}

static void keycap(Canvas *c, int right, int mid_y, const wchar_t *keys, uint32_t base, uint32_t fg) {
  int w = text_width(c, keys, false) + scale(c, 12), h = c->paint->ui_height + scale(c, 2);
  Box b = { right - w, mid_y - h / 2, w, h };
  panel(c, b, scale(c, 5), mix(base, fg, 8), mix(base, fg, 18));
  label(c, b, keys, false, mix(fg, base, 25), ALIGN_CENTER);
}

/* ------------------------------------------------------------------ the grid */
static void cursor_shape(Canvas *c, FrameCursor style, int x, int y, int w, uint32_t color) {
  int t = scale(c, 2), cell_h = c->in->cell_h;
  if (style == CURSOR_BAR) fill(c, x, y, t, cell_h, color);
  else if (style == CURSOR_UNDERLINE) fill(c, x, y + cell_h - t, w, t, color);
  else if (style == CURSOR_HOLLOW) outline(c, (Box){ x, y, w, cell_h }, scale(c, 1), color);
}

#define ROW_CELLS 1024 /* as wide as a row is drawn */

/* The colors of one row's cells, with everything laid over them. */
typedef struct { uint32_t fg, bg; uint8_t underline; } Look;

static void grid(Canvas *c, const PaneView *p, unsigned dim) {
  const FrameInput *in = c->in;
  bool focused = p->focused && in->window_focused;
  bool cursor = p->cursor_shown && !(focused && p->cursor_blinks && !in->cursor_on);
  FrameCursor style = focused || (in->scripted && p->focused) ? p->cursor : CURSOR_HOLLOW;

  fill(c, p->grid.x, p->grid.y, p->grid.w, p->grid.h, p->bg);
  int line = hairline(c);

  for (int row = 0; row < p->nrows && row < p->rows; row++) {
    const FrameCell *cells = p->cells + (size_t)row * (size_t)p->stride;
    const FrameRow *info = &p->row[row];
    int n = info->n < ROW_CELLS ? info->n : ROW_CELLS;
    int y = p->grid.y + row * in->cell_h;
    Look look[ROW_CELLS];
    bool cursor_row = cursor && row == p->cursor_y, block = false;

    for (int col = 0; col < n; col++) look[col] = (Look){ cells[col].fg, cells[col].bg, cells[col].underline };
    for (int col = info->sel0; info->sel0 >= 0 && col <= info->sel1 && col < n; col++)
      look[col].bg = cref(c->th->selection);
    /* two passes: the copy cursor goes over a match it stands on */
    for (int pass = 0; pass < 2; pass++) {
      for (int s = 0; s < p->nspans; s++) {
        const Span *span = &p->spans[s];
        if (span->row != row || (span->kind == SPAN_CURSOR) != (pass == 1)) continue;
        for (int col = span->x0 < 0 ? 0 : span->x0; col <= span->x1 && col < n; col++) {
          Look *l = &look[col];
          switch (span->kind) {
            case SPAN_MATCH: l->bg = mix(cref(c->th->ansi[3]), p->bg, 62); break;
            case SPAN_CURRENT: l->bg = cref(c->th->ansi[3]); l->fg = p->bg; break;
            case SPAN_LINK: l->underline = 1; break;
            case SPAN_CURSOR: l->bg = cref(c->th->accent); l->fg = p->bg; break;
          }
        }
      }
    }
    if (cursor_row && style == CURSOR_BLOCK && p->cursor_x >= 0 && p->cursor_x < n) {
      look[p->cursor_x].fg = look[p->cursor_x].bg;
      look[p->cursor_x].bg = p->cursor_color;
      block = true;
    }
    if (dim)
      for (int col = 0; col < n; col++) {
        look[col].fg = mix(look[col].fg, p->bg, dim);
        look[col].bg = mix(look[col].bg, p->bg, dim);
      }

    /* backgrounds first, so a glyph that leans into the next cell survives;
     * neighbours of one color become one rectangle */
    int from = 0;
    uint32_t run = p->bg;
    for (int col = 0; col <= n; col++) {
      uint32_t bg = col == n ? p->bg : cells[col].width ? look[col].bg : run;
      if (col < n && bg == run) continue;
      if (run != p->bg) fill(c, p->grid.x + from * in->cell_w, y, (col - from) * in->cell_w, in->cell_h, run);
      run = bg;
      from = col;
    }

    for (int col = 0; col < n; col++) {
      const FrameCell *cell = &cells[col];
      if (!cell->width) continue;
      int x = p->grid.x + col * in->cell_w, w = cell->width * in->cell_w;
      uint32_t fg = look[col].fg;
      if (cell->ncp) {
        const uint32_t *cps = cell->ncp > 1 ? p->graphemes + cell->cp : &cell->cp;
        put_glyph(c, c->paint->cell(cps, cell->ncp, cell->flags & (CELL_BOLD | CELL_ITALIC), cell->width), x, y, fg);
      }
      if (look[col].underline) {
        fill(c, x, y + c->paint->underline_y, w, line, fg);
        if (look[col].underline == 2) fill(c, x, y + c->paint->underline_y - 2 * line, w, line, fg);
      }
      if (cell->flags & CELL_STRIKE) fill(c, x, y + in->cell_h / 2, w, line, fg);
    }

    if (cursor_row && !block && p->cursor_x >= 0 && p->cursor_x < n)
      cursor_shape(c, style, p->grid.x + p->cursor_x * in->cell_w, y,
                   (cells[p->cursor_x].width == 2 ? 2 : 1) * in->cell_w, p->cursor_color);
  }
}

/* ------------------------------------------------------------------ status */
void frame_summary_add(Summary *s, const PaneMeta *m) {
  const StatusRecord *r = status_top(&m->status);
  if (r && r->state > s->state) {
    s->state = r->state;
    s->kind = r->kind;
    s->progress = r->progress;
    const char *from = r->msg[0] ? r->msg : r->title[0] ? r->title : r->app;
    size_t n = strnlen(from, sizeof s->text - 1);
    memcpy(s->text, from, n);
    s->text[n] = 0;
  } else if (!r && m->progress >= 0 && s->state < ST_WORKING) {
    s->state = ST_WORKING; /* programs that only send OSC 9;4 */
    s->progress = m->progress <= 100 ? m->progress : -1;
    s->text[0] = 0;
  }
  if (m->status.unseen) s->unseen = true;
}

static uint32_t state_color(const Theme *th, StatusState st) {
  switch (st) {
    case ST_BLOCKED: return cref(th->ansi[3]);
    case ST_ERROR: return cref(th->ansi[1]);
    case ST_WORKING: return cref(th->ansi[4]);
    case ST_DONE: return cref(th->ansi[2]);
    default: return cref(th->ansi[8]);
  }
}

static void state_word(const Summary *s, wchar_t *out, int cap) {
  static const wchar_t *const kinds[] = { L"", L": permission", L": question", L": sign-in" };
  if (s->progress >= 0)
    _snwprintf_s(out, (size_t)cap, _TRUNCATE, L"%hs %d%%", status_name(s->state), s->progress);
  else
    _snwprintf_s(out, (size_t)cap, _TRUNCATE, L"%hs%ls", status_name(s->state), kinds[s->kind]);
}

/* Draws the indicator right-aligned at `right`; returns its width. */
static int indicator(Canvas *c, const Summary *s, int right, int mid_y) {
  if (s->state == ST_NONE) return 0;
  uint32_t color = state_color(c->th, s->state);
  if ((s->state == ST_DONE || s->state == ST_ERROR) && !s->unseen) color = mix(color, cref(c->th->bg), 45);
  if (c->in->set->status_style == SSTYLE_DOT) {
    int d = scale(c, 8);
    put_glyph(c, c->paint->dot(d), right - d, mid_y - d / 2, color);
    return d;
  }
  wchar_t text[48];
  if (c->in->set->status_style == SSTYLE_GLYPH) {
    const wchar_t *g = s->state == ST_BLOCKED ? L"!" : s->state == ST_ERROR ? L"\x2715"
                     : s->state == ST_DONE ? L"\x2713" : s->state == ST_WORKING ? L"\x2026" : L"\x25CB";
    wcscpy_s(text, 48, g);
  } else {
    state_word(s, text, 48);
  }
  int w = text_width(c, text, true);
  draw_text(c, right - w, mid_y - c->paint->ui_height / 2, w, text, true, color);
  return w;
}

/* ------------------------------------------------------------------ tab bar */
/* shells often use their full path as the title: show just the file name */
static void tab_name(const TabView *t, wchar_t *out, int cap) {
  if (t->named) { _snwprintf_s(out, (size_t)cap, _TRUNCATE, L"%ls", t->title); return; }
  const wchar_t *slash = wcsrchr(t->title, L'\\');
  const wchar_t *name = slash && slash[1] ? slash + 1 : t->title;
  if (!name[0]) name = L"shell";
  _snwprintf_s(out, (size_t)cap, _TRUNCATE, L"%ls", name);
  size_t len = wcslen(out);
  if (len > 4 && _wcsicmp(out + len - 4, L".exe") == 0) out[len - 4] = 0;
}

/* The tab and status bars: the terminal's own color unless asked otherwise. */
static uint32_t chrome_color(const Canvas *c) {
  uint32_t bg = cref(c->th->bg);
  return c->in->set->chrome == CHROME_SHADED ? mix(bg, cref(c->th->fg), 7) : bg;
}

static bool box_has(Box r, int x, int y) { return x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h; }

/* Is the mouse on it, with nothing over it? */
static bool hovered(const Canvas *c, Box r) { return !c->in->palette && box_has(r, c->in->hover_x, c->in->hover_y); }

/* The colors of the bars. */
typedef struct { uint32_t base, fg, muted, raised, edge, hover, press; } Ink;

static Ink chrome_ink(const Canvas *c) {
  uint32_t base = chrome_color(c), fg = cref(c->th->fg);
  Ink k = { base, fg, mix(fg, base, 38), mix(base, fg, 10), mix(base, fg, 17), mix(base, fg, 5), mix(base, fg, 20) };
  return k;
}

/* Where tab i is, the "+" being i == ntabs. The whole cell takes clicks. */
static Box tab_cell(const Canvas *c, Box bar, int i) {
  const Settings *set = c->in->set;
  bool soft = set->ui_style == STYLE_SOFT;
  int pad = soft ? scale(c, 6) : 0;
  if (set->tab_bar == TABS_LEFT) {
    bool two_lines = set->status_style == SSTYLE_WORD;
    int row = scale(c, soft ? (two_lines ? 52 : 36) : (two_lines ? 46 : 30));
    return (Box){ bar.x, bar.y + pad + i * row, bar.w, row };
  }
  int plus = scale(c, 32);
  int width = (bar.w - plus - 2 * pad) / (c->in->ntabs > 0 ? c->in->ntabs : 1);
  if (width > scale(c, 220)) width = scale(c, 220);
  if (width < 1) width = 1;
  return (Box){ bar.x + pad + i * width, bar.y, i == c->in->ntabs ? plus : width, bar.h };
}

/* The rounded shape drawn inside a cell. */
static Box tab_pill(const Canvas *c, Box r) {
  if (c->in->set->tab_bar == TABS_LEFT)
    return (Box){ r.x + scale(c, 8), r.y + scale(c, 2), r.w - scale(c, 16), r.h - scale(c, 4) };
  return (Box){ r.x + scale(c, 2), r.y + scale(c, 5), r.w - scale(c, 4), r.h - scale(c, 10) };
}

static void tab_soft(Canvas *c, const Ink *k, int i, Box r) {
  const Settings *set = c->in->set;
  const TabView *tab = &c->in->tabs[i];
  bool vertical = set->tab_bar == TABS_LEFT;
  bool active = i == c->in->cur;
  bool over = hovered(c, r);
  Box pill = tab_pill(c, r);
  int radius = scale(c, 7);
  if (active) {
    shadow(c, pill, radius, scale(c, 5), k->base);
    panel(c, pill, radius, k->raised, k->edge);
  } else if (over) {
    rounded(c, pill, radius, k->hover);
  }
  uint32_t under = active ? k->raised : over ? k->hover : k->base;

  Summary s = tab->status;
  bool two_lines = vertical && set->status_style == SSTYLE_WORD;
  Box top = pill; /* the title's share of the tab */
  if (two_lines && s.state != ST_NONE) top.h = pill.h / 2 + scale(c, 3);
  int x = pill.x + scale(c, 8), right = pill.x + pill.w - scale(c, 6);

  if (set->tab_label != LABEL_TITLE) {
    int d = scale(c, 18);
    Box badge = { x, top.y + (top.h - d) / 2, d, d };
    wchar_t number[8];
    _snwprintf_s(number, 8, _TRUNCATE, L"%d", i + 1);
    rounded(c, badge, scale(c, 5), active ? cref(c->th->accent) : mix(under, k->fg, 11));
    label(c, badge, number, true, active ? cref(c->th->bg) : k->muted, ALIGN_CENTER);
    x += d + scale(c, 8);
  }

  /* the button keeps its room when hidden, so nothing moves under the mouse */
  int close = set->tab_close && r.w >= scale(c, 64) ? scale(c, 20) : 0;
  if (close && (active || over)) {
    Box b = { right - close, top.y + (top.h - close) / 2, close, close };
    c->hits->close[i] = b;
    bool on = box_has(b, c->in->hover_x, c->in->hover_y);
    if (on) rounded(c, b, scale(c, 5), k->press);
    label(c, b, L"\x00D7", false, on ? k->fg : k->muted, ALIGN_CENTER);
  }
  right -= close;

  if (two_lines && s.state != ST_NONE) {
    wchar_t word[48];
    state_word(&s, word, 48);
    draw_text(c, x, pill.y + top.h - scale(c, 3), pill.x + pill.w - x - scale(c, 6), word, false,
              state_color(c->th, s.state));
  } else {
    int used = indicator(c, &s, right - scale(c, 2), top.y + top.h / 2);
    if (used) right -= used + scale(c, 8);
  }
  if (set->tab_label != LABEL_NUMBER) {
    wchar_t name[PANE_TITLE_MAX];
    tab_name(tab, name, PANE_TITLE_MAX);
    label(c, (Box){ x, top.y, right - x, top.h }, name, active || s.unseen,
          active || over ? k->fg : k->muted, ALIGN_LEFT);
  }
}

static void plus_soft(Canvas *c, const Ink *k, Box r) {
  bool vertical = c->in->set->tab_bar == TABS_LEFT;
  bool over = hovered(c, r);
  Box pill = tab_pill(c, r);
  if (over) rounded(c, pill, scale(c, 7), k->hover);
  uint32_t color = over ? k->fg : k->muted;
  if (!vertical) {
    label(c, pill, L"+", false, color, ALIGN_CENTER);
    return;
  }
  /* lined up with the badges and titles above it */
  Box sign = { pill.x + scale(c, 8), pill.y, scale(c, 18), pill.h };
  label(c, sign, L"+", false, color, ALIGN_CENTER);
  int x = sign.x + sign.w + scale(c, 8);
  label(c, (Box){ x, pill.y, pill.x + pill.w - x, pill.h }, L"New tab", false, color, ALIGN_LEFT);
}

static void tab_flat(Canvas *c, int i, Box r) {
  const Settings *set = c->in->set;
  const TabView *tab = &c->in->tabs[i];
  uint32_t bg = cref(c->th->bg), fg = cref(c->th->fg), muted = mix(fg, bg, 35);
  bool vertical = set->tab_bar == TABS_LEFT;
  bool two_lines = vertical && set->status_style == SSTYLE_WORD;
  bool active = i == c->in->cur;
  if (active) {
    fill(c, r.x, r.y, r.w, r.h, bg);
    int t = scale(c, 2);
    uint32_t accent = cref(c->th->accent);
    if (vertical) fill(c, r.x, r.y, t, r.h, accent);
    else if (set->tab_bar == TABS_TOP) fill(c, r.x, r.y, r.w, t, accent);
    else fill(c, r.x, r.y + r.h - t, r.w, t, accent);
  }
  Summary s = tab->status;
  int used = 0;
  Box top = r; /* the title's share of the tab */
  /* a very narrow tab keeps its whole width for clicking on */
  int close = set->tab_close && r.w >= scale(c, 64) ? scale(c, 20) : 0;
  if (two_lines && s.state != ST_NONE) {
    wchar_t word[48];
    state_word(&s, word, 48);
    top.h = r.h / 2 + scale(c, 3);
    draw_text(c, r.x + scale(c, 12), r.y + top.h - scale(c, 2), r.w - scale(c, 16), word, false,
              state_color(c->th, s.state));
  } else {
    used = indicator(c, &s, r.x + r.w - scale(c, 10) - close, r.y + r.h / 2);
  }
  if (close) {
    Box x = { r.x + r.w - close - scale(c, 4), top.y, close, top.h };
    c->hits->close[i] = x;
    label(c, x, L"\x00D7", false, muted, ALIGN_CENTER);
    used += close;
  }
  wchar_t name[PANE_TITLE_MAX], title[PANE_TITLE_MAX + 24];
  tab_name(tab, name, PANE_TITLE_MAX);
  if (set->tab_label == LABEL_NUMBER) _snwprintf_s(title, PANE_TITLE_MAX + 24, _TRUNCATE, L"%d", i + 1);
  else if (set->tab_label == LABEL_NUMBER_TITLE)
    _snwprintf_s(title, PANE_TITLE_MAX + 24, _TRUNCATE, L"%d  %ls", i + 1, name);
  else wcscpy_s(title, PANE_TITLE_MAX + 24, name);
  label(c, (Box){ r.x + scale(c, 12), top.y, r.w - scale(c, 28) - used, top.h }, title, active || s.unseen,
        active ? fg : muted, ALIGN_LEFT);
}

/* One color for every line that separates things, so junctions look joined. */
static uint32_t line_color(const Canvas *c) {
  return mix(cref(c->th->bg), cref(c->th->fg), c->in->set->ui_style == STYLE_SOFT ? 15 : 22);
}

static void tabbar(Canvas *c) {
  const Settings *set = c->in->set;
  Box bar = c->at.tabbar;
  if (bar.w <= 0 || bar.h <= 0) return;
  Ink k = chrome_ink(c);
  fill(c, bar.x, bar.y, bar.w, bar.h, k.base);
  bool soft = set->ui_style == STYLE_SOFT;
  bool vertical = set->tab_bar == TABS_LEFT;
  ASSERT(c->in->ntabs >= 0 && c->in->ntabs <= MAX_TABS);

  for (int i = 0; i <= c->in->ntabs; i++) {
    Box r = tab_cell(c, bar, i);
    c->hits->tab[c->hits->ntabs++] = r;
    if (i < c->in->ntabs) {
      if (soft) tab_soft(c, &k, i, r);
      else tab_flat(c, i, r);
    } else if (soft) {
      plus_soft(c, &k, r);
    } else {
      if (vertical) r.w = scale(c, 32);
      label(c, r, L"+", false, mix(cref(c->th->fg), cref(c->th->bg), 35), ALIGN_CENTER);
    }
  }

  /* a hairline on the side of the tab bar that faces the terminal */
  if (set->tab_line == LINE_ON) {
    int t = hairline(c);
    uint32_t line = line_color(c);
    if (vertical) fill(c, bar.x + bar.w - t, bar.y, t, bar.h, line);
    else fill(c, bar.x, set->tab_bar == TABS_TOP ? bar.y + bar.h - t : bar.y, bar.w, t, line);
  }
}

/* ------------------------------------------------------------------ status bar */
static int divider_lines(const Canvas *c, Box out[LAYOUT_MAX_NODES]) {
  if (!c->in->layout || c->in->zoomed) return 0;
  return frame_dividers(c->in->set, c->in->dpi, c->in->layout, &c->at, out);
}

static void dividers(Canvas *c) {
  Box d[LAYOUT_MAX_NODES];
  int n = divider_lines(c, d);
  uint32_t color = c->in->set->divider == DIVIDER_GAP ? mix(cref(c->th->bg), cref(c->th->fg), 7) : line_color(c);
  for (int i = 0; i < n; i++) fill(c, d[i].x, d[i].y, d[i].w, d[i].h, color);
}

/* Moves `right` left until [right - width, right] is clear of every divider that
 * reaches the status bar. */
static int clear_of_dividers(const Canvas *c, Box bar, int right, int width, const Box *d, int n) {
  int gap = scale(c, 10);
  for (int moved = 1, pass = 0; moved && pass <= n; pass++) {
    moved = 0;
    for (int i = 0; i < n; i++) {
      if (d[i].y + d[i].h <= bar.y) continue;
      if (d[i].x < right + gap && d[i].x + d[i].w > right - width - gap) {
        right = d[i].x - gap;
        moved = 1;
      }
    }
  }
  return right;
}

static void statusbar(Canvas *c) {
  const FrameInput *in = c->in;
  Box b = c->at.statusbar;
  if (b.h <= 0) return;
  uint32_t bg = cref(c->th->bg), fg = cref(c->th->fg);
  bool soft = in->set->ui_style == STYLE_SOFT;
  Ink k = chrome_ink(c);
  fill(c, b.x, b.y, b.w, b.h, k.base);
  dividers(c); /* again: they run through this bar */
  Box lines[LAYOUT_MAX_NODES];
  int nlines = divider_lines(c, lines);

  wchar_t info[200] = L"";
  const PaneView *p = in->focus;
  if (p) {
    unsigned long long seen = p->scroll_offset + p->scroll_len;
    unsigned long long below = p->scroll_total > seen ? p->scroll_total - seen : 0;
    wchar_t scrolled[64] = L"";
    if (below) _snwprintf_s(scrolled, 64, _TRUNCATE, L"\x2191%llu lines    ", below);
    _snwprintf_s(info, 200, _TRUNCATE, L"%ls%ls%d\x00D7%d", scrolled, in->zoomed ? L"zoomed    " : L"",
                 p->cols, p->rows);
  }
  Box r = { b.x + scale(c, 10), b.y, b.w - scale(c, 20), b.h };
  int taken = 0; /* by the right hand side */
  if (p && soft) {
    /* [Ctrl+Shift+P] settings, as one thing to click */
    const wchar_t *keys = L"Ctrl+Shift+P", *word = L"settings";
    int ww = text_width(c, word, false), kw = text_width(c, keys, false) + scale(c, 12);
    int pad = scale(c, 6), w = kw + pad + ww;
    int all = w + scale(c, 20) + text_width(c, info, false);
    r.w = clear_of_dividers(c, b, r.x + r.w, all, lines, nlines) - r.x;
    Box hint = { r.x + r.w - w - pad, b.y, w + 2 * pad, b.h };
    c->hits->settings = hint;
    bool over = hovered(c, hint);
    if (over) rounded(c, (Box){ hint.x, b.y + scale(c, 2), hint.w, b.h - scale(c, 4) }, scale(c, 6), k.hover);
    label(c, (Box){ r.x + r.w - ww, b.y, ww, b.h }, word, false, over ? k.fg : k.muted, ALIGN_LEFT);
    keycap(c, r.x + r.w - ww - pad, b.y + b.h / 2, keys, over ? k.hover : k.base, k.fg);
    label(c, (Box){ r.x, b.y, r.w - w - scale(c, 20), b.h }, info, false, k.muted, ALIGN_RIGHT);
    taken = all;
  } else if (p) {
    wchar_t right[256];
    _snwprintf_s(right, 256, _TRUNCATE, L"%ls    Ctrl+Shift+P  settings", info);
    r.w = clear_of_dividers(c, b, r.x + r.w, text_width(c, right, false), lines, nlines) - r.x;
    label(c, r, right, false, mix(fg, bg, 30), ALIGN_RIGHT);
    int hint = text_width(c, L"Ctrl+Shift+P  settings", false);
    c->hits->settings = (Box){ r.x + r.w - hint, b.y, hint, b.h };
    taken = text_width(c, right, false);
  }
  r.w -= taken + scale(c, 20);

  /* a passing message may cover a divider; the standing status stops at it */
  bool passing = in->leader || in->toast;
  for (int i = 0; i < nlines && !passing; i++)
    if (lines[i].y + lines[i].h > b.y && lines[i].x > r.x && lines[i].x - scale(c, 10) < r.x + r.w)
      r.w = lines[i].x - scale(c, 10) - r.x;

  wchar_t left[512] = L"";
  uint32_t color = mix(fg, bg, 15);
  bool bold = false;
  if (in->leader) {
    wcscpy_s(left, 512, L"LEADER   c tab   v/s split   x close   hjkl focus   z zoom   n/p tabs   : settings");
    color = cref(c->th->accent);
    bold = true;
  } else if (in->toast) {
    wcsncpy_s(left, 512, in->toast, _TRUNCATE);
  } else if (p && p->status.state != ST_NONE &&
             (in->set->status_where == SWHERE_TAB_STATUS || in->set->status_where == SWHERE_ALL)) {
    wchar_t word[48], msg[256] = L"";
    state_word(&p->status, word, 48);
    text_utf16((const uint8_t *)p->status.text, strnlen(p->status.text, sizeof p->status.text), (uint16_t *)msg, 256);
    _snwprintf_s(left, 512, _TRUNCATE, L"%ls    %ls", word, msg);
    color = state_color(c->th, p->status.state);
  }
  if (!left[0] && in->waiting) {
    _snwprintf_s(left, 512, _TRUNCATE, L"%d pane%ls waiting for you    Ctrl+Shift+J", in->waiting,
                 in->waiting == 1 ? L"" : L"s");
    color = cref(c->th->ansi[3]);
  }
  if (passing && left[0]) {
    int w = text_width(c, left, bold);
    fill(c, r.x - scale(c, 4), b.y, (w < r.w ? w : r.w) + scale(c, 8), b.h, k.base);
  }
  label(c, r, left, bold, color, ALIGN_LEFT);
}

/* ------------------------------------------------------------------ pane */
/* A small panel in the pane's top right corner: the search bar, or a reminder
 * that copy mode has the keyboard. */
static void corner(Canvas *c, const PaneView *p) {
  if (p->corner == CORNER_NONE) return;
  bool search = p->corner == CORNER_FIND;
  uint32_t bg = cref(c->th->bg), fg = cref(c->th->fg);
  wchar_t text[160];
  const wchar_t *count = search ? p->count : L"";
  if (search) _snwprintf_s(text, 160, _TRUNCATE, L"Find: %ls\x258f", p->needle);
  else wcscpy_s(text, 160, p->corner == CORNER_SELECTING ? L"Selecting   y copies   Esc drops it"
                                                          : L"Copy mode   v select   / find   Esc leaves");
  int pad = scale(c, 10), h = c->paint->ui_height + scale(c, 12);
  int w = search ? scale(c, 300) : text_width(c, text, false) + 2 * pad;
  if (w > p->box.w - scale(c, 16)) w = p->box.w - scale(c, 16);
  if (w <= 2 * pad) return;
  Box b = { p->box.x + p->box.w - w - scale(c, 10), p->box.y + scale(c, 6), w, h };
  if (c->in->set->ui_style == STYLE_SOFT) {
    shadow(c, b, scale(c, 8), scale(c, 10), bg);
    panel(c, b, scale(c, 8), mix(bg, fg, 10), mix(bg, fg, 22));
  } else {
    fill(c, b.x, b.y, b.w, b.h, mix(bg, fg, 18));
  }
  int right = count[0] ? text_width(c, count, false) + pad : 0;
  Box line = { b.x + pad, b.y, b.w - 2 * pad - right, b.h };
  /* a long search shows its end, where the typing happens */
  const wchar_t *shown = text;
  if (search)
    while (shown[0] && shown[1] && text_width(c, shown, false) > line.w) shown++;
  label(c, line, shown, false, fg, ALIGN_LEFT);
  if (right) label(c, (Box){ b.x + b.w - pad - right, b.y, right, b.h }, count, false, mix(fg, bg, 35), ALIGN_RIGHT);
}

static void pane(Canvas *c, const PaneView *p, bool several) {
  const FrameInput *in = c->in;
  const Settings *set = in->set;
  unsigned dim = !p->focused && several
                   ? (set->inactive_dim == DIM_SUBTLE ? 22 : set->inactive_dim == DIM_STRONG ? 48 : 0)
                   : 0;
  uint32_t bg = cref(c->th->bg), fg = cref(c->th->fg);
  fill(c, p->box.x, p->box.y, p->box.w, p->box.h, p->bg);
  grid(c, p, dim);

  if (p->exited) {
    wchar_t msg[96];
    if (p->lost) wcscpy_s(msg, 96, L"  disconnected from the session host - Enter closes the pane  ");
    else _snwprintf_s(msg, 96, _TRUNCATE, L"  process exited (code %u) - Enter closes the pane  ", p->exit_code);
    Box note = { p->box.x + scale(c, 8), p->box.y + p->box.h - scale(c, 28), text_width(c, msg, true),
                 c->paint->ui_height + scale(c, 6) };
    if (set->ui_style == STYLE_SOFT) {
      shadow(c, note, scale(c, 7), scale(c, 8), bg);
      panel(c, note, scale(c, 7), mix(bg, fg, 10), mix(bg, fg, 20));
    } else {
      fill(c, note.x, note.y, note.w, note.h, mix(bg, fg, 18));
    }
    label(c, note, msg, true, fg, ALIGN_LEFT);
  }

  unsigned long long total = p->scroll_total, offset = p->scroll_offset, len = p->scroll_len;
  bool scrolled = total > offset + len;
  if (total > len && set->scrollbar != SCROLLBAR_OFF && (set->scrollbar == SCROLLBAR_ALWAYS || scrolled)) {
    int w = scale(c, 4);
    int h = (int)((double)p->box.h * (double)len / (double)total);
    if (h < scale(c, 16)) h = scale(c, 16);
    int y = p->box.y + (int)((double)(p->box.h - h) * ((double)offset / (double)(total - len)));
    rounded(c, (Box){ p->box.x + p->box.w - w - 1, y, w, h }, set->ui_style == STYLE_SOFT ? w / 2 : 0,
            mix(bg, fg, 40));
  }

  int t = hairline(c);
  const Summary *s = &p->status;
  if (set->status_where == SWHERE_TAB_BORDER || set->status_where == SWHERE_ALL) {
    if (s->state == ST_BLOCKED || (s->state > ST_IDLE && s->unseen)) {
      outline(c, p->box, t * 2, state_color(c->th, s->state));
    } else if (s->state == ST_WORKING) {
      /* in a card, run on to the outline rather than stop just short of it */
      int from = p->box.x, to = p->box.x + p->box.w;
      Box card = c->at.card, area = c->at.area;
      if (card.w && from == area.x) from = card.x + t;
      if (card.w && to == area.x + area.w) to = card.x + card.w - t;
      fill(c, from, p->box.y, to - from, t * 2, mix(bg, state_color(c->th, s->state), 28));
      fill(c, from, p->box.y, s->progress >= 0 ? (to - from) * s->progress / 100 : to - from, t * 2,
           state_color(c->th, s->state));
    }
  }
  if (p->focused && several && set->focus_border) outline(c, p->box, t, cref(c->th->accent));
  if (p->bell) outline(c, p->box, t * 3, cref(c->th->ansi[11]));
  corner(c, p);
}

/* ------------------------------------------------------------------ settings panel */
PaletteLayout frame_palette_layout(const Settings *s, int width, int height, int dpi, int nitems) {
  bool soft = s->ui_style == STYLE_SOFT;
  int pad = frame_scale(10, dpi);
  PaletteLayout at = { 0 };
  at.row_h = frame_scale(soft ? 28 : 24, dpi);
  if (at.row_h < 1) at.row_h = 1;
  /* docked to the right, so the terminal stays visible while you try things */
  at.width = frame_scale(460, dpi);
  if (at.width > width - 2 * pad) at.width = width - 2 * pad;
  at.x = width - at.width - pad;
  at.y = frame_scale(soft ? 46 : 40, dpi);
  at.header = at.row_h + pad;
  at.footer = at.row_h + (soft ? frame_scale(4, dpi) : 0);
  at.visible = (height - at.y - pad - at.header - at.footer) / at.row_h;
  if (at.visible < 1) at.visible = 1;
  if (at.visible > nitems && nitems) at.visible = nitems;
  at.height = at.header + at.visible * at.row_h + at.footer;
  at.list = (Box){ at.x, at.y + at.header, at.width, at.visible * at.row_h };
  return at;
}

static void palette(Canvas *c, const PaletteView *v) {
  const PaletteLayout *at = &v->at;
  uint32_t bg = cref(c->th->bg), fg = cref(c->th->fg), accent = cref(c->th->accent);
  bool soft = c->in->set->ui_style == STYLE_SOFT;
  uint32_t surface = mix(bg, fg, soft ? 6 : 9), muted = mix(fg, bg, 40);
  int pad = scale(c, 10), x = at->x, y = at->y, width = at->width, row_h = at->row_h;

  Box around = { x - 1, y - 1, width + 2, at->height + 2 };
  if (soft) {
    shadow(c, around, scale(c, 12), scale(c, 24), bg);
    panel(c, around, scale(c, 12), surface, mix(bg, fg, 20));
  } else {
    fill(c, around.x, around.y, around.w, around.h, mix(bg, accent, 55));
    fill(c, x, y, width, at->height, surface);
  }
  wchar_t query[96];
  _snwprintf_s(query, 96, _TRUNCATE, L"%ls\x2502", v->query);
  label(c, (Box){ x + pad, y + pad / 2, width - 2 * pad, row_h }, query, false, fg, ALIGN_LEFT);
  if (!v->query[0])
    label(c, (Box){ x + pad * 2, y + pad / 2, width - 3 * pad, row_h }, v->renaming ? L"name for this tab" : L"type to filter",
          false, muted, ALIGN_LEFT);
  fill(c, x, y + at->header - 1, width, 1, mix(bg, fg, soft ? 14 : 20));

  for (int i = 0; i < v->nrows; i++) {
    const PaletteRow *it = &v->rows[i];
    int ry = at->list.y + i * row_h;
    bool selected = i == v->selected;
    uint32_t under = surface;
    if (selected && soft) {
      under = mix(surface, fg, 10);
      rounded(c, (Box){ x + scale(c, 5), ry + scale(c, 1), width - scale(c, 10), row_h - scale(c, 2) }, scale(c, 7),
              under);
    } else if (selected) {
      fill(c, x, ry, width, row_h, mix(surface, accent, 22));
      fill(c, x, ry, scale(c, 3), row_h, accent);
    }
    wchar_t value[140];
    if (it->setting && selected) _snwprintf_s(value, 140, _TRUNCATE, L"\x25C2  %ls  \x25B8", it->value);
    else wcsncpy_s(value, 140, it->value, _TRUNCATE);

    label(c, (Box){ x + pad, ry, scale(c, 66), row_h }, it->group, false, muted, ALIGN_LEFT);
    int name_x = x + pad + scale(c, 72);
    label(c, (Box){ name_x, ry, width - (name_x - x) - (value[0] ? scale(c, 140) : pad), row_h }, it->name, false,
          fg, ALIGN_LEFT);
    if (soft && !it->setting && value[0])
      keycap(c, x + width - pad, ry + row_h / 2, value, under, fg);
    else
      label(c, (Box){ x + width - scale(c, 140), ry, scale(c, 140) - pad, row_h }, value, false,
            it->setting ? accent : muted, ALIGN_RIGHT);
  }
  label(c, (Box){ x + pad, y + at->height - at->footer, width - 2 * pad, at->footer },
        v->renaming ? L"Enter rename    Esc cancel"
                    : L"\x2191\x2193 pick    \x2190\x2192 change    Ctrl+Shift+B flip    Ctrl+Shift+S save    Esc close",
        false,
        muted, ALIGN_LEFT);
}

/* ------------------------------------------------------------------ the task board */
static uint32_t card_color(const Canvas *c, CardState st) {
  const Theme *th = c->th;
  switch (st) {
    case CS_CAN: return cref(th->ansi[2]);
    case CS_HERE: case CS_ELSEWHERE: return cref(th->accent);
    case CS_IDLE: return cref(th->ansi[3]);
    default: return mix(cref(th->fg), cref(th->bg), 45);
  }
}

static void card(Canvas *c, const BoardView *v, int ti, Box b, bool selected, bool lifted, uint32_t surface) {
  uint32_t bg = cref(c->th->bg), fg = cref(c->th->fg), accent = cref(c->th->accent);
  CardState st = v->state[ti];
  bool dim = st == CS_WAITING || st == CS_DONE || st == CS_IDEA;
  uint32_t body = mix(surface, fg, lifted ? 14 : 7);
  uint32_t edge = selected ? accent : mix(surface, fg, 14);
  if (lifted) shadow(c, b, scale(c, 8), scale(c, 18), bg);
  panel(c, b, scale(c, 8), body, edge);
  if (selected) outline(c, (Box){ b.x - 1, b.y - 1, b.w + 2, b.h + 2 }, 1, mix(bg, accent, 40));
  int pad = scale(c, 10);
  rounded(c, (Box){ b.x + scale(c, 4), b.y + scale(c, 10), scale(c, 3), b.h - scale(c, 20) }, scale(c, 2), card_color(c, st));
  wchar_t title[240], sub[96];
  board_title(&v->tasks[ti], title, 240);
  board_sub(&v->tasks[ti], st, v->now, sub, 96);
  int line = b.h / 2;
  label(c, (Box){ b.x + pad + scale(c, 6), b.y + scale(c, 3), b.w - 2 * pad - scale(c, 6), line }, title, false,
        dim ? mix(fg, body, 30) : fg, ALIGN_LEFT);
  label(c, (Box){ b.x + pad + scale(c, 6), b.y + line - scale(c, 1), b.w - 2 * pad - scale(c, 6), line - scale(c, 3) }, sub,
        false, st == CS_IDLE ? card_color(c, st) : mix(fg, body, 50), ALIGN_LEFT);
}

static void drawer(Canvas *c, const BoardView *v, uint32_t surface) {
  const BoardGeom *g = &v->g;
  if (!g->drawer.w || v->sel_col < 0) return;
  const ColList *cl = &v->cols->col[v->sel_col];
  if (v->sel_k >= cl->n) return;
  int ti = cl->idx[v->sel_k];
  const BoardTask *t = &v->tasks[ti];
  uint32_t bg = cref(c->th->bg), fg = cref(c->th->fg), muted = mix(fg, bg, 45);
  panel(c, g->drawer, scale(c, 12), surface, mix(bg, fg, 16));
  int pad = scale(c, 14), row = scale(c, 24), y = g->drawer.y + pad / 2, w = g->drawer.w - 2 * pad;
  wchar_t title[240], sub[96], line[160];
  board_title(t, title, 240);
  board_sub(t, v->state[ti], v->now, sub, 96);
  label(c, (Box){ g->drawer.x + pad, y, w, row }, title, true, fg, ALIGN_LEFT);
  y += row;
  label(c, (Box){ g->drawer.x + pad, y, w, row }, sub, false, card_color(c, v->state[ti]), ALIGN_LEFT);
  y += row + scale(c, 8);
  fill(c, g->drawer.x + pad, y, w, 1, mix(bg, fg, 14));
  y += scale(c, 8);
  if (t->result[0]) { /* what it said it did */
    wchar_t r[160];
    board_result(t, r, 160);
    _snwprintf_s(line, 160, _TRUNCATE, L"Result: %ls", r);
    label(c, (Box){ g->drawer.x + pad, y, w, row }, line, false, fg, ALIGN_LEFT);
    y += row;
  }
  _snwprintf_s(line, 160, _TRUNCATE, L"Pick it up again with:  lb show %lld", (long long)t->id);
  label(c, (Box){ g->drawer.x + pad, y, w, row }, line, false, muted, ALIGN_LEFT);
  y += row;
  label(c, (Box){ g->drawer.x + pad, y, w, row }, L"An agent reads about 380 tokens, not the history", false, muted, ALIGN_LEFT);
  /* the last checks: the first line says passed or failed, the rest is what the program printed (the end of it) */
  if (v->detail && v->detail[0]) {
    int bottom = g->drawer.y + g->drawer.h;
    y += row + scale(c, 4);
    if (y + scale(c, 8) + row > bottom) return;
    fill(c, g->drawer.x + pad, y, w, 1, mix(bg, fg, 14));
    y += scale(c, 8);
    /* the first line, then the last lines that fit: the error is at the end of what the program printed */
    int total = 0;
    for (const wchar_t *p = v->detail; *p; ) {
      const wchar_t *e = wcschr(p, L'\n');
      if ((e ? e - p : (ptrdiff_t)wcslen(p)) > 0) total++;
      if (!e) break;
      p = e + 1;
    }
    int room = (bottom - y) / row, skip = total > room ? total - room + 1 : 0, at = 0;
    for (const wchar_t *p = v->detail; *p && y + row <= bottom; ) {
      const wchar_t *e = wcschr(p, L'\n');
      size_t n = e ? (size_t)(e - p) : wcslen(p);
      if (n) {
        if (at == 0 || at > skip) {
          wchar_t one[160];
          size_t m = n < 159 ? n : 159;
          if (m == 159 && p[158] >= 0xD800 && p[158] < 0xDC00) m--; /* not half a surrogate pair */
          wmemcpy(one, p, m);
          one[m] = 0;
          label(c, (Box){ g->drawer.x + pad, y, w, row }, one, at == 0, at == 0 ? fg : muted, ALIGN_LEFT);
          y += row;
        }
        at++;
      }
      if (!e) break;
      p = e + 1;
    }
  }}

static void board(Canvas *c, const BoardView *v) {
  const BoardGeom *g = &v->g;
  uint32_t bg = cref(c->th->bg), fg = cref(c->th->fg), accent = cref(c->th->accent);
  uint32_t surface = mix(bg, fg, 5), muted = mix(fg, bg, 40), warn = cref(c->th->ansi[3]);
  fill(c, g->area.x, g->area.y, g->area.w, g->area.h, bg);

  wchar_t head[160];
  if (v->adding) _snwprintf_s(head, 160, _TRUNCATE, L"New idea, or paste a link   %ls\x2502", v->title);
  else if (v->filtering || v->filter[0]) _snwprintf_s(head, 160, _TRUNCATE, L"Tasks   /%ls%ls", v->filter, v->filtering ? L"\x2502" : L"");
  else wcscpy_s(head, 160, L"Tasks");
  label(c, g->header, head, true, fg, ALIGN_LEFT);
  if (v->ntasks >= 0 && !v->adding) {
    wchar_t n[160];
    int fresh = 0; /* imported and not looked at yet */
    for (int i = 0; i < v->ntasks; i++) fresh += v->tasks[i].unseen && strcmp(v->tasks[i].status, "done");
    wchar_t autop[32] = L"";
    if (v->auto_n) _snwprintf_s(autop, 32, _TRUNCATE, L"auto %d at once   \x00B7   ", v->auto_n);
    if (fresh) _snwprintf_s(n, 160, _TRUNCATE, L"%lsstarts with %ls   \x00B7   %d new   \x00B7   %d can start   \x00B7   %d in the log", autop, v->agent, fresh,
                            v->cols->col[COL_CAN].n, v->ntasks);
    else _snwprintf_s(n, 160, _TRUNCATE, L"%lsstarts with %ls   \x00B7   %d can start   \x00B7   %d in the log", autop, v->agent,
                    v->cols->col[COL_CAN].n, v->ntasks);
    label(c, g->header, n, false, muted, ALIGN_RIGHT);
  }

  static const wchar_t *const names[COL_N] = { L"Ideas", L"Can start", L"Doing", L"Recently done" };
  Box drop_line = { 0, 0, 0, 0 }; /* drawn last: the floating card would hide it */
  for (int col = 0; col < COL_N; col++) {
    const ColList *cl = &v->cols->col[col];
    bool target = v->dragging && v->drag_col == col;
    uint32_t edge = target ? (v->drag_ok ? accent : warn) : mix(bg, fg, 10);
    panel(c, g->col[col], scale(c, 12), target && v->drag_ok ? mix(surface, accent, 10) : surface, edge);
    wchar_t t[48];
    _snwprintf_s(t, 48, _TRUNCATE, L"%ls   %d", names[col], cl->n);
    label(c, (Box){ g->col[col].x + scale(c, 12), g->col[col].y, g->col[col].w - scale(c, 24), g->head_h }, t, true,
          col == COL_DOING ? accent : muted, ALIGN_LEFT);
    for (int k = v->first[col]; k < cl->n && k < v->first[col] + g->visible; k++) {
      int ti = cl->idx[k];
      bool lifted = v->dragging && v->drag_task == ti;
      Box b = board_card_box(g, col, k, v->first[col]);
      if (lifted) { /* its place stays, empty, until it is dropped */
        panel(c, b, scale(c, 8), surface, mix(surface, fg, 16));
        continue;
      }
      card(c, v, ti, b, col == v->sel_col && k == v->sel_k && !v->dragging, false, surface);
    }
    if (v->dragging && target && v->drag_insert >= 0) { /* where the card would go: a line in the gap */
      int at = v->drag_insert, y = -1;
      if (at < cl->n && at >= v->first[col] && at < v->first[col] + g->visible) y = board_card_box(g, col, at, v->first[col]).y - g->gap / 2;
      else if (at > 0 && at - 1 >= v->first[col] && at - 1 < v->first[col] + g->visible && at - 1 < cl->n) { /* below the last card shown */
        Box last = board_card_box(g, col, at - 1, v->first[col]);
        y = last.y + last.h + g->gap / 2;
      }
      if (y >= 0) drop_line = (Box){ g->col[col].x + g->gap, y - scale(c, 1), g->col[col].w - 2 * g->gap, scale(c, 3) };
    }
    if (v->first[col] > 0) label(c, (Box){ g->col[col].x, g->col[col].y, g->col[col].w - scale(c, 12), g->head_h }, L"\x25B2", false, muted, ALIGN_RIGHT);
    if (v->first[col] + g->visible < cl->n)
      label(c, (Box){ g->col[col].x, g->col[col].y + g->col[col].h - scale(c, 22), g->col[col].w, scale(c, 20) }, L"\x25BC", false, muted, ALIGN_CENTER);
    if (!cl->n) {
      const wchar_t *empty = v->ntasks < 0 ? (col == COL_IDEAS ? L"No log yet" : L"")
                             : col == COL_IDEAS ? L"Nothing proposed"
                             : col == COL_CAN ? L"Nothing is ready"
                             : col == COL_DOING ? L"Nobody is working" : L"Nothing finished";
      label(c, (Box){ g->col[col].x, g->col[col].y + g->head_h, g->col[col].w, scale(c, 24) }, empty, false, muted, ALIGN_CENTER);
    }
  }
  drawer(c, v, surface);

  if (v->dragging) {
    if (v->drag_tab >= 0 && v->drag_tab < c->hits->ntabs) {
      Box t = c->hits->tab[v->drag_tab];
      outline(c, t, scale(c, 2), v->drag_ok ? accent : warn);
    }
    Box ghost = { v->drag_x - g->col[0].w / 2 + g->gap, v->drag_y - g->card_h / 2, g->col[0].w - 2 * g->gap, g->card_h };
    card(c, v, v->drag_task, ghost, true, true, surface);
    if (drop_line.w) fill(c, drop_line.x, drop_line.y, drop_line.w, drop_line.h, accent);
  }
  const wchar_t *foot = v->note ? v->note
      : v->dragging ? (v->drag_why ? v->drag_why : v->drag_ok ? (v->drag_insert >= 0 ? L"Drop to put it here    Esc keeps it where it was" : L"Drop to move it    Esc keeps it where it was") : L"Esc keeps it where it was")
      : v->adding ? L"Enter adds it (a GitHub or Azure DevOps link is imported)    Ctrl+V pastes    Esc cancel"
      : v->filtering ? L"Type to filter    Enter keep    Esc clear"
      : L"\x2190\x2192\x2191\x2193 pick    Enter jump or start    Space details    R ready    P idea    N new    E edit    A agent    / filter    Esc close";
  label(c, g->footer, foot, false, v->dragging && v->drag_why ? warn : muted, ALIGN_LEFT);
}

/* ------------------------------------------------------------------ frame */
void frame_build(const FrameInput *in, const Painter *paint, FrameHits *hits) {
  Canvas c = { in, paint, hits, frame_boxes(in->set, in->width, in->height, in->dpi, in->ntabs),
               theme_get(in->set->theme) };
  memset(hits, 0, sizeof *hits);
  fill(&c, 0, 0, in->width, in->height, cref(c.th->bg));
  if (c.at.card.w) panel(&c, c.at.card, scale(&c, 10), cref(c.th->bg), line_color(&c));
  for (int i = 0; i < in->npanes && !in->board; i++) /* the board covers them: nothing to paint */
    if (in->panes[i].drawn) pane(&c, &in->panes[i], in->npanes > 1);
  if (!in->board) dividers(&c);
  tabbar(&c);
  statusbar(&c);
  if (in->board) board(&c, in->board);
  if (in->palette) palette(&c, in->palette);
}
