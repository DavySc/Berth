/* test_frame.c - what a window looks like, asked without a window: frame_build
 * with a painter that writes down what it was told to draw. */
#include "../src/frame.h"
#include "../src/theme.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int checks, failures;
#define CHECK(x) do { checks++; if (!(x)) { failures++; printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #x); } } while (0)

/* ------------------------------------------------------------------ the painter */
typedef struct { int x, y, w, h, u; uint32_t color; bool round; } Rect;
#define MAX_RECTS 8192
static Rect rects[MAX_RECTS];
static int nrects;

static void quad(int x, int y, int w, int h, int u, int v, uint32_t color) {
  (void)v;
  if (nrects < MAX_RECTS) rects[nrects++] = (Rect){ x, y, w, h, u, color, false };
}
static void rounded(int x, int y, int w, int h, int radius, int blur, uint32_t color, int alpha) {
  (void)radius; (void)blur; (void)alpha;
  if (nrects < MAX_RECTS) rects[nrects++] = (Rect){ x, y, w, h, FRAME_SOLID, color, true };
}
/* A glyph remembers its character in u, so what was written can be read back. */
static const Glyph *glyph(uint32_t cp) {
  static Glyph table[1024];
  Glyph *g = &table[cp % 1024];
  *g = (Glyph){ .u = (uint16_t)cp, .w = cp > ' ' ? 5 : 0, .h = 10, .advance = 7 };
  return g;
}
static const Glyph *cell_glyph(const uint32_t *cps, int n, int style, int cells) {
  (void)n; (void)style; (void)cells;
  return glyph(cps[0]);
}
static const Glyph *ui_glyph(uint32_t cp, bool bold) { (void)bold; return glyph(cp); }
static const Glyph *dot_glyph(int d) { (void)d; return glyph(0x25CF); }

static const Painter painter = { quad, rounded, cell_glyph, ui_glyph, dot_glyph, 14, 16 };

/* Is `text` drawn somewhere, in order? Spaces are not drawn, so they are skipped. */
static bool wrote(const char *text) {
  for (int start = 0; start < nrects; start++) {
    const char *t = text;
    for (int i = start; *t; i++) {
      while (*t == ' ') t++;
      if (!*t) break;
      while (i < nrects && rects[i].u == FRAME_SOLID) i++;
      if (i >= nrects || rects[i].u != (unsigned char)*t) break;
      t++;
    }
    if (!*t) return true;
  }
  return false;
}

static const Rect *solid(uint32_t color, int x, int y, int w, int h) {
  for (int i = 0; i < nrects; i++) {
    const Rect *r = &rects[i];
    if (r->u == FRAME_SOLID && !r->round && r->color == color && r->x == x && r->y == y && r->w == w && r->h == h)
      return r;
  }
  return NULL;
}

static uint32_t cref(uint32_t c) { return ((c >> 16) & 255) | (c & 0xFF00) | (c & 255) << 16; }

/* ------------------------------------------------------------------ dividers */
static bool inside(Box b, int x, int y) { return x >= b.x && x < b.x + b.w && y >= b.y && y < b.y + b.h; }

/* A divider's end must be at an edge it may run to, or against another divider:
 * the pixel just past it belongs to one. */
static bool end_meets(const Box *d, int n, int self, int x, int y, bool at_edge) {
  if (at_edge) return true;
  for (int i = 0; i < n; i++)
    if (i != self && inside(d[i], x, y)) return true;
  return false;
}

