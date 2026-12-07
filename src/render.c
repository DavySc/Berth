/* render.c - what goes on screen: panes, tab bar, status bar, overlay. Every
 * frame is rebuilt as a list of rectangles and atlas glyphs (gpu.c, glyph.c). */
#include "berth.h"
#include "glyph.h"
#include "gpu.h"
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

static void draw_grid(Pane *p, bool focused, int dim) {
  GhosttyRenderStateColors colors = GHOSTTY_INIT_SIZED(GhosttyRenderStateColors);
  const Theme *th = theme_get(app.set.theme);
  if (ghostty_render_state_get(p->rs, GHOSTTY_RENDER_STATE_DATA_COLORS, &colors) != GHOSTTY_SUCCESS) return;
  COLORREF def_bg = from_rgb(colors.background), def_fg = from_rgb(colors.foreground);
  COLORREF cursor_color = colors.cursor_has_value ? from_rgb(colors.cursor) : def_fg;

  GhosttyRenderStateCursor cur = GHOSTTY_INIT_SIZED(GhosttyRenderStateCursor);
  bool have_cur = ghostty_render_state_get(p->rs, GHOSTTY_RENDER_STATE_DATA_CURSOR, &cur) == GHOSTTY_SUCCESS &&
                  cur.visible && cur.viewport_has_value && !p->exited;
  if (have_cur && focused && cur.blinking && !app.cursor_on) have_cur = false;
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
  const StatusRecord *r = status_top(&p->status);
  if (r && r->state > s->state) {
    s->state = r->state;
    s->kind = r->kind;
    s->progress = r->progress;
    strncpy_s(s->text, sizeof s->text, r->msg[0] ? r->msg : r->title[0] ? r->title : r->app, _TRUNCATE);
  } else if (!r && p->progress_9_4 >= 0 && s->state < ST_WORKING) {
    s->state = ST_WORKING; /* programs that only send OSC 9;4 */
    s->progress = p->progress_9_4 <= 100 ? p->progress_9_4 : -1;
    s->text[0] = 0;
  }
  if (p->status.unseen) s->unseen = true;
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

static void tab_title(int i, wchar_t *out, int cap) {
  wchar_t title[256] = L"";
  Pane *p = pane_by_id(app.tab[i].focus);
  if (p) {
    pane_lock(p);
    wcsncpy_s(title, 256, p->title, _TRUNCATE);
    pane_unlock(p);
  }
  /* shells often use their full path as the title: show just the file name */
  wchar_t *slash = wcsrchr(title, L'\\');
  const wchar_t *name = slash && slash[1] ? slash + 1 : title;
  if (!name[0]) name = L"shell";
  size_t len = wcslen(name);
  if (len > 4 && _wcsicmp(name + len - 4, L".exe") == 0) title[(name - title) + len - 4] = 0;
  if (app.set.tab_label == LABEL_NUMBER) _snwprintf_s(out, (size_t)cap, _TRUNCATE, L"%d", i + 1);
  else if (app.set.tab_label == LABEL_NUMBER_TITLE) _snwprintf_s(out, (size_t)cap, _TRUNCATE, L"%d  %ls", i + 1, name);
  else _snwprintf_s(out, (size_t)cap, _TRUNCATE, L"%ls", name);
}

/* The tab and status bars: the terminal's own color unless asked otherwise. */
static COLORREF chrome_color(const Theme *th) {
  return app.set.chrome == CHROME_SHADED ? mix(cref(th->bg), cref(th->fg), 7) : cref(th->bg);
}

static void draw_tabbar(const Theme *th) {
  Box bar = app_tabbar_box();
  ntab_rects = 0;
  if (bar.w <= 0 || bar.h <= 0) return;
  COLORREF bg = cref(th->bg), fg = cref(th->fg), muted = mix(fg, bg, 35);
  draw_fill(bar.x, bar.y, bar.w, bar.h, chrome_color(th));

  bool vertical = app.set.tab_bar == TABS_LEFT;
  int plus = app_scale(32);
  bool two_lines = vertical && app.set.status_style == SSTYLE_WORD;
  int row = app_scale(two_lines ? 46 : 30);
  int width = vertical ? bar.w : (bar.w - plus) / (app.ntabs > 0 ? app.ntabs : 1);
  if (!vertical && width > app_scale(220)) width = app_scale(220);
  if (!vertical && width < 1) width = 1;

  for (int i = 0; i <= app.ntabs; i++) {
    Box r;
    if (vertical) r = (Box){ bar.x, bar.y + i * row, bar.w, row };
    else r = (Box){ bar.x + i * width, bar.y, i == app.ntabs ? plus : width, bar.h };
    tab_rects[ntab_rects++] = r;
    if (i < MAX_TABS) close_rects[i] = (Box){ 0 };
    if (i == app.ntabs) {
      draw_label((Box){ r.x, r.y, vertical ? plus : r.w, r.h }, L"+", false, muted, ALIGN_CENTER);
      break;
    }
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
    wchar_t title[256];
    tab_title(i, title, 256);
    draw_label((Box){ r.x + app_scale(12), top.y, r.w - app_scale(28) - used, top.h }, title,
               active || s.unseen, active ? fg : muted, ALIGN_LEFT);
  }

  /* a hairline on the side of the tab bar that faces the terminal */
  if (app.set.tab_line) {
    int t = app_scale(1) > 0 ? app_scale(1) : 1;
    COLORREF line = mix(bg, fg, 22);
    if (vertical) draw_fill(bar.x + bar.w - t, bar.y, t, bar.h, line);
    else draw_fill(bar.x, app.set.tab_bar == TABS_TOP ? bar.y + bar.h - t : bar.y, bar.w, t, line);
  }
}

int render_tab_at(int x, int y) {
  for (int i = 0; i < ntab_rects; i++) {
    Box r = tab_rects[i];
    if (x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h) return i;
  }
  return -1;
}

int render_tab_close_at(int x, int y) {
  for (int i = 0; i + 1 < ntab_rects && i < MAX_TABS; i++) {
    Box r = close_rects[i];
    if (x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h) return i;
  }
  return -1;
}

bool render_settings_hint_at(int x, int y) {
  Box r = settings_hint;
  return x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h;
}

static void draw_statusbar(const Theme *th) {
  Box b = app_statusbar_box();
  settings_hint = (Box){ 0 };
  if (b.h <= 0) return;
  COLORREF bg = cref(th->bg), fg = cref(th->fg);
  draw_fill(b.x, b.y, b.w, b.h, chrome_color(th));

  wchar_t right[200] = L"";
  Pane *p = focused_pane();
  if (p) {
    GhosttyTerminalScrollbar sb = { 0 };
    pane_lock(p);
    ghostty_terminal_get(p->term, GHOSTTY_TERMINAL_DATA_SCROLLBAR, &sb);
    pane_unlock(p);
    unsigned long long below = sb.total > sb.offset + sb.len ? sb.total - sb.offset - sb.len : 0;
    wchar_t scrolled[64] = L"";
    if (below) _snwprintf_s(scrolled, 64, _TRUNCATE, L"\x2191%llu lines    ", below);
    _snwprintf_s(right, 200, _TRUNCATE, L"%ls%ls%d\x00D7%d    Ctrl+Shift+P  settings",
                 scrolled, cur_tab()->zoomed ? L"zoomed    " : L"", p->cols, p->rows);
  }
  Box r = { b.x + app_scale(10), b.y, b.w - app_scale(20), b.h };
  draw_label(r, right, false, mix(fg, bg, 30), ALIGN_RIGHT);
  if (p) {
    int hint = text_width(L"Ctrl+Shift+P  settings", false);
    settings_hint = (Box){ r.x + r.w - hint, b.y, hint, b.h };
  }
  r.w -= text_width(right, false) + app_scale(20);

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
  draw_label(r, left, bold, color, ALIGN_LEFT);
}

static void draw_pane(const Theme *th, Pane *p, bool focused, bool several) {
  /* Keep the previous picture while a program is mid-update (mode 2026),
   * but never for long: a crashed program must not freeze the screen. */
  /* from here on, new output asks for another frame */
  InterlockedExchange(&p->output_posted, 0);
  pane_lock(p);
  bool held = p->render_held && GetTickCount64() - p->held_since < 200;
  GhosttyResult r = GHOSTTY_SUCCESS;
  if (!held) r = ghostty_render_state_update(p->rs, p->term);
  GhosttyTerminalScrollbar sb = { 0 };
  ghostty_terminal_get(p->term, GHOSTTY_TERMINAL_DATA_SCROLLBAR, &sb);
  pane_unlock(p);
  if (r != GHOSTTY_SUCCESS) return;

  int dim = !focused && several ? (app.set.inactive_dim == DIM_SUBTLE ? 22 : app.set.inactive_dim == DIM_STRONG ? 48 : 0) : 0;
  COLORREF bg = cref(th->bg), fg = cref(th->fg);
  draw_fill(p->box.x, p->box.y, p->box.w, p->box.h, bg);
  draw_grid(p, focused, dim);

  if (p->exited) {
    wchar_t msg[96];
    if (p->lost) wcscpy_s(msg, 96, L"  disconnected from the session host - Enter closes the pane  ");
    else _snwprintf_s(msg, 96, _TRUNCATE, L"  process exited (code %lu) - Enter closes the pane  ", p->exit_code);
    Box note = { p->box.x + app_scale(8), p->box.y + p->box.h - app_scale(24), text_width(msg, true),
                 glyph_ui_height() };
    draw_fill(note.x, note.y, note.w, note.h, mix(bg, fg, 18));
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
    draw_fill(p->box.x + p->box.w - w - 1, y, w, h, mix(bg, fg, 40));
  }

  int t = app_scale(1) > 0 ? app_scale(1) : 1;
  if (app.set.status_where == SWHERE_TAB_BORDER || app.set.status_where == SWHERE_ALL) {
    Summary s = { .progress = -1 };
    summarise(p, &s);
    if (s.state == ST_BLOCKED || (s.state > ST_IDLE && s.unseen)) draw_frame(p->box, t * 2, state_color(th, s.state));
    else if (s.state == ST_WORKING) draw_fill(p->box.x, p->box.y,
                                         s.progress >= 0 ? p->box.w * s.progress / 100 : p->box.w, t * 2,
                                         state_color(th, s.state));
  }
  if (focused && several && app.set.focus_border) draw_frame(p->box, t, cref(th->accent));
  if (GetTickCount64() < p->bell_until) draw_frame(p->box, t * 3, cref(th->ansi[11]));
}

/* ------------------------------------------------------------------ frame */
static float samples[4096]; /* ms spent building and submitting recent frames */
static unsigned frames;

static double now_ms(void) {
  static LARGE_INTEGER f;
  LARGE_INTEGER t;
  if (!f.QuadPart) QueryPerformanceFrequency(&f);
  QueryPerformanceCounter(&t);
  return (double)t.QuadPart * 1000.0 / (double)f.QuadPart;
}

static void build(int w, int h) {
  const Theme *th = theme_get(app.set.theme);
  COLORREF divider = mix(cref(th->bg), cref(th->fg), app.set.divider == DIVIDER_GAP ? 7 : 22);
  Box area = app_pane_area();
  draw_fill(0, 0, w, h, cref(th->bg));
  draw_fill(area.x, area.y, area.w, area.h, divider);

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
  draw_tabbar(th);
  draw_statusbar(th);
  if (app.palette.open) palette_paint(w, h, app_scale(24));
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
  if (glyph_overflowed()) { /* atlas full: empty it and draw this frame again */
    glyph_reset();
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
