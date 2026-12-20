/* render.c - the window's side of drawing: collect what is on screen into a
 * FrameInput, have frame.c turn it into rectangles, give those to gpu.c.
 *
 * Collecting is the only step that reads a terminal, and it locks each pane
 * once. Whatever a frame is about to change (the settings panel's scroll
 * position, the view following the copy cursor) happens before it is read. */
#include "boardwin.h"
#include "render.h"
#include "app.h"
#include "modes.h"
#include "frame.h"
#include "glyph.h"
#include "gpu.h"
#include "mouse.h"
#include "theme.h"
#include <stdlib.h>
#include <string.h>

static_assert(GPU_SOLID == FRAME_SOLID, "the same mark for a solid rectangle");

#define MAX_DRAW_COLS 1024
#define PANE_SPANS 600
#define GRAPHEME_POOL 16384 /* beyond this a cluster shows its first character */

/* ------------------------------------------------------------------ the snapshot's storage
 * Reused from frame to frame. */
static PaneView views[LAYOUT_MAX_PANES];
static TabView tabs[MAX_TABS];
static FrameCell *cells; /* grows to what the visible panes need, then stays */
static size_t ncells;
static FrameRow rows[LAYOUT_MAX_PANES * TERM_MAX_ROWS];
static Span spans[LAYOUT_MAX_PANES * PANE_SPANS];
static uint32_t graphemes[GRAPHEME_POOL];
static int ngraphemes;
static PaletteView palette_shown;
static BoardView board_shown;
static FrameHits hits; /* what the last frame put where */

static uint32_t from_rgb(GhosttyColorRgb c) { return RGB(c.r, c.g, c.b); }
static uint32_t cref(uint32_t c) { return RGB((c >> 16) & 255, (c >> 8) & 255, c & 255); }

/* ------------------------------------------------------------------ cells */
/* The cell the row iterator is on. */
static void read_cell(Pane *p, FrameCell *out, const GhosttyRenderStateColors *colors) {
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
  *out = (FrameCell){ .fg = from_rgb(colors->foreground), .bg = from_rgb(colors->background),
                      .width = wide == GHOSTTY_CELL_WIDE_WIDE ? 2 : wide == GHOSTTY_CELL_WIDE_SPACER_TAIL ? 0 : 1 };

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
    if (st.flags & GHOSTTY_STYLE_FLAG_INVERSE) { uint32_t t = out->fg; out->fg = out->bg; out->bg = t; }
    if (st.flags & GHOSTTY_STYLE_FLAG_FAINT) /* 40% of the way to the background */
      out->fg = RGB((GetRValue(out->fg) * 60 + GetRValue(out->bg) * 40) / 100,
                    (GetGValue(out->fg) * 60 + GetGValue(out->bg) * 40) / 100,
                    (GetBValue(out->fg) * 60 + GetBValue(out->bg) * 40) / 100);
    out->flags = (uint8_t)((bold && app.set.bold_style != BOLD_BRIGHT ? CELL_BOLD : 0) |
                           (st.flags & GHOSTTY_STYLE_FLAG_ITALIC ? CELL_ITALIC : 0) |
                           (st.flags & GHOSTTY_STYLE_FLAG_STRIKETHROUGH ? CELL_STRIKE : 0));
    invisible = (st.flags & GHOSTTY_STYLE_FLAG_INVISIBLE) != 0;
    out->underline = (uint8_t)GHOSTTY_STYLE_UNDERLINE(st);
  }

  if (!text || invisible || !out->width || cp <= 0x20 || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) return;
  out->cp = cp;
  out->ncp = 1;
  if (tag == GHOSTTY_CELL_CONTENT_CODEPOINT_GRAPHEME) {
    uint32_t cps[16];
    GhosttyCodepointBuffer buf = { cps, 16, 0 };
    GhosttyResult r = ghostty_render_state_row_cells_get(p->cells, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_GRAPHEMES_BUF, &buf);
    int n = buf.len < 16 ? (int)buf.len : 16;
    if ((r == GHOSTTY_SUCCESS || r == GHOSTTY_OUT_OF_SPACE) && n > 1 && ngraphemes + n <= GRAPHEME_POOL) {
      memcpy(graphemes + ngraphemes, cps, (size_t)n * sizeof *cps);
      out->cp = (uint32_t)ngraphemes;
      out->ncp = (uint8_t)n;
      ngraphemes += n;
    }
  }
}