static void test_dividers(void) {
  for (int tabs = TABS_TOP; tabs <= TABS_LEFT; tabs++)
    for (int line = LINE_OFF; line <= LINE_CARD; line++)
      for (int status = 0; status <= 1; status++)
        for (int kind = DIVIDER_LINE; kind <= DIVIDER_GAP; kind++)
          for (int dpi = 96; dpi <= 168; dpi += 24) {
            Settings s;
            settings_defaults(&s);
            s.tab_bar = tabs;
            s.tab_line = line;
            s.status_bar = status;
            s.divider = kind;
            FrameBoxes f = frame_boxes(&s, 1000, 700, dpi, 2);
            Layout l;
            layout_init(&l, 1);
            layout_split(&l, 1, 2, true);
            layout_split(&l, 2, 3, false);
            layout_split(&l, 3, 4, true);
            layout_split(&l, 1, 5, false);
            layout_arrange(&l, f.area, frame_divider_gap(&s, dpi));
            Box d[LAYOUT_MAX_NODES];
            int n = frame_dividers(&s, dpi, &l, &f, d);
            CHECK(n == 4);

            int t = frame_scale(1, dpi) > 0 ? frame_scale(1, dpi) : 1;
            int left = f.card.w ? f.card.x + t : f.area.x, top = f.card.w ? f.card.y + t : f.area.y;
            int right = f.card.w ? f.card.x + f.card.w - t : f.area.x + f.area.w;
            int bottom = f.card.w ? f.card.y + f.card.h - t
                       : status && !(f.tabbar.w && tabs == TABS_BOTTOM) ? f.statusbar.y + f.statusbar.h
                                                                        : f.area.y + f.area.h;
            for (int i = 0; i < n; i++) {
              Box b = d[i];
              CHECK(b.w > 0 && b.h > 0);
              if (b.h > b.w) { /* upright */
                CHECK(end_meets(d, n, i, b.x, b.y - 1, b.y == top));
                CHECK(end_meets(d, n, i, b.x, b.y + b.h, b.y + b.h == bottom));
              } else {
                CHECK(end_meets(d, n, i, b.x - 1, b.y, b.x == left));
                CHECK(end_meets(d, n, i, b.x + b.w, b.y, b.x + b.w == right));
              }
            }
          }
}

/* ------------------------------------------------------------------ a window */
enum { COLS = 20, ROWS = 4, CW = 8, CH = 16 };

typedef struct {
  Settings set;
  FrameCell cells[ROWS * COLS];
  FrameRow row[ROWS];
  Span spans[4];
  PaneView pane;
  TabView tabs[3];
  Layout layout;
  FrameInput in;
} Window;

/* One tab, one pane of "abcdefghij" rows, theme colors. */
static void window(Window *w) {
  memset(w, 0, sizeof *w);
  settings_defaults(&w->set);
  const Theme *th = theme_get(w->set.theme);
  uint32_t bg = cref(th->bg), fg = cref(th->fg);
  for (int y = 0; y < ROWS; y++) {
    w->row[y] = (FrameRow){ .n = COLS, .sel0 = -1, .sel1 = -1 };
    for (int x = 0; x < COLS; x++)
      w->cells[y * COLS + x] = (FrameCell){ .cp = x < 10 ? (uint32_t)('a' + x) : ' ', .ncp = x < 10, .width = 1,
                                            .fg = fg, .bg = bg };
  }
  FrameBoxes f = frame_boxes(&w->set, 800, 400, 96, 1);
  w->pane = (PaneView){ .box = f.area, .grid = { f.area.x + 8, f.area.y + 8, COLS * CW, ROWS * CH }, .cols = COLS,
                        .rows = ROWS, .focused = true, .drawn = true, .row = w->row, .cells = w->cells,
                        .nrows = ROWS, .stride = COLS, .bg = bg, .fg = fg, .cursor_color = fg,
                        .spans = w->spans, .status = FRAME_NO_STATUS };
  layout_init(&w->layout, 1);
  layout_arrange(&w->layout, f.area, 1);
  wcscpy_s(w->tabs[0].title, PANE_TITLE_MAX, L"C:\\tools\\shell.EXE");
  w->tabs[0].status = FRAME_NO_STATUS;
  w->in = (FrameInput){ .set = &w->set, .width = 800, .height = 400, .dpi = 96, .cell_w = CW, .cell_h = CH,
                        .hover_x = -1, .hover_y = -1, .window_focused = true, .cursor_on = true, .ntabs = 1,
                        .tabs = w->tabs, .layout = &w->layout, .panes = &w->pane, .npanes = 1, .focus = &w->pane };
}

