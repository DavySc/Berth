/* berth.h - types shared by the Windows parts of the prototype.
 *
 * Threads, per pane:
 *   reader  pty output -> ghostty_terminal_vt_write (holds pane->lock)
 *   writer  drains the input queue into the pty, so nobody ever blocks on it
 * Everything else happens on the UI thread. Rule: never call a UI function while
 * holding pane->lock; record what happened and PostMessage instead. */
#ifndef BERTH_H
#define BERTH_H

#ifndef UNICODE
#define UNICODE
#define _UNICODE
#endif
#define WIN32_LEAN_AND_MEAN
#define _WIN32_WINNT 0x0A00
#include <windows.h>
#include <ghostty/vt.h>
#include <stdbool.h>
#include <stdint.h>

#include "layout.h"
#include "settings.h"
#include "status.h"
#include "theme.h"

#define WM_APP_OUTPUT (WM_APP + 1) /* wParam = pane id: repaint */
#define WM_APP_META   (WM_APP + 2) /* wParam = pane id: title, status, bell, clipboard */
#define WM_APP_EXIT   (WM_APP + 3) /* wParam = pane id: the process ended */

#define MAX_PANES 64
#define MAX_TABS 24

/* ------------------------------------------------------------------ pane */
typedef struct Pane {
  int id;

  SRWLOCK lock; /* guards term and everything marked [lock] */
  volatile LONG ui_waiting;
  GhosttyTerminal term;                 /* [lock] */
  GhosttyRenderState rs;                /* UI thread */
  GhosttyRenderStateRowIterator rows_it;
  GhosttyRenderStateRowCells cells;
  GhosttyTrackedGridRef anchor;         /* selection start, UI thread under lock */

  /* ConPTY and process */
  HPCON pc;
  HANDLE in_w, out_r, proc, job, reader, writer, exit_wait;

  /* input queue */
  CRITICAL_SECTION qlock;
  CONDITION_VARIABLE qcv;
  uint8_t *q;
  size_t qlen, qcap;
  bool qstop;

  volatile LONG output_posted, meta_posted;
  volatile LONG output_seq; /* counts reads from the pty */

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
  int cols, rows;
  Box box;            /* whole pane area in client pixels */
  Box grid;           /* the character grid inside it */
  bool exited;
  DWORD exit_code;
  ULONGLONG bell_until;
} Pane;

bool pane_create(Pane **out, HWND hwnd, const wchar_t *cmdline, int cols, int rows,
                 int cell_w, int cell_h, const Settings *s);
void pane_destroy(Pane *p);
Pane *pane_by_id(int id);
void pane_write(Pane *p, const void *data, size_t len); /* never blocks */
void pane_resize(Pane *p, int cols, int rows, int cell_w, int cell_h);
void pane_apply_settings(Pane *p, const Settings *s);   /* colors, cursor defaults */
void pane_lock(Pane *p);
void pane_unlock(Pane *p);

/* ------------------------------------------------------------------ app */
typedef struct {
  Layout layout;
  int focus;     /* pane id */
  bool zoomed;
} Tab;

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
} App;

extern App app;

static inline Tab *cur_tab(void) { return &app.tab[app.cur]; }
Pane *focused_pane(void);
void app_toast(const wchar_t *fmt, ...);
void app_redraw(void);
bool app_step(DWORD timeout, int *exit_code); /* one turn of the main loop */
void app_relayout(void);          /* recompute pane boxes and resize ptys */
void app_settings_changed(void);  /* re-apply everything */
void app_change_setting(int i, int dir);
Box app_pane_area(void);
Box app_tabbar_box(void);         /* w == 0 when hidden */
Box app_statusbar_box(void);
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
  ACT_DEMO_AGENT, ACT_DEMO_TEXT, ACT_OPEN_CONFIG,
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
void input_copy(Pane *p);
GhosttyMods input_mods(void);

/* ------------------------------------------------------------------ mouse.c */
bool mouse_init(void);
bool mouse_message(HWND h, UINT m, WPARAM wp, LPARAM lp);
void mouse_tick(void);                        /* focus-follows-mouse, autoscroll */

/* ------------------------------------------------------------------ glyph.c */
void render_init_fonts(void);                 /* enumerate installed fonts */
void render_update_fonts(void);               /* after font settings change */

/* ------------------------------------------------------------------ render.c */
typedef enum { ALIGN_LEFT, ALIGN_CENTER, ALIGN_RIGHT } Align;
typedef struct { unsigned frames; float p50, p99, max; } RenderStats; /* ms */

/* Builds and draws the whole window. capture: also save it as a BMP. */
bool render_frame(bool present, const wchar_t *capture);
RenderStats render_stats(bool reset);
int render_tab_at(int x, int y);              /* tab index, ntabs for "+", or -1 */
void draw_fill(int x, int y, int w, int h, COLORREF c);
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