/* The pane's rows, from its render state. That is the UI thread's own, so this
 * needs no lock. */
static void read_grid(Pane *p, PaneView *v, FrameCell *into, FrameRow *row) {
  GhosttyRenderStateColors colors = GHOSTTY_INIT_SIZED(GhosttyRenderStateColors);
  if (ghostty_render_state_get(p->rs, GHOSTTY_RENDER_STATE_DATA_COLORS, &colors) != GHOSTTY_SUCCESS) return;
  v->bg = from_rgb(colors.background);
  v->fg = from_rgb(colors.foreground);
  v->cursor_color = colors.cursor_has_value ? from_rgb(colors.cursor) : v->fg;

  GhosttyRenderStateCursor cur = GHOSTTY_INIT_SIZED(GhosttyRenderStateCursor);
  if (ghostty_render_state_get(p->rs, GHOSTTY_RENDER_STATE_DATA_CURSOR, &cur) == GHOSTTY_SUCCESS) {
    v->cursor_shown = cur.visible && cur.viewport_has_value && !p->exited && copy_pane() != p->id;
    v->cursor_blinks = cur.blinking;
    v->cursor = cur.visual_style == GHOSTTY_CURSOR_STYLE_BAR ? CURSOR_BAR
              : cur.visual_style == GHOSTTY_CURSOR_STYLE_UNDERLINE ? CURSOR_UNDERLINE
              : cur.visual_style == GHOSTTY_CURSOR_STYLE_BLOCK_HOLLOW ? CURSOR_HOLLOW : CURSOR_BLOCK;
    v->cursor_x = cur.viewport_x - (cur.wide_tail && cur.viewport_x ? 1 : 0);
    v->cursor_y = cur.viewport_y;
  }
  if (ghostty_render_state_get(p->rs, GHOSTTY_RENDER_STATE_DATA_ROW_ITERATOR, &p->rows_it) != GHOSTTY_SUCCESS) return;

  v->cells = into;
  v->row = row;
  int n = 0;
  for (; n < v->rows && n < TERM_MAX_ROWS && ghostty_render_state_row_iterator_next(p->rows_it); n++) {
    row[n] = (FrameRow){ .n = 0, .sel0 = -1, .sel1 = -1 };
    if (ghostty_render_state_row_get(p->rows_it, GHOSTTY_RENDER_STATE_ROW_DATA_CELLS, &p->cells) != GHOSTTY_SUCCESS)
      continue;
    GhosttyRenderStateRowSelection sel = GHOSTTY_INIT_SIZED(GhosttyRenderStateRowSelection);
    if (ghostty_render_state_row_get(p->rows_it, GHOSTTY_RENDER_STATE_ROW_DATA_SELECTION, &sel) == GHOSTTY_SUCCESS) {
      row[n].sel0 = sel.start_x;
      row[n].sel1 = sel.end_x;
    }
    FrameCell *out = into + (size_t)n * (size_t)v->stride;
    int col = 0;
    for (; col < v->stride && ghostty_render_state_row_cells_next(p->cells); col++) read_cell(p, &out[col], &colors);
    row[n].n = col;
  }
  v->nrows = n;
  GhosttyRenderStateDirty clean = GHOSTTY_RENDER_STATE_DIRTY_FALSE;
  ghostty_render_state_set(p->rs, GHOSTTY_RENDER_STATE_OPT_DIRTY, &clean);
}

