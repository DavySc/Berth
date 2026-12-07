/* render.c - what goes on screen: panes, tab bar, status bar, overlay. Every
 * frame is rebuilt as a list of rectangles and atlas glyphs (gpu.c, glyph.c). */
#include "render.h"
#include "app.h"
#include "check.h"
#include "copymode.h"
#include "find.h"
#include "glyph.h"
#include "gpu.h"
#include "mouse.h"
#include "theme.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ colors */
static COLORREF cref(uint32_t c) { return RGB((c >> 16) & 255, (c >> 8) & 255, c & 255); }
static COLORREF from_rgb(GhosttyColorRgb c) { return RGB(c.r, c.g, c.b); }

/* t percent of the way from a to b */
static COLORREF mix(COLORREF a, COLORREF b, int t) {
  return RGB((GetRValue(a) * (100 - t) + GetRValue(b) * t) / 100,
             (GetGValue(a) * (100 - t) + GetGValue(b) * t) / 100,
             (GetBValue(a) * (100 - t) + GetBValue(b) * t) / 100);
}

/* ------------------------------------------------------------------ canvas */
void draw_fill(int x, int y, int w, int h, COLORREF c) { gpu_quad(x, y, w, h, GPU_SOLID, 0, c); }

static int hairline(void) { return app_scale(1) > 0 ? app_scale(1) : 1; }

void draw_round(Box b, int radius, COLORREF c) { gpu_round(b.x, b.y, b.w, b.h, radius, 0, c, 255); }

void draw_panel(Box b, int radius, COLORREF fill, COLORREF edge) {
  int t = hairline();
  draw_round(b, radius, edge);
  draw_round((Box){ b.x + t, b.y + t, b.w - 2 * t, b.h - 2 * t }, radius - t, fill);
}

void draw_shadow(Box b, int radius, int blur, COLORREF bg) {
  /* a light theme needs much less to read as depth */
  int alpha = GetRValue(bg) + GetGValue(bg) + GetBValue(bg) > 384 ? 45 : 130;
  gpu_round(b.x, b.y + blur / 3, b.w, b.h, radius, blur, RGB(0, 0, 0), alpha);
}

static void draw_frame(Box b, int t, COLORREF c) {
  draw_fill(b.x, b.y, b.w, t, c);
  draw_fill(b.x, b.y + b.h - t, b.w, t, c);
  draw_fill(b.x, b.y, t, b.h, c);
  draw_fill(b.x + b.w - t, b.y, t, b.h, c);
}

static void put_glyph(const Glyph *g, int x, int y, COLORREF c) {
  if (g->w) gpu_quad(x + g->ox, y + g->oy, g->w, g->h, g->u, g->v, c);
}

static uint32_t next_codepoint(const wchar_t **s) {
  uint32_t c = *(*s)++;
  if (c >= 0xD800 && c <= 0xDBFF && **s >= 0xDC00 && **s <= 0xDFFF)
    c = 0x10000 + ((c - 0xD800) << 10) + (*(*s)++ - 0xDC00);
  return c;
}

static int text_width(const wchar_t *s, bool bold) {
  int w = 0;
  while (*s) w += glyph_ui(next_codepoint(&s), bold)->advance;
  return w;
}

/* Chrome text at (x, y), cut off with an ellipsis past max_w. */
static void draw_text(int x, int y, int max_w, const wchar_t *s, bool bold, COLORREF c) {
  const Glyph *dots = NULL;
  int pen = 0;
  if (text_width(s, bold) > max_w) {
    dots = glyph_ui(0x2026, bold);
    max_w -= dots->advance;
  }
  while (*s) {
    const Glyph *g = glyph_ui(next_codepoint(&s), bold);
    if (pen + g->advance > max_w) break;
    put_glyph(g, x + pen, y, c);
    pen += g->advance;
  }
  if (dots && max_w >= 0) put_glyph(dots, x + pen, y, c);
}

/* One line of text, centred vertically in the box. */
void draw_label(Box r, const wchar_t *s, bool bold, COLORREF c, Align align) {
  if (r.w <= 0) return;
  int x = r.x;
  if (align != ALIGN_LEFT) {
    int w = text_width(s, bold);
    if (w < r.w) x += align == ALIGN_RIGHT ? r.w - w : (r.w - w) / 2;
  }
  draw_text(x, r.y + (r.h - glyph_ui_height()) / 2, r.w, s, bold, c);
}

int draw_keycap(int right, int mid_y, const wchar_t *keys, COLORREF base, COLORREF fg) {
  int w = text_width(keys, false) + app_scale(12), h = glyph_ui_height() + app_scale(2);
  Box b = { right - w, mid_y - h / 2, w, h };
  draw_panel(b, app_scale(5), mix(base, fg, 8), mix(base, fg, 18));
  draw_label(b, keys, false, mix(fg, base, 25), ALIGN_CENTER);
  return w;
}

/* ------------------------------------------------------------------ pane */
#define MAX_DRAW_COLS 1024

typedef struct {
  const Glyph *glyph; /* NULL: nothing to draw */
  COLORREF fg, bg;
  uint8_t width;      /* cells covered, 0 for the tail of a wide character */
  uint8_t underline;
  bool strike;
} CellInfo;

static void draw_cursor_shape(int style, int x, int y, int w, COLORREF color) {
  int t = app_scale(2);
  Box b = { x, y, w, app.cell_h };
  if (style == GHOSTTY_CURSOR_STYLE_BAR) draw_fill(x, y, t, app.cell_h, color);
  else if (style == GHOSTTY_CURSOR_STYLE_UNDERLINE) draw_fill(x, y + app.cell_h - t, w, t, color);
  else if (style == GHOSTTY_CURSOR_STYLE_BLOCK_HOLLOW) draw_frame(b, app_scale(1), color);
}