static void draw(Window *w, FrameHits *hits) {
  nrects = 0;
  frame_build(&w->in, &painter, hits);
}

static void test_grid(void) {
  static Window w;
  FrameHits hits;
  window(&w);
  const Theme *th = theme_get(w.set.theme);
  int x = w.pane.grid.x, y = w.pane.grid.y;

  /* a selection is one rectangle, however many cells */
  w.row[1].sel0 = 2;
  w.row[1].sel1 = 6;
  draw(&w, &hits);
  CHECK(solid(cref(th->selection), x + 2 * CW, y + CH, 5 * CW, CH));
  CHECK(wrote("abcdefghij"));

  /* the copy cursor goes over a match listed after it */
  window(&w);
  w.spans[0] = (Span){ 0, 3, 3, SPAN_CURSOR };
  w.spans[1] = (Span){ 0, 2, 4, SPAN_CURRENT };
  w.pane.nspans = 2;
  draw(&w, &hits);
  CHECK(solid(cref(th->accent), x + 3 * CW, y, CW, CH));
  CHECK(solid(cref(th->ansi[3]), x + 2 * CW, y, CW, CH));
  CHECK(solid(cref(th->ansi[3]), x + 4 * CW, y, CW, CH));

  /* the cursor: a block in front, hollow without the keyboard, gone mid-blink */
  window(&w);
  w.pane.cursor_shown = w.pane.cursor_blinks = true;
  w.pane.cursor_x = 12;
  w.pane.cursor_y = 2;
  draw(&w, &hits);
  CHECK(solid(w.pane.cursor_color, x + 12 * CW, y + 2 * CH, CW, CH));
  w.in.window_focused = false;
  draw(&w, &hits);
  CHECK(!solid(w.pane.cursor_color, x + 12 * CW, y + 2 * CH, CW, CH));
  CHECK(solid(w.pane.cursor_color, x + 12 * CW, y + 2 * CH, CW, 1)); /* its top edge */
  w.in.window_focused = true;
  w.in.cursor_on = false;
  draw(&w, &hits);
  CHECK(!solid(w.pane.cursor_color, x + 12 * CW, y + 2 * CH, CW, CH));
  CHECK(!solid(w.pane.cursor_color, x + 12 * CW, y + 2 * CH, CW, 1));

  /* spans and selections that reach outside the row are cut to it */
  window(&w);
  w.spans[0] = (Span){ 0, -5, 500, SPAN_MATCH };
  w.pane.nspans = 1;
  w.row[3].sel0 = 15;
  w.row[3].sel1 = 900;
  draw(&w, &hits);
  CHECK(solid(cref(th->selection), x + 15 * CW, y + 3 * CH, 5 * CW, CH));
}

static void test_chrome(void) {
  static Window w;
  FrameHits hits;
  window(&w);
  draw(&w, &hits);
  CHECK(wrote("shell"));          /* the path and ".EXE" are dropped */
  CHECK(!wrote("tools"));
  CHECK(wrote("20\xD7" "4"));     /* the size, in the status bar */
  CHECK(!wrote("waiting"));
  CHECK(hits.ntabs == 2);         /* the tab and "+" */

  /* what the snapshot says is what is shown */
  w.in.waiting = 2;
  draw(&w, &hits);
  CHECK(wrote("2 panes waiting for you"));
  w.in.toast = L"Saved";
  draw(&w, &hits);
  CHECK(wrote("Saved"));
  CHECK(!wrote("waiting"));

  /* tabs: side by side, none overlapping, all inside the bar */
  for (int where = TABS_TOP; where <= TABS_LEFT; where++) {
    window(&w);
    w.set.tab_bar = where;
    w.set.tab_close = 1;
    w.in.ntabs = 3;
    for (int i = 1; i < 3; i++) w.tabs[i] = w.tabs[0];
    draw(&w, &hits);
    Box bar = frame_boxes(&w.set, 800, 400, 96, 3).tabbar;
    CHECK(hits.ntabs == 4);
    for (int i = 0; i < hits.ntabs; i++) {
      Box a = hits.tab[i];
      CHECK(a.x >= bar.x && a.y >= bar.y && a.x + a.w <= bar.x + bar.w && a.y + a.h <= bar.y + bar.h);
      for (int j = i + 1; j < hits.ntabs; j++) {
        Box b = hits.tab[j];
        CHECK(a.x + a.w <= b.x || b.x + b.w <= a.x || a.y + a.h <= b.y || b.y + b.h <= a.y);
      }
    }
    /* the active tab has a close button inside it */
    Box c = hits.close[0], t = hits.tab[0];
    CHECK(c.w > 0 && c.x >= t.x && c.x + c.w <= t.x + t.w && c.y >= t.y && c.y + c.h <= t.y + t.h);
  }
}

