/* berth.h - types shared by the Windows parts of the prototype.
 *
 * Two processes. The window (this) draws; the session host (host.c) owns the
 * programs, so closing the window leaves them running.
 * In the window, one thread reads the link to the host and feeds each pane's
 * terminal; another writes it. Everything else happens on the UI thread. Rule:
 * never call a UI function while holding a pane lock; record what happened and
 * PostMessage instead. */
#ifndef BERTH_H
#define BERTH_H

#include "win.h"
#include <ghostty/vt.h>
#include <stdbool.h>
#include <stdint.h>

#include "layout.h"
#include "mirror.h"
#include "settings.h"
#include "status.h"
#include "theme.h"
#include "wire.h"
#include "workspace.h"

#define WM_APP_OUTPUT (WM_APP + 1) /* wParam = pane id: repaint */
#define WM_APP_META   (WM_APP + 2) /* wParam = pane id: title, status, bell, clipboard */
#define WM_APP_EXIT   (WM_APP + 3) /* wParam = pane id: the process ended */
#define WM_APP_FAILED (WM_APP + 4) /* wParam = pane id: the command did not start */
#define WM_APP_LOST   (WM_APP + 5) /* the session host went away */
#define WM_APP_SIZED  (WM_APP + 6) /* wParam = pane id: a resize was answered */

#define MAX_PANES 64

/* ------------------------------------------------------------------ pane */
typedef struct Pane {
  int id;

  SRWLOCK lock; /* guards term and everything marked [lock] */
  DWORD owner;  /* thread holding it, 0 when free: for assertions */
  volatile LONG ui_waiting;
  GhosttyTerminal term;                 /* [lock] */
  GhosttyRenderState rs;                /* UI thread */
  GhosttyRenderStateRowIterator rows_it;
  GhosttyRenderStateRowCells cells;
  GhosttyTrackedGridRef anchor;         /* selection start, UI thread under lock */

  volatile LONG output_posted, meta_posted;
  volatile LONG output_seq; /* counts chunks of output */

  /* written by callbacks, read by the UI thread: [lock] */
  wchar_t title[256];
  StatusSet status;
  bool bell;
  wchar_t *pending_clip;
  bool flash_wanted;
  int progress_9_4;   /* OSC 9;4 progress, -1 none, 101 indeterminate */
  bool render_held;   /* synchronized output (mode 2026) */
  ULONGLONG held_since;

  /* UI thread only */
  int cols, rows, cell_w, cell_h; /* wanted; the terminal follows (mirror.h) */
  MirrorAsk size;     /* getting the host to agree */
  Box box;            /* whole pane area in client pixels */
  Box grid;           /* the character grid inside it */
  bool exited;
  bool lost;          /* no connection to the host: state unknown */
  DWORD exit_code;
  ULONGLONG bell_until;
} Pane;

bool pane_create(Pane **out, HWND hwnd, const wchar_t *cmdline, const char *folder, int cols, int rows,
                 int cell_w, int cell_h, const Settings *s);
void pane_destroy(Pane *p);     /* forget it here; the program runs on */
void pane_destroy_all(void);
void pane_kill(Pane *p);        /* end the program, then forget it */
Pane *pane_by_id(int id);
int pane_ids(int *out, int cap); /* oldest first */
/* a pane the host already has, then its terminal */
void pane_adopt(HWND hwnd, int id, int cols, int rows, const Settings *s,
                const PaneState *state, bool exited, DWORD exit_code);
void pane_restore(Pane *p, const uint8_t *snapshot, size_t len, const Settings *s);
/* from the link's reader thread */
void pane_apply(const WireMsg *m); /* output for one pane */
void pane_size_answered(int id);   /* WM_APP_SIZED: ask for the next, if any */
void pane_report_exit(int id, DWORD code);
void pane_write(Pane *p, const void *data, size_t len); /* never blocks */
void pane_resize(Pane *p, int cols, int rows, int cell_w, int cell_h);
void pane_apply_settings(Pane *p, const Settings *s, bool cursor_too); /* colors, cursor */
void pane_lock(Pane *p);
void pane_unlock(Pane *p);
void pane_assert_locked(const Pane *p); /* by this thread */