/* The cell the row iterator is on. */
static void read_cell(Pane *p, CellInfo *out, const GhosttyRenderStateColors *colors) {
  GhosttyCell cell = 0;
  uint32_t cp = 0;
  GhosttyCellContentTag tag = GHOSTTY_CELL_CONTENT_CODEPOINT;
  GhosttyCellWide wide = GHOSTTY_CELL_WIDE_NARROW;
  bool styled = false;
  if (ghostty_render_state_row_cells_get(p->cells, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_RAW, &cell) == GHOSTTY_SUCCESS) {
    static const GhosttyCellData keys[] = { GHOSTTY_CELL_DATA_CODEPOINT, GHOSTTY_CELL_DATA_CONTENT_TAG,
                                            GHOSTTY_CELL_DATA_WIDE, GHOSTTY_CELL_DATA_HAS_STYLING };
    void *values[] = { &cp, &tag, &wide, &styled };
    if (ghostty_cell_get_multi(cell, 4, keys, values, NULL) != GHOSTTY_SUCCESS) cp = 0;
  }
  out->width = wide == GHOSTTY_CELL_WIDE_WIDE ? 2 : wide == GHOSTTY_CELL_WIDE_SPACER_TAIL ? 0 : 1;
  out->fg = from_rgb(colors->foreground);
  out->bg = from_rgb(colors->background);
  out->underline = 0;
  out->strike = false;
  out->glyph = NULL;

  int variant = 0;
  bool invisible = false;
  bool text = tag == GHOSTTY_CELL_CONTENT_CODEPOINT || tag == GHOSTTY_CELL_CONTENT_CODEPOINT_GRAPHEME;
  /* most cells have no styling: skip the calls that would only say so */
  if (styled || !text) {
    GhosttyStyle st;
    ghostty_style_default(&st);
    if (styled) ghostty_render_state_row_cells_get(p->cells, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_STYLE, &st);
    GhosttyColorRgb rgb;
    if (ghostty_render_state_row_cells_get(p->cells, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_BG_COLOR, &rgb) == GHOSTTY_SUCCESS)
      out->bg = from_rgb(rgb);
    if (ghostty_render_state_row_cells_get(p->cells, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_FG_COLOR, &rgb) == GHOSTTY_SUCCESS)
      out->fg = from_rgb(rgb);
    bool bold = (st.flags & GHOSTTY_STYLE_FLAG_BOLD) != 0;
    if (bold && app.set.bold_style != BOLD_FONT && st.fg_color.tag == GHOSTTY_STYLE_COLOR_PALETTE &&
        st.fg_color.value.palette < 8)
      out->fg = from_rgb(colors->palette[st.fg_color.value.palette + 8]);
    if (st.flags & GHOSTTY_STYLE_FLAG_INVERSE) { COLORREF t = out->fg; out->fg = out->bg; out->bg = t; }
    if (st.flags & GHOSTTY_STYLE_FLAG_FAINT) out->fg = mix(out->fg, out->bg, 40);
    variant = (bold && app.set.bold_style != BOLD_BRIGHT ? 1 : 0) |
              (st.flags & GHOSTTY_STYLE_FLAG_ITALIC ? 2 : 0);
    invisible = (st.flags & GHOSTTY_STYLE_FLAG_INVISIBLE) != 0;
    out->underline = (uint8_t)GHOSTTY_STYLE_UNDERLINE(st);
    out->strike = (st.flags & GHOSTTY_STYLE_FLAG_STRIKETHROUGH) != 0;
  }

  if (!text || invisible || !out->width || cp <= 0x20 || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) return;
  if (tag == GHOSTTY_CELL_CONTENT_CODEPOINT_GRAPHEME) {
    uint32_t cps[16];
    GhosttyCodepointBuffer buf = { cps, 16, 0 };
    GhosttyResult r = ghostty_render_state_row_cells_get(p->cells, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_GRAPHEMES_BUF, &buf);
    if ((r == GHOSTTY_SUCCESS || r == GHOSTTY_OUT_OF_SPACE) && buf.len) {
      out->glyph = glyph_cell(cps, buf.len < 16 ? (int)buf.len : 16, variant, out->width);
      return;
    }
  }
  out->glyph = glyph_cell(&cp, 1, variant, out->width);
}