static void test_inputs_untouched(void) {
  static Window w, before;
  FrameHits first, again;
  window(&w);
  w.row[0].sel0 = 0;
  w.row[0].sel1 = 3;
  w.pane.cursor_shown = true;
  w.pane.status.state = w.tabs[0].status.state = ST_BLOCKED;
  memcpy(&before, &w, sizeof w);
  draw(&w, &first);
  CHECK(!memcmp(&before, &w, sizeof w));
  /* and the same input gives the same picture */
  static Rect copy[MAX_RECTS];
  int n = nrects;
  memcpy(copy, rects, sizeof(Rect) * (size_t)n);
  draw(&w, &again);
  CHECK(n == nrects);
  bool same = true;
  for (int i = 0; i < n && n == nrects; i++)
    same = same && copy[i].x == rects[i].x && copy[i].y == rects[i].y && copy[i].w == rects[i].w &&
           copy[i].h == rects[i].h && copy[i].u == rects[i].u && copy[i].color == rects[i].color;
  CHECK(same);
  CHECK(!memcmp(&first, &again, sizeof first));
}

static void test_palette_layout(void) {
  Settings s;
  settings_defaults(&s);
  for (int h = 100; h <= 1400; h += 37) {
    PaletteLayout at = frame_palette_layout(&s, 900, h, 96, 60);
    CHECK(at.visible >= 1 && at.visible <= 60);
    CHECK(at.list.h == at.visible * at.row_h);
    CHECK(at.height == at.header + at.list.h + at.footer);
    if (h >= 200) CHECK(at.y + at.height <= h);
  }
}