/* ------------------------------------------------------------------ app */
typedef struct {
  bool open;
  wchar_t query[64];
  int qlen;
  int sel, top;
} Palette;

typedef struct {
  HWND hwnd;
  Settings set;
  Tab tab[MAX_TABS];
  int ntabs, cur;
  UINT dpi;

  /* fonts and metrics (render.c) */
  int cell_w, cell_h;

  Palette palette;
  bool leader_pending;
  bool cursor_on;     /* blink phase */
  ULONGLONG blink_since; /* when that phase began: typing restarts it */
  bool focused;
  bool fullscreen;
  WINDOWPLACEMENT restore;
  wchar_t toast[200];
  ULONGLONG toast_until;
  int last_setting;   /* for "flip last change" */
  int last_value;
  bool scripted;      /* automation: no dialogs, no real window */
  bool dirty;         /* the picture is out of date */
  bool modal;         /* Windows runs its own loop (resizing, a menu) */
  POINT hover;        /* the mouse in client pixels, (-1, -1) when away */
} App;

extern App app;

static inline Tab *cur_tab(void) { return &app.tab[app.cur]; }
Pane *focused_pane(void);
void app_toast(const wchar_t *fmt, ...);
/* MessageBoxW that keeps the window painting. Anything held across it, panes
 * included, may be gone when it returns. */
int app_ask(const wchar_t *text, UINT flags);
void app_redraw(void);
bool app_step(DWORD timeout, int *exit_code); /* one turn of the main loop */
void app_relayout(void);          /* recompute pane boxes and resize ptys */
void app_close_tab(int tab);      /* ends every program in it */
void app_settings_changed(void);  /* re-apply everything */
void app_change_setting(int i, int dir);
Box app_pane_area(void);
Box app_tabbar_box(void);         /* w == 0 when hidden */
Box app_statusbar_box(void);
Box app_card_box(void);           /* the outline around the terminal, w == 0 without */
int app_scale(int px);            /* DPI scaling */

/* ------------------------------------------------------------------ actions */
typedef enum {
  ACT_NONE,
  ACT_PALETTE, ACT_NEW_TAB, ACT_CLOSE_PANE, ACT_SPLIT_RIGHT, ACT_SPLIT_DOWN,
  ACT_FOCUS_LEFT, ACT_FOCUS_RIGHT, ACT_FOCUS_UP, ACT_FOCUS_DOWN,
  ACT_RESIZE_LEFT, ACT_RESIZE_RIGHT, ACT_RESIZE_UP, ACT_RESIZE_DOWN,
  ACT_NEXT_TAB, ACT_PREV_TAB,
  ACT_TAB_1, ACT_TAB_9 = ACT_TAB_1 + 8,
  ACT_COPY, ACT_PASTE, ACT_ZOOM, ACT_FULLSCREEN,
  ACT_FONT_BIGGER, ACT_FONT_SMALLER, ACT_FONT_RESET,
  ACT_ATTENTION, ACT_FLIP_LAST, ACT_SAVE, ACT_RELOAD, ACT_RESET_SETTINGS,
  ACT_SCROLL_PAGE_UP, ACT_SCROLL_PAGE_DOWN, ACT_SCROLL_TOP, ACT_SCROLL_BOTTOM,
  ACT_DEMO_AGENT, ACT_DEMO_TEXT, ACT_OPEN_CONFIG, ACT_FIND, ACT_COPY_MODE,
  ACT_PRESET_1, ACT_PRESET_LAST = ACT_PRESET_1 + 7,
  ACT_COUNT
} Action;

void action_run(Action a);

/* ------------------------------------------------------------------ input.c */
typedef struct {
  UINT vk;
  GhosttyMods mods;
  wchar_t text[8];  /* what the keyboard layout produced, may be empty */
  int ntext;
  bool repeat, release;
} KeyPress;