static void draw_grid(Pane *p, bool focused, int dim, const Span *spans, int nspans) {
  GhosttyRenderStateColors colors = GHOSTTY_INIT_SIZED(GhosttyRenderStateColors);
  const Theme *th = theme_get(app.set.theme);
  if (ghostty_render_state_get(p->rs, GHOSTTY_RENDER_STATE_DATA_COLORS, &colors) != GHOSTTY_SUCCESS) return;
  COLORREF def_bg = from_rgb(colors.background), def_fg = from_rgb(colors.foreground);
  COLORREF cursor_color = colors.cursor_has_value ? from_rgb(colors.cursor) : def_fg;

  GhosttyRenderStateCursor cur = GHOSTTY_INIT_SIZED(GhosttyRenderStateCursor);
  bool have_cur = ghostty_render_state_get(p->rs, GHOSTTY_RENDER_STATE_DATA_CURSOR, &cur) == GHOSTTY_SUCCESS &&
                  cur.visible && cur.viewport_has_value && !p->exited;
  if (have_cur && focused && app.focused && cur.blinking && !app.cursor_on) have_cur = false;
  if (copy_pane() == p->id) have_cur = false; /* copy mode shows its own */
  int cur_style = focused && app.focused ? (int)cur.visual_style : (int)GHOSTTY_CURSOR_STYLE_BLOCK_HOLLOW;
  if (app.scripted && focused) cur_style = (int)cur.visual_style;
  int cur_x = cur.viewport_x - (cur.wide_tail && cur.viewport_x ? 1 : 0);

  draw_fill(p->grid.x, p->grid.y, p->grid.w, p->grid.h, def_bg);
  if (ghostty_render_state_get(p->rs, GHOSTTY_RENDER_STATE_DATA_ROW_ITERATOR, &p->rows_it) != GHOSTTY_SUCCESS) return;

  static CellInfo cells[MAX_DRAW_COLS];
  int cols = p->cols < MAX_DRAW_COLS ? p->cols : MAX_DRAW_COLS;
  int line = app_scale(1) > 0 ? app_scale(1) : 1;
  int underline_y = glyph_underline_y();

  for (int row = 0; ghostty_render_state_row_iterator_next(p->rows_it) && row < p->rows; row++) {
    if (ghostty_render_state_row_get(p->rows_it, GHOSTTY_RENDER_STATE_ROW_DATA_CELLS, &p->cells) != GHOSTTY_SUCCESS)
      continue;
    GhosttyRenderStateRowSelection sel = GHOSTTY_INIT_SIZED(GhosttyRenderStateRowSelection);
    bool has_sel = ghostty_render_state_row_get(p->rows_it, GHOSTTY_RENDER_STATE_ROW_DATA_SELECTION, &sel) == GHOSTTY_SUCCESS;
    int y = p->grid.y + row * app.cell_h;

    int n = 0;
    bool block_here = false;
    for (; n < cols && ghostty_render_state_row_cells_next(p->cells); n++) {
      CellInfo *c = &cells[n];
      read_cell(p, c, &colors);
      if (has_sel && n >= sel.start_x && n <= sel.end_x) c->bg = cref(th->selection);
      for (int s = 0; s < nspans; s++) {
        if (spans[s].row != row || n < spans[s].x0 || n > spans[s].x1) continue;
        switch (spans[s].kind) {
          case SPAN_MATCH: c->bg = mix(cref(th->ansi[3]), def_bg, 62); break;
          case SPAN_CURRENT: c->bg = cref(th->ansi[3]); c->fg = def_bg; break;
          case SPAN_LINK: c->underline = 1; break;
          case SPAN_CURSOR: c->bg = cref(th->accent); c->fg = def_bg; break;
        }
      }
      if (have_cur && cur_style == (int)GHOSTTY_CURSOR_STYLE_BLOCK && row == cur.viewport_y && n == cur_x) {
        c->fg = c->bg;
        c->bg = cursor_color;
        block_here = true;
      }
      if (dim) { c->fg = mix(c->fg, def_bg, dim); c->bg = mix(c->bg, def_bg, dim); }
    }

    /* backgrounds first, so a glyph that leans into the next cell survives;
     * neighbours of one color become one rectangle */
    int from = 0;
    COLORREF run = def_bg;
    for (int col = 0; col <= n; col++) {
      COLORREF bg = col == n ? def_bg : cells[col].width ? cells[col].bg : run;
      if (col < n && bg == run) continue;
      if (run != def_bg)
        draw_fill(p->grid.x + from * app.cell_w, y, (col - from) * app.cell_w, app.cell_h, run);
      run = bg;
      from = col;
    }

    for (int col = 0; col < n; col++) {
      const CellInfo *c = &cells[col];
      if (!c->width) continue;
      int x = p->grid.x + col * app.cell_w, w = c->width * app.cell_w;
      if (c->glyph) put_glyph(c->glyph, x, y, c->fg);
      if (c->underline) {
        draw_fill(x, y + underline_y, w, line, c->fg);
        if (c->underline == 2) draw_fill(x, y + underline_y - 2 * line, w, line, c->fg);
      }
      if (c->strike) draw_fill(x, y + app.cell_h / 2, w, line, c->fg);
    }

    if (have_cur && !block_here && row == cur.viewport_y && cur_x < n)
      draw_cursor_shape(cur_style, p->grid.x + cur_x * app.cell_w, y,
                        (cells[cur_x].width == 2 ? 2 : 1) * app.cell_w, cursor_color);
  }
  GhosttyRenderStateDirty clean = GHOSTTY_RENDER_STATE_DIRTY_FALSE;
  ghostty_render_state_set(p->rs, GHOSTTY_RENDER_STATE_OPT_DIRTY, &clean);
}

/* ------------------------------------------------------------------ status */
typedef struct {
  StatusState state;
  StatusKind kind;
  int progress;
  bool unseen;
  char text[256];
} Summary;

static void summarise(Pane *p, Summary *s) {
  pane_lock(p);
  const StatusRecord *r = status_top(&p->meta.status);
  if (r && r->state > s->state) {
    s->state = r->state;
    s->kind = r->kind;
    s->progress = r->progress;
    strncpy_s(s->text, sizeof s->text, r->msg[0] ? r->msg : r->title[0] ? r->title : r->app, _TRUNCATE);
  } else if (!r && p->meta.progress >= 0 && s->state < ST_WORKING) {
    s->state = ST_WORKING; /* programs that only send OSC 9;4 */
    s->progress = p->meta.progress <= 100 ? p->meta.progress : -1;
    s->text[0] = 0;
  }
  if (p->meta.status.unseen) s->unseen = true;
  pane_unlock(p);
}

static Summary tab_summary(const Tab *t) {
  Summary s = { .progress = -1 };
  int ids[LAYOUT_MAX_PANES];
  int n = layout_panes(&t->layout, ids, LAYOUT_MAX_PANES);
  for (int i = 0; i < n; i++) {
    Pane *p = pane_by_id(ids[i]);
    if (p) summarise(p, &s);
  }
  return s;
}

static COLORREF state_color(const Theme *th, StatusState st) {
  switch (st) {
    case ST_BLOCKED: return cref(th->ansi[3]);
    case ST_ERROR: return cref(th->ansi[1]);
    case ST_WORKING: return cref(th->ansi[4]);
    case ST_DONE: return cref(th->ansi[2]);
    default: return cref(th->ansi[8]);
  }
}

static void state_word(const Summary *s, wchar_t *out, int cap) {
  static const wchar_t *kinds[] = { L"", L": permission", L": question", L": sign-in" };
  if (s->progress >= 0)
    _snwprintf_s(out, (size_t)cap, _TRUNCATE, L"%hs %d%%", status_name(s->state), s->progress);
  else
    _snwprintf_s(out, (size_t)cap, _TRUNCATE, L"%hs%ls", status_name(s->state), kinds[s->kind]);
}

