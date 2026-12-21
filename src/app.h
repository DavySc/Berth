/* app.h - the one window: what it holds and where its parts are (main.c).
 *
 * Thread: UI only. Another thread reaches the window through events.h.
 * Locks: none of its own. No function here may be called with a pane locked:
 *        several send window messages, which can come back for the same pane.
 * Owns: `app`, the tabs, the window itself. */
#ifndef BERTH_APP_H
#define BERTH_APP_H

#include "win.h"
#include <stdbool.h>

#include "focushist.h"
#include "keymap.h"
#include "layout.h"
#include "palette.h"
#include "pane.h"
#include "settings.h"
#include "undoclose.h"
#include "workspace.h"

typedef struct {
  HWND hwnd;
  Settings set;
  Tab tab[MAX_TABS];
  int ntabs, cur;
  UINT dpi;

  /* fonts and metrics (glyph.c) */
  int cell_w, cell_h;

  Palette palette;
  Keymap keys;
  bool cursor_on;     /* blink phase */
  ULONGLONG blink_since; /* when that phase began: typing restarts it */
  bool focused;
  bool fullscreen;
  WINDOWPLACEMENT restore;
  wchar_t toast[200];
  ULONGLONG toast_until;
  FocusHist focus_hist; /* panes you have been in; focushist_init at startup */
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
void app_rename_tab(int pane, const wchar_t *name); /* the tab holding the pane */
void app_settings_changed(void);  /* re-apply everything */
void app_change_setting(int i, int dir);
bool app_has_pane(int pane);       /* is it one of this window's? */
void app_focus_pane(int pane);    /* switch to its tab and focus it */
void app_start_task(int64_t id, const char *agent);  /* a new tab, and `lb run N --agent X` typed into it */
void app_start_task_dir(int64_t id, const char *agent, const char *dir, const char *label, bool background); /* a new tab in dir ("" or NULL: the usual folder); label: the tab name ("" or NULL: the program's title); background: it does not take the focus */
void app_start_task_in(int tab, int64_t id, const char *agent); /* the tab's focused pane, if it is idle; tab == ntabs: a new tab */
Box app_pane_area(void);
Box app_tabbar_box(void);         /* w == 0 when hidden */
Box app_statusbar_box(void);
Box app_card_box(void);           /* the outline around the terminal, w == 0 without */
int app_scale(int px);            /* DPI scaling */

#endif
