/* frame.h - what a window looks like: a snapshot goes in, rectangles come out.
 *
 * Drawing is three steps. render.c collects what is on screen into a FrameInput,
 * the only step that reads a terminal or the window's state. frame_build turns
 * that into rectangles and glyphs. gpu.c presents them. The middle step is here
 * and is pure, so a test can ask what a window would look like without one:
 * tests/test_frame.c does.
 *
 * Colors are 0x00BBGGRR, what the GPU and Windows take. Theme colors are
 * 0xRRGGBB and are turned around on the way in.
 *
 * Thread: any.  Locks: none.
 * Owns: nothing; borrows the FrameInput, and changes none of it. */
#ifndef BERTH_FRAME_H
#define BERTH_FRAME_H

#include <stdbool.h>
#include <stddef.h> /* wchar_t */
#include <stdint.h>

#include "boardcols.h"
#include "layout.h"
#include "settings.h"
#include "spans.h"
#include "status.h"
#include "workspace.h"

/* ------------------------------------------------------------------ out: the painter */
typedef struct {
  uint16_t u, v, w, h; /* place in the atlas; w == 0 means nothing to draw */
  int16_t ox, oy;      /* from the cell's (or pen's) top left corner */
  int16_t advance;     /* UI text only */
} Glyph;

#define FRAME_SOLID 0xFFFF /* as u: fill with the color instead of sampling */

/* Where the rectangles go and where glyphs come from. In the window these are
 * gpu.c and glyph.c; in a test, functions that write down what they were asked. */
typedef struct {
  void (*quad)(int x, int y, int w, int h, int u, int v, uint32_t color);
  void (*round)(int x, int y, int w, int h, int radius, int blur, uint32_t color, int alpha);
  /* a terminal cell's content. style: bit 0 bold, bit 1 italic. cells: 1 or 2 */
  const Glyph *(*cell)(const uint32_t *cps, int n, int style, int cells);
  const Glyph *(*ui)(uint32_t cp, bool bold); /* proportional chrome font */
  const Glyph *(*dot)(int diameter);
  int underline_y, ui_height;
} Painter;

/* ------------------------------------------------------------------ in: the snapshot */
/* The most important thing the panes it stands for have to say. Start it as
 * FRAME_NO_STATUS and add a pane at a time. */
typedef struct {
  StatusState state;
  StatusKind kind;
  int progress; /* 0..100, or -1 */
  bool unseen;
  char text[256];
} Summary;
#define FRAME_NO_STATUS ((Summary){ .progress = -1 })
void frame_summary_add(Summary *s, const PaneMeta *m);

enum { CELL_BOLD = 1, CELL_ITALIC = 2, CELL_STRIKE = 4 };

typedef struct {
  uint32_t cp;     /* the character; with ncp > 1, where in graphemes they start */
  uint32_t fg, bg; /* already resolved: styles, inverse, faint */
  uint8_t ncp;     /* 0: nothing to draw */
  uint8_t width;   /* cells covered, 0 for the tail of a wide character */
  uint8_t underline;
  uint8_t flags;   /* CELL_* */
} FrameCell;

typedef struct {
  int n;          /* cells read */
  int sel0, sel1; /* selected columns, inclusive; sel0 < 0: none */
} FrameRow;

typedef enum { CURSOR_BLOCK, CURSOR_BAR, CURSOR_UNDERLINE, CURSOR_HOLLOW } FrameCursor;
typedef enum { CORNER_NONE, CORNER_FIND, CORNER_COPY, CORNER_SELECTING } FrameCorner;

typedef struct {
  Box box, grid;
  int cols, rows;      /* the pane's size */
  bool focused, exited, lost, bell, drawn; /* drawn false: nothing to show of it */
  uint32_t exit_code;

  const FrameRow *row; /* nrows of them */
  const FrameCell *cells; /* nrows rows of stride cells */
  const uint32_t *graphemes;
  int nrows, stride;
  uint32_t bg, fg, cursor_color;

  bool cursor_shown;   /* by the program, in view, and copy mode not in charge */
  bool cursor_blinks;
  FrameCursor cursor;  /* the shape the program asked for */
  int cursor_x, cursor_y;

  const Span *spans;
  int nspans;
  unsigned long long scroll_total, scroll_offset, scroll_len; /* in rows */
  Summary status;

  FrameCorner corner;  /* the panel in the top right */
  wchar_t needle[128], count[48]; /* CORNER_FIND */
} PaneView;