/* Draws the indicator right-aligned at `right`; returns its width. */
static int draw_indicator(const Theme *th, const Summary *s, int right, int mid_y) {
  if (s->state == ST_NONE) return 0;
  COLORREF c = state_color(th, s->state);
  if ((s->state == ST_DONE || s->state == ST_ERROR) && !s->unseen) c = mix(c, cref(th->bg), 45);
  if (app.set.status_style == SSTYLE_DOT) {
    int d = app_scale(8);
    put_glyph(glyph_dot(d), right - d, mid_y - d / 2, c);
    return d;
  }
  wchar_t text[48];
  if (app.set.status_style == SSTYLE_GLYPH) {
    const wchar_t *g = s->state == ST_BLOCKED ? L"!" : s->state == ST_ERROR ? L"\x2715"
                     : s->state == ST_DONE ? L"\x2713" : s->state == ST_WORKING ? L"\x2026" : L"\x25CB";
    wcscpy_s(text, 48, g);
  } else {
    state_word(s, text, 48);
  }
  int w = text_width(text, true);
  draw_text(right - w, mid_y - glyph_ui_height() / 2, w, text, true, c);
  return w;
}

/* ------------------------------------------------------------------ chrome */
static Box tab_rects[MAX_TABS + 1];
static int ntab_rects;
static Box close_rects[MAX_TABS]; /* w == 0: that tab has no button */
static Box settings_hint;

static void tab_name(int i, wchar_t *out, int cap) {
  wchar_t title[256] = L"";
  Pane *p = pane_by_id(app.tab[i].focus);
  if (p) {
    pane_lock(p);
    wcsncpy_s(title, 256, p->meta.title, _TRUNCATE);
    pane_unlock(p);
  }
  /* shells often use their full path as the title: show just the file name */
  wchar_t *slash = wcsrchr(title, L'\\');
  const wchar_t *name = slash && slash[1] ? slash + 1 : title;
  if (!name[0]) name = L"shell";
  size_t len = wcslen(name);
  if (len > 4 && _wcsicmp(name + len - 4, L".exe") == 0) title[(name - title) + len - 4] = 0;
  _snwprintf_s(out, (size_t)cap, _TRUNCATE, L"%ls", name);
}

/* The tab and status bars: the terminal's own color unless asked otherwise. */
static COLORREF chrome_color(const Theme *th) {
  return app.set.chrome == CHROME_SHADED ? mix(cref(th->bg), cref(th->fg), 7) : cref(th->bg);
}

static bool box_has(Box r, int x, int y) { return x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h; }

/* The colors of one tab bar frame. */
typedef struct { COLORREF base, fg, muted, raised, edge, hover, press; } Ink;

static Ink chrome_ink(const Theme *th) {
  COLORREF base = chrome_color(th), fg = cref(th->fg);
  Ink k = { base, fg, mix(fg, base, 38), mix(base, fg, 10), mix(base, fg, 17), mix(base, fg, 5), mix(base, fg, 20) };
  return k;
}

/* Where tab i is, the "+" being i == ntabs. The whole cell takes clicks. */
static Box tab_cell(Box bar, int i) {
  bool soft = app.set.ui_style == STYLE_SOFT;
  int pad = soft ? app_scale(6) : 0;
  if (app.set.tab_bar == TABS_LEFT) {
    bool two_lines = app.set.status_style == SSTYLE_WORD;
    int row = app_scale(soft ? (two_lines ? 52 : 36) : (two_lines ? 46 : 30));
    return (Box){ bar.x, bar.y + pad + i * row, bar.w, row };
  }
  int plus = app_scale(32);
  int width = (bar.w - plus - 2 * pad) / (app.ntabs > 0 ? app.ntabs : 1);
  if (width > app_scale(220)) width = app_scale(220);
  if (width < 1) width = 1;
  return (Box){ bar.x + pad + i * width, bar.y, i == app.ntabs ? plus : width, bar.h };
}

/* The rounded shape drawn inside a cell. */
static Box tab_pill(Box r) {
  if (app.set.tab_bar == TABS_LEFT)
    return (Box){ r.x + app_scale(8), r.y + app_scale(2), r.w - app_scale(16), r.h - app_scale(4) };
  return (Box){ r.x + app_scale(2), r.y + app_scale(5), r.w - app_scale(4), r.h - app_scale(10) };
}

static void draw_tab_soft(const Theme *th, const Ink *k, int i, Box r) {
  bool vertical = app.set.tab_bar == TABS_LEFT;
  bool active = i == app.cur;
  bool over = !app.palette.open && box_has(r, app.hover.x, app.hover.y);
  Box pill = tab_pill(r);
  int radius = app_scale(7);
  if (active) {
    draw_shadow(pill, radius, app_scale(5), k->base);
    draw_panel(pill, radius, k->raised, k->edge);
  } else if (over) {
    draw_round(pill, radius, k->hover);
  }
  COLORREF under = active ? k->raised : over ? k->hover : k->base;

  Summary s = tab_summary(&app.tab[i]);
  bool two_lines = vertical && app.set.status_style == SSTYLE_WORD;
  Box top = pill; /* the title's share of the tab */
  if (two_lines && s.state != ST_NONE) top.h = pill.h / 2 + app_scale(3);
  int x = pill.x + app_scale(8), right = pill.x + pill.w - app_scale(6);

  if (app.set.tab_label != LABEL_TITLE) {
    int d = app_scale(18);
    Box badge = { x, top.y + (top.h - d) / 2, d, d };
    wchar_t number[8];
    _snwprintf_s(number, 8, _TRUNCATE, L"%d", i + 1);
    draw_round(badge, app_scale(5), active ? cref(th->accent) : mix(under, k->fg, 11));
    draw_label(badge, number, true, active ? cref(th->bg) : k->muted, ALIGN_CENTER);
    x += d + app_scale(8);
  }

  /* the button keeps its room when hidden, so nothing moves under the mouse */
  int close = app.set.tab_close && r.w >= app_scale(64) ? app_scale(20) : 0;
  if (close && (active || over)) {
    Box b = { right - close, top.y + (top.h - close) / 2, close, close };
    close_rects[i] = b;
    bool on = box_has(b, app.hover.x, app.hover.y);
    if (on) draw_round(b, app_scale(5), k->press);
    draw_label(b, L"\x00D7", false, on ? k->fg : k->muted, ALIGN_CENTER);
  }
  right -= close;

  if (two_lines && s.state != ST_NONE) {
    wchar_t word[48];
    state_word(&s, word, 48);
    draw_text(x, pill.y + top.h - app_scale(3), pill.x + pill.w - x - app_scale(6), word, false,
              state_color(th, s.state));
  } else {
    int used = draw_indicator(th, &s, right - app_scale(2), top.y + top.h / 2);
    if (used) right -= used + app_scale(8);
  }
  if (app.set.tab_label != LABEL_NUMBER) {
    wchar_t name[256];
    tab_name(i, name, 256);
    draw_label((Box){ x, top.y, right - x, top.h }, name, active || s.unseen,
               active || over ? k->fg : k->muted, ALIGN_LEFT);
  }
}