bool input_init(void);
void input_key(const KeyPress *k);            /* bindings, then the pty */
void input_text(const wchar_t *s, int n);     /* IME and injected characters */
bool input_message(HWND h, UINT m, WPARAM wp, LPARAM lp); /* keyboard messages */
void input_paste(Pane *p);
bool input_copy(Pane *p);                     /* false: nothing reached the clipboard */
const wchar_t *input_last_copy(void);         /* scripted runs leave the clipboard alone */
int input_clipboard(wchar_t *out, int cap);   /* characters copied */
GhosttyMods input_mods(void);
void input_focus_sync(void);                  /* mode 1004 reports, once per loop turn */

/* ------------------------------------------------------------------ mouse.c */
bool mouse_init(void);
bool mouse_message(HWND h, UINT m, WPARAM wp, LPARAM lp);
void mouse_tick(void);                        /* focus-follows-mouse, autoscroll */
bool mouse_over_link(int x, int y);           /* a web address Ctrl+click would open */
const wchar_t *mouse_last_url(void);          /* scripted runs open nothing */

/* ------------------------------------------------------------------ highlights */
typedef enum { SPAN_MATCH, SPAN_CURRENT, SPAN_LINK, SPAN_CURSOR } SpanKind;
typedef struct { int row, x0, x1; SpanKind kind; } Span; /* viewport cells, inclusive */
/* each of these: caller holds the pane lock */
int find_spans(Pane *p, Span *out, int cap);
int copy_spans(Pane *p, Span *out, int cap);
int mouse_link_spans(Pane *p, Span *out, int cap);

/* ------------------------------------------------------------------ find.c */
void find_open(Pane *p, bool from_copy);
void find_close(void);
void find_forget(Pane *p);   /* the pane is going away */
bool find_shown(void);       /* the bar has the keyboard */
int find_pane(void);         /* 0: no search */
bool find_key(const KeyPress *k);
bool find_step(bool older);
bool find_current(GhosttyGridRef *out); /* caller holds the pane lock */
bool find_pump(void);        /* a few ms of searching; true while there is more */
void find_describe(wchar_t *needle, int needle_cap, wchar_t *count, int count_cap);

/* ------------------------------------------------------------------ copymode.c */
void copy_start(Pane *p);
void copy_end(bool to_bottom);
void copy_forget(Pane *p);
int copy_pane(void);         /* 0: off */
bool copy_selecting(void);
bool copy_valid(void);
bool copy_key(const KeyPress *k);
void copy_to_match(void);

/* Ends search and copy mode when their pane no longer has the keyboard. */
void modes_check(void);

/* ------------------------------------------------------------------ glyph.c */
void render_init_fonts(void);                 /* enumerate installed fonts */
void render_update_fonts(void);               /* after font settings change */

/* ------------------------------------------------------------------ render.c */
typedef enum { ALIGN_LEFT, ALIGN_CENTER, ALIGN_RIGHT } Align;
typedef struct { unsigned frames; float p50, p99, max; } RenderStats; /* ms */

/* Builds and draws the whole window. capture: also save it as a BMP. */
bool render_frame(bool present, const wchar_t *capture);
RenderStats render_stats(bool reset);
unsigned render_rebuilds(void);               /* the glyph atlas ran out */
int render_tab_at(int x, int y);              /* tab index, ntabs for "+", or -1 */
int render_tab_close_at(int x, int y);        /* tab whose close button this is, or -1 */
bool render_settings_hint_at(int x, int y);   /* the status bar's "settings" */
int render_hover_at(int x, int y);            /* changes when the highlight should */
void draw_fill(int x, int y, int w, int h, COLORREF c);
void draw_round(Box b, int radius, COLORREF c);
void draw_panel(Box b, int radius, COLORREF fill, COLORREF edge);
void draw_shadow(Box b, int radius, int blur, COLORREF bg); /* under a raised panel */
int draw_keycap(int right, int mid_y, const wchar_t *keys, COLORREF base, COLORREF fg); /* width */
void draw_label(Box r, const wchar_t *s, bool bold, COLORREF c, Align align);

/* ------------------------------------------------------------------ palette.c */
void palette_open(void);
void palette_close(void);
bool palette_key(const KeyPress *k);
bool palette_click(int x, int y, bool right);
void palette_wheel(int dir);
void palette_paint(int w, int h, int row_h);
const wchar_t *palette_hint(Action a);        /* current shortcut text */

#endif