/* the task board over the panes */
static void test_board(void) {
  static Window w;
  FrameHits hits;
  window(&w);
  BoardTask t[3] = { 0 };
  t[0] = (BoardTask){ .id = 1, .title = "Fix the exporter", .status = "ready" };
  t[1] = (BoardTask){ .id = 2, .title = "Idea for later", .status = "proposed" };
  t[2] = (BoardTask){ .id = 3, .title = "Write docs", .status = "doing", .session = "2", .claim_pane = 4, .last_seen = 1000 };
  CardState st[3] = { CS_CAN, CS_IDEA, CS_HERE };
  Columns cols;
  board_split(t, st, 3, L"", &cols);
  BoardView v = { .drag_insert = -1, .tasks = t, .state = st, .cols = &cols, .ntasks = 3, .sel_col = COL_CAN, .sel_k = 0, .filter = L"", .now = 1100,
                  .drag_col = -1, .drag_tab = -1 };
  FrameBoxes f = frame_boxes(&w.set, 800, 400, 96, 1);
  board_geom(&v.g, f.area, 96, false);
  w.in.board = &v;
  draw(&w, &hits);
  CHECK(wrote("Can start") && wrote("Doing") && wrote("Ideas") && wrote("Recently done"));
  CHECK(wrote("#1 Fix the exporter") && wrote("#2 Idea for later") && wrote("#3 Write docs"));
  CHECK(wrote("ready to start") && wrote("an idea") && wrote("pane 4"));
  CHECK(wrote("Enter jump or start"));
  CHECK(!wrote("abcdefghij")); /* the panes are under it */
  CHECK(hits.ntabs == 2); /* the tabs stay clickable: they are where a card is dropped */
  CHECK(wrote("1 can start") && !wrote("at once"));
  v.auto_n = 3;
  draw(&w, &hits);
  CHECK(wrote("auto 3 at once"));
  v.auto_n = 0;
  draw(&w, &hits);
  /* the drawer shows what the last checks said */
  v.drawer = true;
  board_geom(&v.g, f.area, 96, true);
  v.detail = L"check build failed (exit 3)\nerror C2065: x undeclared\nbuild FAILED";
  draw(&w, &hits);
  CHECK(wrote("check build failed (exit 3)") && wrote("error C2065") && wrote("build FAILED"));
  v.detail = L"check build failed (exit 3)\nline02\nline03\nline04\nline05\nline06\nline07\nline08\nline09\nline10\nline11\nline12\nline13\nline14\nline15\nline16\nTHE END";
  draw(&w, &hits);
  CHECK(wrote("check build failed") && wrote("THE END") && !wrote("line02")); /* the first line and the end */
  v.detail = L"";
  draw(&w, &hits);
  CHECK(!wrote("error C2065"));
  snprintf(t[0].result, sizeof t[0].result, "shipped it");
  draw(&w, &hits);
  CHECK(wrote("Result: shipped it"));
  t[0].result[0] = 0;
  v.drawer = false;
  v.detail = NULL;
  board_geom(&v.g, f.area, 96, false);

  /* the filter shows in the header, a note replaces the keys */
  v.filter = L"exp";
  v.filtering = true;
  v.note = L"Take #3 back from pane 4?";
  draw(&w, &hits);
  CHECK(wrote("/exp") && wrote("Take #3 back") && !wrote("Enter jump or start"));

  /* the box for a new idea or a link */
  v.note = NULL;
  v.adding = true;
  v.title = L"https://github.com/a/b/issues/1";
  v.agent[0] = 0;
  draw(&w, &hits);
  CHECK(wrote("New idea, or paste a link") && wrote("github.com/a/b/issues/1") && wrote("is imported"));
  v.adding = false;

  /* a drag: the card follows the pointer, a refusal says why */
  v.filter = L"";
  v.filtering = false;
  v.note = NULL;
  v.dragging = true;
  v.drag_task = 0;
  v.drag_x = v.g.col[COL_DOING].x + 20;
  v.drag_y = v.g.col[COL_DOING].y + 100;
  v.drag_col = COL_DOING;
  v.drag_why = L"Start it in a pane: drop it on a tab";
  draw(&w, &hits);
  CHECK(wrote("Start it in a pane"));
  v.drag_why = NULL;
  v.drag_ok = true;
  draw(&w, &hits);
  CHECK(wrote("Drop to move it"));
  v.drag_insert = 1; /* the same column: a line shows where it goes, and the footer says so */
  draw(&w, &hits);
  CHECK(wrote("Drop to put it here"));
  v.drag_insert = -1;
  v.drag_col = -1;
  v.drag_tab = 0;
  draw(&w, &hits);
  CHECK(wrote("#1 Fix the exporter"));

  /* no log yet, then the details drawer */
  Columns empty = { 0 };
  v.dragging = false;
  v.cols = &empty;
  v.ntasks = -1;
  draw(&w, &hits);
  CHECK(wrote("No log yet"));
  v.cols = &cols;
  v.ntasks = 3;
  board_geom(&v.g, f.area, 96, true);
  v.drawer = true;
  draw(&w, &hits);
  CHECK(wrote("lb show 1") && wrote("380 tokens"));

  /* the picture without the board is what it was */
  w.in.board = NULL;
  draw(&w, &hits);
  CHECK(wrote("abcdefghij") && !wrote("Can start"));
}

int main(void) {
  test_board();
  test_dividers();
  test_grid();
  test_chrome();
  test_inputs_untouched();
  test_palette_layout();
  printf("frame: %d checks, %d failures\n", checks, failures);
  return failures != 0;
}