static void draw_plus_soft(const Ink *k, Box r) {
  bool vertical = app.set.tab_bar == TABS_LEFT;
  bool over = !app.palette.open && box_has(r, app.hover.x, app.hover.y);
  Box pill = tab_pill(r);
  if (over) draw_round(pill, app_scale(7), k->hover);
  COLORREF c = over ? k->fg : k->muted;
  if (!vertical) {
    draw_label(pill, L"+", false, c, ALIGN_CENTER);
    return;
  }
  /* lined up with the badges and titles above it */
  Box sign = { pill.x + app_scale(8), pill.y, app_scale(18), pill.h };
  draw_label(sign, L"+", false, c, ALIGN_CENTER);
  int x = sign.x + sign.w + app_scale(8);
  draw_label((Box){ x, pill.y, pill.x + pill.w - x, pill.h }, L"New tab", false, c, ALIGN_LEFT);
}

static void draw_tab_flat(const Theme *th, int i, Box r) {
  COLORREF bg = cref(th->bg), fg = cref(th->fg), muted = mix(fg, bg, 35);
  bool vertical = app.set.tab_bar == TABS_LEFT;
  bool two_lines = vertical && app.set.status_style == SSTYLE_WORD;
  bool active = i == app.cur;
  if (active) {
    draw_fill(r.x, r.y, r.w, r.h, bg);
    int t = app_scale(2);
    if (vertical) draw_fill(r.x, r.y, t, r.h, cref(th->accent));
    else if (app.set.tab_bar == TABS_TOP) draw_fill(r.x, r.y, r.w, t, cref(th->accent));
    else draw_fill(r.x, r.y + r.h - t, r.w, t, cref(th->accent));
  }
  Summary s = tab_summary(&app.tab[i]);
  int used = 0;
  Box top = r; /* the title's share of the tab */
  /* a very narrow tab keeps its whole width for clicking on */
  int close = app.set.tab_close && r.w >= app_scale(64) ? app_scale(20) : 0;
  if (two_lines && s.state != ST_NONE) {
    wchar_t word[48];
    state_word(&s, word, 48);
    top.h = r.h / 2 + app_scale(3);
    draw_text(r.x + app_scale(12), r.y + top.h - app_scale(2), r.w - app_scale(16), word, false,
              state_color(th, s.state));
  } else {
    used = draw_indicator(th, &s, r.x + r.w - app_scale(10) - close, r.y + r.h / 2);
  }
  if (close) {
    Box x = { r.x + r.w - close - app_scale(4), top.y, close, top.h };
    close_rects[i] = x;
    draw_label(x, L"\x00D7", false, muted, ALIGN_CENTER);
    used += close;
  }
  wchar_t name[256], title[280];
  tab_name(i, name, 256);
  if (app.set.tab_label == LABEL_NUMBER) _snwprintf_s(title, 280, _TRUNCATE, L"%d", i + 1);
  else if (app.set.tab_label == LABEL_NUMBER_TITLE) _snwprintf_s(title, 280, _TRUNCATE, L"%d  %ls", i + 1, name);
  else wcscpy_s(title, 280, name);
  draw_label((Box){ r.x + app_scale(12), top.y, r.w - app_scale(28) - used, top.h }, title,
             active || s.unseen, active ? fg : muted, ALIGN_LEFT);
}

/* One color for every line that separates things, so junctions look joined. */
static COLORREF line_color(const Theme *th) {
  return mix(cref(th->bg), cref(th->fg), app.set.ui_style == STYLE_SOFT ? 15 : 22);
}

static void draw_tabbar(const Theme *th) {
  Box bar = app_tabbar_box();
  ntab_rects = 0;
  if (bar.w <= 0 || bar.h <= 0) return;
  Ink k = chrome_ink(th);
  draw_fill(bar.x, bar.y, bar.w, bar.h, k.base);
  bool soft = app.set.ui_style == STYLE_SOFT;
  bool vertical = app.set.tab_bar == TABS_LEFT;

  for (int i = 0; i <= app.ntabs; i++) {
    Box r = tab_cell(bar, i);
    tab_rects[ntab_rects++] = r;
    if (i < MAX_TABS) close_rects[i] = (Box){ 0 };
    if (i < app.ntabs) {
      if (soft) draw_tab_soft(th, &k, i, r);
      else draw_tab_flat(th, i, r);
    } else if (soft) {
      draw_plus_soft(&k, r);
    } else {
      if (vertical) r.w = app_scale(32);
      draw_label(r, L"+", false, mix(cref(th->fg), cref(th->bg), 35), ALIGN_CENTER);
    }
  }

  /* a hairline on the side of the tab bar that faces the terminal */
  if (app.set.tab_line == LINE_ON) {
    int t = hairline();
    COLORREF line = line_color(th);
    if (vertical) draw_fill(bar.x + bar.w - t, bar.y, t, bar.h, line);
    else draw_fill(bar.x, app.set.tab_bar == TABS_TOP ? bar.y + bar.h - t : bar.y, bar.w, t, line);
  }
}

int render_tab_at(int x, int y) {
  for (int i = 0; i < ntab_rects; i++)
    if (box_has(tab_rects[i], x, y)) return i;
  return -1;
}

int render_tab_close_at(int x, int y) {
  for (int i = 0; i + 1 < ntab_rects && i < MAX_TABS; i++)
    if (box_has(close_rects[i], x, y)) return i;
  return -1;
}

bool render_settings_hint_at(int x, int y) { return box_has(settings_hint, x, y); }