/* ------------------------------------------------------------------ panes */
/* What a visible pane shows, apart from its cells. Pane lock held. */
static void read_visible(Pane *p, PaneView *v, Span *into) {
  /* Keep the previous picture while a program is mid-update (mode 2026),
   * but never for long: a crashed program must not freeze the screen. */
  bool held = p->render_held && GetTickCount64() - p->held_since < 200;
  copy_follow(p); /* may move the view and the selection: before they are read */
  int n = copy_spans(p, into, 1);
  n += find_spans(p, into + n, 500);
  n += mouse_link_spans(p, into + n, PANE_SPANS - n);
  v->spans = into;
  v->nspans = n;
  v->drawn = held || ghostty_render_state_update(p->rs, p->term) == GHOSTTY_SUCCESS;
  GhosttyTerminalScrollbar sb = { 0 };
  if (ghostty_terminal_get(p->term, GHOSTTY_TERMINAL_DATA_SCROLLBAR, &sb) == GHOSTTY_SUCCESS) {
    v->scroll_total = sb.total;
    v->scroll_offset = sb.offset;
    v->scroll_len = sb.len;
  }
}

static void start_view(const Pane *p, PaneView *v, bool focused) {
  const Theme *th = theme_get(app.set.theme);
  memset(v, 0, sizeof *v);
  v->box = p->box;
  v->grid = p->grid;
  v->cols = p->cols;
  v->rows = p->rows;
  v->stride = p->cols < MAX_DRAW_COLS ? p->cols : MAX_DRAW_COLS;
  v->focused = focused;
  v->exited = p->exited;
  v->lost = p->lost;
  v->exit_code = p->exit_code;
  v->bell = GetTickCount64() < p->bell_until;
  v->bg = cref(th->bg);
  v->fg = cref(th->fg);
  v->graphemes = graphemes;
  v->status = FRAME_NO_STATUS;
  if (find_shown() && find_pane() == p->id) v->corner = CORNER_FIND;
  else if (copy_pane() == p->id) v->corner = copy_selecting() ? CORNER_SELECTING : CORNER_COPY;
}

static bool visible(const Tab *t, int id) { return t == cur_tab() && (!t->zoomed || id == t->focus); }

/* Room for the cells of every visible pane, so that none of them moves while
 * the frame is collected. */
static bool make_room(void) {
  size_t need = 0;
  if (app.ntabs) {
    const Tab *t = cur_tab();
    int ids[LAYOUT_MAX_PANES];
    int n = layout_panes(&t->layout, ids, LAYOUT_MAX_PANES);
    for (int i = 0; i < n; i++) {
      const Pane *p = visible(t, ids[i]) ? pane_by_id(ids[i]) : NULL;
      if (p) need += (size_t)(p->cols < MAX_DRAW_COLS ? p->cols : MAX_DRAW_COLS) * (size_t)p->rows;
    }
  }
  if (need <= ncells) return true;
  FrameCell *bigger = realloc(cells, need * sizeof *bigger);
  if (!bigger) return false;
  cells = bigger;
  ncells = need;
  return true;
}