typedef struct {
  wchar_t title[PANE_TITLE_MAX]; /* of its focused pane, as the program set it */
  Summary status;                /* of all its panes */
  bool named;                    /* title is the name you gave the tab */
} TabView;

/* Where the settings panel is, for a window this size with this many entries. */
typedef struct {
  int x, y, width, height, row_h, header, footer;
  int visible; /* rows of the list shown at once */
  Box list;
} PaletteLayout;
PaletteLayout frame_palette_layout(const Settings *s, int width, int height, int dpi, int nitems);

typedef struct { wchar_t group[16], name[96], value[128]; bool setting; } PaletteRow;

typedef struct {
  PaletteLayout at;
  const wchar_t *query; /* "" when nothing is typed */
  const PaletteRow *rows; /* the ones in view */
  int nrows, selected;    /* selected: which of those, or -1 */
  bool renaming;          /* the query is a tab's new name */
} PaletteView;

/* The task board over the panes (boardcols.h): the window decides, the frame draws. */
typedef struct {
  BoardGeom g;
  const BoardTask *tasks;
  const CardState *state; /* one per task */
  const Columns *cols;
  int ntasks;             /* -1: there is no log yet */
  int first[COL_N];       /* the card at the top of each column */
  int sel_col, sel_k;
  int auto_n;             /* agents at once the setting allows; 0: starting by themselves is off */
  bool drawer;            /* details of the selected card */
  const wchar_t *detail;  /* what its last checks said, lines split by \n, or "" */
  const wchar_t *filter;  /* "" when none; typing it is on */
  bool filtering;
  int64_t now;
  const wchar_t *note;    /* a line for the footer, or NULL: the keys */
  bool adding;            /* the box for a new idea is open */
  const wchar_t *title;   /* what is typed in it */
  wchar_t agent[24];      /* which agent a start uses */
  bool dragging;
  int drag_task, drag_x, drag_y; /* the card, and where the pointer is */
  int drag_col;           /* the column under the pointer, or -1 */
  int drag_tab;           /* the tab under the pointer, or -1 */
  BoardOp drag_op;
  const wchar_t *drag_why; /* why dropping here is refused, or NULL */
  bool drag_ok;           /* dropping here does something */
  int drag_insert;        /* dropping in its own column: the gap it goes to (0..n), or -1 */
} BoardView;

typedef struct {
  const Settings *set;
  int width, height, dpi, cell_w, cell_h;
  int hover_x, hover_y;   /* the mouse, (-1, -1) when away */
  bool window_focused, cursor_on /* blink phase */;
  bool scripted;          /* a hidden window draws the cursor as a focused one would */

  int ntabs, cur;
  const TabView *tabs;
  const Layout *layout;   /* of the current tab, arranged; NULL without tabs */
  bool zoomed;
  const PaneView *panes;  /* those of the current tab that are visible */
  int npanes;
  const PaneView *focus;  /* one of them, or NULL */

  int waiting;            /* other panes that want the user */
  bool leader;            /* the leader key was pressed */
  const wchar_t *toast;   /* NULL: none */
  const PaletteView *palette; /* NULL: closed */
  const BoardView *board;     /* NULL: closed */
} FrameInput;

/* ------------------------------------------------------------------ out: what can be clicked */
typedef struct {
  Box tab[MAX_TABS + 1]; /* the last one is "+" */
  int ntabs;             /* how many of those are there */
  Box close[MAX_TABS];   /* w == 0: that tab has no button */
  Box settings;          /* the status bar's "settings" */
} FrameHits;

/* ------------------------------------------------------------------ geometry */
typedef struct {
  Box tabbar;    /* w == 0 when hidden */
  Box statusbar;
  Box card;      /* the outline around the terminal, w == 0 without */
  Box area;      /* what the panes get */
} FrameBoxes;
FrameBoxes frame_boxes(const Settings *s, int width, int height, int dpi, int ntabs);
int frame_scale(int px, int dpi);
/* The space a divider takes between two panes. */
int frame_divider_gap(const Settings *s, int dpi);
/* The lines between the panes of an arranged layout, each run on until it meets
 * another line or the window's edge. Returns how many. */
int frame_dividers(const Settings *s, int dpi, const Layout *l, const FrameBoxes *b, Box out[LAYOUT_MAX_NODES]);

void frame_build(const FrameInput *in, const Painter *paint, FrameHits *hits);

#endif