int render_hover_at(int x, int y) {
  if (app.set.ui_style != STYLE_SOFT) return -1;
  if (render_settings_hint_at(x, y)) return -2;
  int tab = render_tab_at(x, y);
  return tab < 0 ? -1 : tab * 2 + (render_tab_close_at(x, y) == tab);
}

/* The split dividers of the current tab, each run on until it meets another
 * line or the window's edge. Returns how many. */
static int divider_boxes(Box out[LAYOUT_MAX_NODES]) {
  if (!app.ntabs || cur_tab()->zoomed) return 0;
  const Layout *l = &cur_tab()->layout;
  Box area = app_pane_area(), card = app_card_box(), tabs = app_tabbar_box(), status = app_statusbar_box();
  int left = area.x, top = area.y, right = area.x + area.w, bottom = area.y + area.h;
  if (card.w) { /* to the card's outline */
    int t = hairline();
    left = card.x + t;
    top = card.y + t;
    right = card.x + card.w - t;
    bottom = card.y + card.h - t;
  } else if (status.h && !(tabs.w && app.set.tab_bar == TABS_BOTTOM)) {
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

static void draw_dividers(const Theme *th) {
  Box d[LAYOUT_MAX_NODES];
  int n = divider_boxes(d);
  COLORREF c = app.set.divider == DIVIDER_GAP ? mix(cref(th->bg), cref(th->fg), 7) : line_color(th);
  for (int i = 0; i < n; i++) draw_fill(d[i].x, d[i].y, d[i].w, d[i].h, c);
}

/* Moves `right` left until [right - width, right] is clear of every divider that
 * reaches the status bar. */
static int clear_of_dividers(Box bar, int right, int width, const Box *d, int n) {
  int gap = app_scale(10);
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

static void draw_statusbar(const Theme *th) {
  Box b = app_statusbar_box();
  settings_hint = (Box){ 0 };
  if (b.h <= 0) return;
  COLORREF bg = cref(th->bg), fg = cref(th->fg);
  bool soft = app.set.ui_style == STYLE_SOFT;
  Ink k = chrome_ink(th);
  draw_fill(b.x, b.y, b.w, b.h, k.base);
  draw_dividers(th); /* again: they run through this bar */
  Box lines[LAYOUT_MAX_NODES];
  int nlines = divider_boxes(lines);

  wchar_t info[200] = L"";
  Pane *p = focused_pane();
  if (p) {
    GhosttyTerminalScrollbar sb = { 0 };
    pane_lock(p);
    ghostty_terminal_get(p->term, GHOSTTY_TERMINAL_DATA_SCROLLBAR, &sb);
    pane_unlock(p);
    unsigned long long below = sb.total > sb.offset + sb.len ? sb.total - sb.offset - sb.len : 0;
    wchar_t scrolled[64] = L"";
    if (below) _snwprintf_s(scrolled, 64, _TRUNCATE, L"\x2191%llu lines    ", below);
    _snwprintf_s(info, 200, _TRUNCATE, L"%ls%ls%d\x00D7%d", scrolled, cur_tab()->zoomed ? L"zoomed    " : L"",
                 p->cols, p->rows);
  }
  Box r = { b.x + app_scale(10), b.y, b.w - app_scale(20), b.h };
  int taken = 0; /* by the right hand side */
  if (p && soft) {
    /* [Ctrl+Shift+P] settings, as one thing to click */
    const wchar_t *keys = L"Ctrl+Shift+P", *word = L"settings";
    int ww = text_width(word, false), kw = text_width(keys, false) + app_scale(12);
    int pad = app_scale(6), w = kw + pad + ww;
    int all = w + app_scale(20) + text_width(info, false);
    r.w = clear_of_dividers(b, r.x + r.w, all, lines, nlines) - r.x;
    settings_hint = (Box){ r.x + r.w - w - pad, b.y, w + 2 * pad, b.h };
    bool over = !app.palette.open && box_has(settings_hint, app.hover.x, app.hover.y);
    if (over)
      draw_round((Box){ settings_hint.x, b.y + app_scale(2), settings_hint.w, b.h - app_scale(4) }, app_scale(6),
                 k.hover);
    draw_label((Box){ r.x + r.w - ww, b.y, ww, b.h }, word, false, over ? k.fg : k.muted, ALIGN_LEFT);
    draw_keycap(r.x + r.w - ww - pad, b.y + b.h / 2, keys, over ? k.hover : k.base, k.fg);
    Box left_of = { r.x, b.y, r.w - w - app_scale(20), b.h };
    draw_label(left_of, info, false, k.muted, ALIGN_RIGHT);
    taken = all;
  } else if (p) {
    wchar_t right[256];
    _snwprintf_s(right, 256, _TRUNCATE, L"%ls    Ctrl+Shift+P  settings", info);
    r.w = clear_of_dividers(b, r.x + r.w, text_width(right, false), lines, nlines) - r.x;
    draw_label(r, right, false, mix(fg, bg, 30), ALIGN_RIGHT);
    int hint = text_width(L"Ctrl+Shift+P  settings", false);
    settings_hint = (Box){ r.x + r.w - hint, b.y, hint, b.h };
    taken = text_width(right, false);
  }
  r.w -= taken + app_scale(20);

  /* a passing message may cover a divider; the standing status stops at it */
  bool passing = app.leader_pending || (app.toast[0] && GetTickCount64() < app.toast_until);
  for (int i = 0; i < nlines && !passing; i++)
    if (lines[i].y + lines[i].h > b.y && lines[i].x > r.x && lines[i].x - app_scale(10) < r.x + r.w)
      r.w = lines[i].x - app_scale(10) - r.x;

  wchar_t left[512] = L"";
  COLORREF color = mix(fg, bg, 15);
  bool bold = false;
  if (app.leader_pending) {
    wcscpy_s(left, 512, L"LEADER   c tab   v/s split   x close   hjkl focus   z zoom   n/p tabs   : settings");
    color = cref(th->accent);
    bold = true;
  } else if (app.toast[0] && GetTickCount64() < app.toast_until) {
    wcscpy_s(left, 512, app.toast);
  } else if (p && (app.set.status_where == SWHERE_TAB_STATUS || app.set.status_where == SWHERE_ALL)) {
    Summary s = { .progress = -1 };
    summarise(p, &s);
    if (s.state != ST_NONE) {
      wchar_t word[48], msg[256] = L"";
      state_word(&s, word, 48);
      MultiByteToWideChar(CP_UTF8, 0, s.text, -1, msg, 255);
      msg[255] = 0;
      _snwprintf_s(left, 512, _TRUNCATE, L"%ls    %ls", word, msg);
      color = state_color(th, s.state);
    }
  }
  /* other panes waiting for you */
  if (!left[0]) {
    int waiting = 0;
    for (int t = 0; t < app.ntabs; t++) {
      int ids[LAYOUT_MAX_PANES];
      int n = layout_panes(&app.tab[t].layout, ids, LAYOUT_MAX_PANES);
      for (int i = 0; i < n; i++) {
        Pane *q = pane_by_id(ids[i]);
        if (!q || q == p) continue;
        Summary s = { .progress = -1 };
        summarise(q, &s);
        if (s.state == ST_BLOCKED || s.unseen) waiting++;
      }
    }
    if (waiting) {
      _snwprintf_s(left, 512, _TRUNCATE, L"%d pane%ls waiting for you    Ctrl+Shift+J", waiting, waiting == 1 ? L"" : L"s");
      color = cref(th->ansi[3]);
    }
  }
  if (passing && left[0]) {
    int w = text_width(left, bold);
    draw_fill(r.x - app_scale(4), b.y, (w < r.w ? w : r.w) + app_scale(8), b.h, k.base);
  }
  draw_label(r, left, bold, color, ALIGN_LEFT);
}

/* A small panel in the pane's top right corner: the search bar, or a reminder
 * that copy mode has the keyboard. */
static void draw_corner(const Theme *th, Pane *p) {
  bool search = find_shown() && find_pane() == p->id;
  if (!search && copy_pane() != p->id) return;
  COLORREF bg = cref(th->bg), fg = cref(th->fg);
  wchar_t text[160], count[48] = L"";
  if (search) {
    wchar_t needle[128];
    find_describe(needle, 128, count, 48);
    _snwprintf_s(text, 160, _TRUNCATE, L"Find: %ls\x258f", needle);
  } else {
    wcscpy_s(text, 160, copy_selecting() ? L"Selecting   y copies   Esc drops it"
                                         : L"Copy mode   v select   / find   Esc leaves");
  }
  int pad = app_scale(10), h = glyph_ui_height() + app_scale(12);
  int w = search ? app_scale(300) : text_width(text, false) + 2 * pad;
  if (w > p->box.w - app_scale(16)) w = p->box.w - app_scale(16);
  if (w <= 2 * pad) return;
  Box b = { p->box.x + p->box.w - w - app_scale(10), p->box.y + app_scale(6), w, h };
  if (app.set.ui_style == STYLE_SOFT) {
    draw_shadow(b, app_scale(8), app_scale(10), bg);
    draw_panel(b, app_scale(8), mix(bg, fg, 10), mix(bg, fg, 22));
  } else {
    draw_fill(b.x, b.y, b.w, b.h, mix(bg, fg, 18));
  }
  int right = count[0] ? text_width(count, false) + pad : 0;
  Box line = { b.x + pad, b.y, b.w - 2 * pad - right, b.h };
  /* a long search shows its end, where the typing happens */
  const wchar_t *shown = text;
  if (search)
    while (shown[0] && shown[1] && text_width(shown, false) > line.w) shown++;
  draw_label(line, shown, false, fg, ALIGN_LEFT);
  if (right) draw_label((Box){ b.x + b.w - pad - right, b.y, right, b.h }, count, false, mix(fg, bg, 35), ALIGN_RIGHT);
}

static void draw_pane(const Theme *th, Pane *p, bool focused, bool several) {
  /* Keep the previous picture while a program is mid-update (mode 2026),
   * but never for long: a crashed program must not freeze the screen. */
  /* from here on, new output asks for another frame */
  InterlockedExchange(&p->output_posted, 0);
  pane_lock(p);
  bool held = p->render_held && GetTickCount64() - p->held_since < 200;
  /* highlights first: copy mode may move the view and the selection */
  static Span spans[600];
  int nspans = copy_spans(p, spans, 1);
  nspans += find_spans(p, spans + nspans, 500);
  nspans += mouse_link_spans(p, spans + nspans, 600 - nspans);
  ASSERT(nspans <= 600);
  /* the cursor is applied last, over a match */
  if (nspans > 1 && spans[0].kind == SPAN_CURSOR) {
    Span cursor = spans[0];
    spans[0] = spans[nspans - 1];
    spans[nspans - 1] = cursor;
  }
  GhosttyResult r = GHOSTTY_SUCCESS;
  if (!held) r = ghostty_render_state_update(p->rs, p->term);
  GhosttyTerminalScrollbar sb = { 0 };
  ghostty_terminal_get(p->term, GHOSTTY_TERMINAL_DATA_SCROLLBAR, &sb);
  pane_unlock(p);
  if (r != GHOSTTY_SUCCESS) return;

  int dim = !focused && several ? (app.set.inactive_dim == DIM_SUBTLE ? 22 : app.set.inactive_dim == DIM_STRONG ? 48 : 0) : 0;
  COLORREF bg = cref(th->bg), fg = cref(th->fg);
  GhosttyRenderStateColors colors = GHOSTTY_INIT_SIZED(GhosttyRenderStateColors);
  bool have = ghostty_render_state_get(p->rs, GHOSTTY_RENDER_STATE_DATA_COLORS, &colors) == GHOSTTY_SUCCESS;
  draw_fill(p->box.x, p->box.y, p->box.w, p->box.h, have ? from_rgb(colors.background) : bg);
  draw_grid(p, focused, dim, spans, nspans);

  if (p->exited) {
    wchar_t msg[96];
    if (p->lost) wcscpy_s(msg, 96, L"  disconnected from the session host - Enter closes the pane  ");
    else _snwprintf_s(msg, 96, _TRUNCATE, L"  process exited (code %lu) - Enter closes the pane  ", p->exit_code);
    Box note = { p->box.x + app_scale(8), p->box.y + p->box.h - app_scale(28), text_width(msg, true),
                 glyph_ui_height() + app_scale(6) };
    if (app.set.ui_style == STYLE_SOFT) {
      draw_shadow(note, app_scale(7), app_scale(8), bg);
      draw_panel(note, app_scale(7), mix(bg, fg, 10), mix(bg, fg, 20));
    } else {
      draw_fill(note.x, note.y, note.w, note.h, mix(bg, fg, 18));
    }
    draw_label(note, msg, true, fg, ALIGN_LEFT);
  }

  bool scrolled = sb.total > sb.offset + sb.len;
  if (sb.total > sb.len && sb.total && app.set.scrollbar != SCROLLBAR_OFF &&
      (app.set.scrollbar == SCROLLBAR_ALWAYS || scrolled)) {
    int w = app_scale(4);
    int h = (int)((double)p->box.h * (double)sb.len / (double)sb.total);
    if (h < app_scale(16)) h = app_scale(16);
    double span = (double)(sb.total - sb.len);
    int y = p->box.y + (int)((double)(p->box.h - h) * ((double)sb.offset / span));
    draw_round((Box){ p->box.x + p->box.w - w - 1, y, w, h }, app.set.ui_style == STYLE_SOFT ? w / 2 : 0,
               mix(bg, fg, 40));
  }

  int t = app_scale(1) > 0 ? app_scale(1) : 1;
  if (app.set.status_where == SWHERE_TAB_BORDER || app.set.status_where == SWHERE_ALL) {
    Summary s = { .progress = -1 };
    summarise(p, &s);
    if (s.state == ST_BLOCKED || (s.state > ST_IDLE && s.unseen)) draw_frame(p->box, t * 2, state_color(th, s.state));
    else if (s.state == ST_WORKING) {
      /* in a card, run on to the outline rather than stop just short of it */
      int from = p->box.x, to = p->box.x + p->box.w;
      Box card = app_card_box(), area = app_pane_area();
      if (card.w && from == area.x) from = card.x + hairline();
      if (card.w && to == area.x + area.w) to = card.x + card.w - hairline();
      draw_fill(from, p->box.y, to - from, t * 2, mix(bg, state_color(th, s.state), 28));
      draw_fill(from, p->box.y, s.progress >= 0 ? (to - from) * s.progress / 100 : to - from, t * 2,
                state_color(th, s.state));
    }
  }
  if (focused && several && app.set.focus_border) draw_frame(p->box, t, cref(th->accent));
  if (GetTickCount64() < p->bell_until) draw_frame(p->box, t * 3, cref(th->ansi[11]));
  draw_corner(th, p);
}

/* ------------------------------------------------------------------ frame */
static float samples[4096]; /* ms spent building and submitting recent frames */
static unsigned frames;
static unsigned rebuilds; /* frames built again because the atlas ran out */

unsigned render_rebuilds(void) { return rebuilds; }

static double now_ms(void) {
  static LARGE_INTEGER f;
  LARGE_INTEGER t;
  if (!f.QuadPart) QueryPerformanceFrequency(&f);
  QueryPerformanceCounter(&t);
  return (double)t.QuadPart * 1000.0 / (double)f.QuadPart;
}

static void build(int w, int h) {
  const Theme *th = theme_get(app.set.theme);
  draw_fill(0, 0, w, h, cref(th->bg));
  Box card = app_card_box();
  if (card.w) draw_panel(card, app_scale(10), cref(th->bg), line_color(th));

  if (app.ntabs) {
    Tab *t = cur_tab();
    int ids[LAYOUT_MAX_PANES];
    int n = layout_panes(&t->layout, ids, LAYOUT_MAX_PANES);
    for (int i = 0; i < n; i++) {
      if (t->zoomed && ids[i] != t->focus) continue;
      Pane *p = pane_by_id(ids[i]);
      if (p) draw_pane(th, p, ids[i] == t->focus, n > 1 && !t->zoomed);
    }
  }
  draw_dividers(th);
  draw_tabbar(th);
  draw_statusbar(th);
  if (app.palette.open) palette_paint(w, h, app_scale(app.set.ui_style == STYLE_SOFT ? 28 : 24));
}

bool render_frame(bool present, const wchar_t *capture) {
  RECT r;
  GetClientRect(app.hwnd, &r);
  app.dirty = false;
  if (r.right <= 0 || r.bottom <= 0) return true;
  bool had_device = gpu_waitable() != NULL;
  if (!gpu_ready()) return false;
  if (!had_device) glyph_reset(); /* a new device has an empty atlas */

  double start = now_ms();
  if (!gpu_begin(r.right, r.bottom)) return false;
  build(r.right, r.bottom);
  /* Atlas full: empty it and draw this frame again, in case old glyphs filled
   * it. If this one screen does not fit, grow, or every frame would start over.
   * (At the largest size the glyphs that do not fit stay blank.) */
  for (bool emptied = false; glyph_overflowed(); emptied = true) {
    if (emptied && !gpu_atlas_grow()) break;
    glyph_reset();
    rebuilds++;
    if (!gpu_begin(r.right, r.bottom)) return false;
    build(r.right, r.bottom);
  }
  bool ok = gpu_end(capture);
  /* Present is not timed: with vsync it may wait, which is not our work */
  samples[frames++ % 4096] = (float)(now_ms() - start);
  if (present) ok = gpu_present() && ok;
  return ok;
}

static int by_value(const void *a, const void *b) {
  float x = *(const float *)a, y = *(const float *)b;
  return x < y ? -1 : x > y;
}

RenderStats render_stats(bool reset) {
  RenderStats s = { frames, 0, 0, 0 };
  static float sorted[4096];
  unsigned n = frames < 4096 ? frames : 4096;
  if (n) {
    memcpy(sorted, samples, n * sizeof *sorted);
    qsort(sorted, n, sizeof *sorted, by_value);
    s.p50 = sorted[n / 2];
    s.p99 = sorted[(size_t)n * 99 / 100];
    s.max = sorted[n - 1];
  }
  if (reset) frames = 0;
  return s;
}