/* ------------------------------------------------------------------ collect */
static void collect(FrameInput *in, int width, int height) {
  *in = (FrameInput){ .set = &app.set, .width = width, .height = height, .dpi = (int)app.dpi,
                      .cell_w = app.cell_w, .cell_h = app.cell_h, .hover_x = app.hover.x, .hover_y = app.hover.y,
                      .window_focused = app.focused, .cursor_on = app.cursor_on, .scripted = app.scripted,
                      .ntabs = app.ntabs, .cur = app.cur, .tabs = tabs, .panes = views,
                      .leader = app.keys.leader_pending || app.keys.window_pending };
  if (app.toast[0] && GetTickCount64() < app.toast_until) in->toast = app.toast;
  if (app.palette.open && app.palette.tasks) {
    tasks_view(&board_shown, width, height);
    in->board = &board_shown;
  } else if (app.palette.open) {
    palette_view(&palette_shown, width, height);
    in->palette = &palette_shown;
  }
  if (app.ntabs) {
    in->layout = &cur_tab()->layout;
    in->zoomed = cur_tab()->zoomed;
  }

  bool room = make_room();
  size_t used = 0;
  ngraphemes = 0;
  Pane *focus = focused_pane();
  for (int t = 0; t < app.ntabs; t++) {
    const Tab *tab = &app.tab[t];
    tabs[t].status = FRAME_NO_STATUS;
    tabs[t].named = tab->name[0] != 0;
    wcsncpy_s(tabs[t].title, PANE_TITLE_MAX, tab->name, _TRUNCATE);
    int ids[LAYOUT_MAX_PANES];
    int n = layout_panes(&tab->layout, ids, LAYOUT_MAX_PANES);
    for (int i = 0; i < n; i++) {
      Pane *p = pane_by_id(ids[i]);
      if (!p) continue;
      PaneView *v = NULL;
      if (visible(tab, ids[i])) {
        v = &views[in->npanes];
        start_view(p, v, ids[i] == tab->focus);
        InterlockedExchange(&p->output_posted, 0); /* from here on, new output asks for another frame */
      }
      Summary own = FRAME_NO_STATUS;
      pane_lock(p);
      frame_summary_add(&own, &p->meta);
      frame_summary_add(&tabs[t].status, &p->meta);
      if (ids[i] == tab->focus && !tabs[t].named) wcsncpy_s(tabs[t].title, PANE_TITLE_MAX, p->meta.title, _TRUNCATE);
      if (v) read_visible(p, v, spans + (size_t)in->npanes * PANE_SPANS);
      pane_unlock(p);

      if (p != focus && (own.state == ST_BLOCKED || own.unseen)) in->waiting++;
      if (!v) continue;
      v->status = own;
      if (v->corner == CORNER_FIND) find_describe(v->needle, 128, v->count, 48);
      if (v->drawn && room) {
        read_grid(p, v, cells + used, rows + (size_t)in->npanes * TERM_MAX_ROWS);
        used += (size_t)v->stride * (size_t)v->rows;
      }
      if (p == focus) in->focus = v;
      in->npanes++;
    }
  }
}

/* ------------------------------------------------------------------ what can be clicked */
static bool box_has(Box r, int x, int y) { return x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h; }

int render_tab_at(int x, int y) {
  for (int i = 0; i < hits.ntabs; i++)
    if (box_has(hits.tab[i], x, y)) return i;
  return -1;
}

int render_tab_close_at(int x, int y) {
  for (int i = 0; i + 1 < hits.ntabs && i < MAX_TABS; i++)
    if (box_has(hits.close[i], x, y)) return i;
  return -1;
}

bool render_settings_hint_at(int x, int y) { return box_has(hits.settings, x, y); }

int render_hover_at(int x, int y) {
  if (app.set.ui_style != STYLE_SOFT) return -1;
  if (render_settings_hint_at(x, y)) return -2;
  int tab = render_tab_at(x, y);
  return tab < 0 ? -1 : tab * 2 + (render_tab_close_at(x, y) == tab);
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

bool render_frame(bool present, const wchar_t *capture) {
  RECT r;
  GetClientRect(app.hwnd, &r);
  app.dirty = false;
  if (r.right <= 0 || r.bottom <= 0) return true;
  bool had_device = gpu_waitable() != NULL;
  if (!gpu_ready()) return false;
  if (!had_device) glyph_reset(); /* a new device has an empty atlas */

  double start = now_ms();
  static FrameInput in;
  collect(&in, r.right, r.bottom);
  const Painter paint = { gpu_quad, gpu_round, glyph_cell, glyph_ui, glyph_dot,
                          glyph_underline_y(), glyph_ui_height() };
  if (!gpu_begin(r.right, r.bottom)) return false;
  frame_build(&in, &paint, &hits);
  /* Atlas full: empty it and draw this frame again, in case old glyphs filled
   * it. If this one screen does not fit, grow, or every frame would start over.
   * (At the largest size the glyphs that do not fit stay blank.) */
  for (bool emptied = false; glyph_overflowed(); emptied = true) {
    if (emptied && !gpu_atlas_grow()) break;
    glyph_reset();
    rebuilds++;
    if (!gpu_begin(r.right, r.bottom)) return false;
    frame_build(&in, &paint, &hits);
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
