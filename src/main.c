/* main.c - the window, tabs and splits, commands, and the settings file. */
#include "app.h"
#include "boardwin.h"
#include "client.h"
#include "events.h"
#include "modes.h"
#include "frame.h"
#include "glyph.h"
#include "gpu.h"
#include "host.h"
#include "input.h"
#include "link.h"
#include "mouse.h"
#include "render.h"
#include "script.h"
#include "text.h"
#include "theme.h"
#include <dwmapi.h>
#include <shellapi.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

App app;

static wchar_t config_path[MAX_PATH];
static wchar_t exe_dir[MAX_PATH];
static FILETIME config_time;
static bool private_session; /* an unnamed script run: leave nothing behind */
static bool end_on_exit;
static bool end_asked; /* ACT_QUIT_AND_END, for the WM_CLOSE it posts */

#define TIMER_UI 1     /* 100 ms: blink, toasts, config reload */
#define TIMER_SCRIPT 2

/* ------------------------------------------------------------------ small helpers */
int app_scale(int px) { return MulDiv(px, (int)app.dpi, 96); }

void app_redraw(void) {
  app.dirty = true;
  /* our loop is not running then, so ask Windows for a WM_PAINT instead */
  if (app.modal) InvalidateRect(app.hwnd, NULL, FALSE);
}

void app_toast(const wchar_t *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  _vsnwprintf_s(app.toast, 200, _TRUNCATE, fmt, ap);
  va_end(ap);
  app.toast_until = GetTickCount64() + 2500;
  app_redraw();
}

Pane *focused_pane(void) { return app.ntabs ? pane_by_id(cur_tab()->focus) : NULL; }

/* A dialog runs its own message loop: draw from WM_PAINT until it returns. */
int app_ask(const wchar_t *text, UINT flags) {
  bool was = app.modal;
  app.modal = true;
  int answer = MessageBoxW(app.hwnd, text, L"berth", flags);
  app.modal = was;
  app.dirty = true;
  return answer;
}

static void fail(const wchar_t *message) {
  if (app.scripted) fwprintf(stderr, L"berth: %ls\n", message);
  else app_ask(message, MB_ICONERROR);
}

/* ------------------------------------------------------------------ geometry */
static FrameBoxes boxes(void) {
  RECT r;
  GetClientRect(app.hwnd, &r);
  return frame_boxes(&app.set, r.right, r.bottom, (int)app.dpi, app.ntabs);
}

Box app_tabbar_box(void) { return boxes().tabbar; }
Box app_statusbar_box(void) { return boxes().statusbar; }
Box app_card_box(void) { return boxes().card; }
Box app_pane_area(void) { return boxes().area; }

static void place_pane(Pane *p, Box box) {
  int pad = app_scale(app.set.padding);
  int cols = (box.w - 2 * pad) / app.cell_w, rows = (box.h - 2 * pad) / app.cell_h;
  if (cols < 2) cols = 2;
  if (rows < 1) rows = 1;
  p->box = box;
  pane_resize(p, cols, rows, app.cell_w, app.cell_h);
  p->grid = (Box){ box.x + pad, box.y + pad, p->cols * app.cell_w, p->rows * app.cell_h };
}

static void set_window_title(void);

void app_relayout(void) {
  /* every way focus moves (keys, mouse, a new or closed pane) ends here */
  Pane *now = app.ntabs ? focused_pane() : NULL;
  if (now) focushist_visit(&app.focus_hist, now->id);
  if (IsIconic(app.hwnd)) return;
  Box area = app_pane_area();
  if (area.w <= 0 || area.h <= 0) return;
  for (int t = 0; t < app.ntabs; t++) {
    Tab *tab = &app.tab[t];
    layout_arrange(&tab->layout, area, frame_divider_gap(&app.set, (int)app.dpi));
    int ids[LAYOUT_MAX_PANES];
    int n = layout_panes(&tab->layout, ids, LAYOUT_MAX_PANES);
    for (int i = 0; i < n; i++) {
      Pane *p = pane_by_id(ids[i]);
      if (!p) continue;
      place_pane(p, tab->zoomed && ids[i] == tab->focus ? area : layout_box(&tab->layout, ids[i]));
    }
  }
  set_window_title(); /* another tab or pane may be in front now */
  app_redraw();
}

/* ------------------------------------------------------------------ settings */
static void apply_window_style(void) {
  const Theme *th = theme_get(app.set.theme);
  BOOL dark = TRUE;
  DWORD caption = 0xFFFFFFFF, text = 0xFFFFFFFF; /* DWMWA_COLOR_DEFAULT */
  if (app.set.titlebar == TITLE_THEME) {
    caption = RGB((th->bg >> 16) & 255, (th->bg >> 8) & 255, th->bg & 255);
    text = RGB((th->fg >> 16) & 255, (th->fg >> 8) & 255, th->fg & 255);
    dark = ((th->bg >> 16) & 255) < 128;
  } else if (app.set.titlebar == TITLE_SYSTEM) {
    DWORD light = 1, size = sizeof light;
    RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                 L"AppsUseLightTheme", RRF_RT_REG_DWORD, NULL, &light, &size);
    dark = !light;
  }
  DwmSetWindowAttribute(app.hwnd, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof dark);
  DwmSetWindowAttribute(app.hwnd, 35 /* DWMWA_CAPTION_COLOR */, &caption, sizeof caption);
  DwmSetWindowAttribute(app.hwnd, 36 /* DWMWA_TEXT_COLOR */, &text, sizeof text);

  LONG_PTR ex = GetWindowLongPtrW(app.hwnd, GWL_EXSTYLE);
  if (app.set.opacity < 100) {
    SetWindowLongPtrW(app.hwnd, GWL_EXSTYLE, ex | WS_EX_LAYERED);
    SetLayeredWindowAttributes(app.hwnd, 0, (BYTE)(app.set.opacity * 255 / 100), LWA_ALPHA);
  } else if (ex & WS_EX_LAYERED) {
    SetWindowLongPtrW(app.hwnd, GWL_EXSTYLE, ex & ~WS_EX_LAYERED);
  }
}

void app_settings_changed(void) {
  /* re-applying the cursor overrides what a program chose, so only on change */
  static int cursor_style = -1, cursor_blink = -1;
  bool cursor = cursor_style != app.set.cursor_style || cursor_blink != app.set.cursor_blink;
  cursor_style = app.set.cursor_style;
  cursor_blink = app.set.cursor_blink;
  client_config(&app.set);
  fonts_update();
  apply_window_style();
  for (int t = 0; t < app.ntabs; t++) {
    int ids[LAYOUT_MAX_PANES];
    int n = layout_panes(&app.tab[t].layout, ids, LAYOUT_MAX_PANES);
    for (int i = 0; i < n; i++) {
      Pane *p = pane_by_id(ids[i]);
      if (p) pane_apply_settings(p, &app.set, cursor);
    }
  }
  app_relayout();
  app_redraw();
}

void app_change_setting(int i, int dir) {
  int before = settings_get(&app.set, i);
  settings_step(&app.set, i, dir);
  if (settings_get(&app.set, i) == before) return;
  /* repeated steps on one setting remember where you started */
  if (app.last_setting != i) { app.last_setting = i; app.last_value = before; }
  app_settings_changed();
}

static void remember_config_time(void) {
  WIN32_FILE_ATTRIBUTE_DATA info;
  if (GetFileAttributesExW(config_path, GetFileExInfoStandard, &info)) config_time = info.ftLastWriteTime;
}

static bool load_config(bool report) {
  HANDLE f = CreateFileW(config_path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                         NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
  if (f == INVALID_HANDLE_VALUE) return false;
  static char text[16384];
  DWORD n = 0;
  BOOL ok = ReadFile(f, text, sizeof text, &n, NULL);
  CloseHandle(f);
  remember_config_time();
  if (!ok) return false;
  settings_defaults(&app.set);
  int bad = settings_parse(&app.set, text, n);
  if (n == sizeof text) app_toast(L"The settings file is too large: the end of it was ignored");
  else if (report) {
    if (bad) app_toast(L"Settings loaded; %d line%ls not understood", bad, bad == 1 ? L"" : L"s");
    else app_toast(L"Settings loaded");
  }
  return true;
}

static bool save_config(void) {
  static char text[16384];
  size_t n = settings_format(&app.set, text, sizeof text);
  if (!n) return false;
  wchar_t dir[MAX_PATH], tmp[MAX_PATH];
  wcscpy_s(dir, MAX_PATH, config_path);
  wchar_t *slash = wcsrchr(dir, L'\\');
  if (slash) { *slash = 0; CreateDirectoryW(dir, NULL); }
  _snwprintf_s(tmp, MAX_PATH, _TRUNCATE, L"%ls.tmp", config_path);
  HANDLE f = CreateFileW(tmp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
  if (f == INVALID_HANDLE_VALUE) return false;
  DWORD written = 0;
  BOOL ok = WriteFile(f, text, (DWORD)n, &written, NULL) && written == n;
  CloseHandle(f);
  if (!ok || !MoveFileExW(tmp, config_path, MOVEFILE_REPLACE_EXISTING)) return false;
  remember_config_time();
  return true;
}

static void watch_config(void) {
  WIN32_FILE_ATTRIBUTE_DATA info;
  if (!GetFileAttributesExW(config_path, GetFileExInfoStandard, &info)) return;
  if (CompareFileTime(&info.ftLastWriteTime, &config_time) == 0) return;
  if (load_config(true)) app_settings_changed();
}

/* ------------------------------------------------------------------ tabs and panes */
static void shell_command(wchar_t *out, size_t cap) {
  wchar_t found[MAX_PATH];
  switch (app.set.shell) {
    case SHELL_ZAP: {
      /* shipped next to berth.exe, else the installed copy, else PATH */
      wchar_t path[MAX_PATH];
      _snwprintf_s(path, MAX_PATH, _TRUNCATE, L"%ls\\zap.exe", exe_dir);
      if (GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES) { wcscpy_s(out, cap, path); break; }
      wchar_t base[MAX_PATH], local[MAX_PATH];
      DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", base, MAX_PATH);
      if (n && n < MAX_PATH) {
        _snwprintf_s(local, MAX_PATH, _TRUNCATE, L"%ls\\Programs\\zap\\zap.exe", base);
        if (GetFileAttributesW(local) != INVALID_FILE_ATTRIBUTES) { wcscpy_s(out, cap, local); break; }
      }
      if (SearchPathW(NULL, L"zap.exe", NULL, MAX_PATH, found, NULL)) { wcscpy_s(out, cap, found); break; }
      /* not installed: say so, and still give a shell */
      app_toast(L"zap.exe not found: using PowerShell");
      wcscpy_s(out, cap, L"powershell.exe -NoLogo");
      break;
    }
    case SHELL_CMD: wcscpy_s(out, cap, L"cmd.exe"); break;
    case SHELL_WSL: wcscpy_s(out, cap, L"wsl.exe"); break;
    case SHELL_NU:
      if (SearchPathW(NULL, L"nu.exe", NULL, MAX_PATH, found, NULL)) { wcscpy_s(out, cap, L"nu.exe"); break; }
      /* not installed: say so, and still give a shell */
      app_toast(L"nu.exe not found on PATH: using PowerShell");
      wcscpy_s(out, cap, L"powershell.exe -NoLogo");
      break;
    case SHELL_PWSH:
      if (SearchPathW(NULL, L"pwsh.exe", NULL, MAX_PATH, found, NULL)) { wcscpy_s(out, cap, L"pwsh.exe -NoLogo"); break; }
      /* PowerShell 7 not installed */
      wcscpy_s(out, cap, L"powershell.exe -NoLogo");
      break;
    default: wcscpy_s(out, cap, L"powershell.exe -NoLogo"); break;
  }
}

/* cmd and PowerShell do not say which folder they are in unless asked to, so
 * their prompt is wrapped to report it (OSC 9;9, as Windows Terminal reads). The
 * prompt you see is unchanged. WSL, nu and zap are left alone: they report their
 * folder themselves (OSC 7). That is untested here, nu is not installed on this machine. */
static void report_folder(wchar_t *cmd, size_t cap) {
  if (app.set.shell == SHELL_WSL || app.set.shell == SHELL_NU || app.set.shell == SHELL_ZAP) return;
  if (app.set.shell == SHELL_CMD) {
    wchar_t own[400];
    DWORD n = GetEnvironmentVariableW(L"PROMPT", own, 400);
    if (n >= 400 || (n && wcspbrk(own, L"&|<>^%\"\r\n"))) return; /* too unusual to rewrite */
    _snwprintf_s(cmd, cap, _TRUNCATE, L"cmd.exe /k prompt $e]9;9;$P$e\\%ls", n ? own : L"$P$G");
    return;
  }
  wcscat_s(cmd, cap,
           L" -NoExit -Command \"$global:__berthPrompt = $function:prompt; "
           L"function global:prompt { $p = & $global:__berthPrompt; "
           L"$l = $executionContext.SessionState.Path.CurrentLocation; "
           L"$e = [string][char]27; "
           L"if ($l.Provider.Name -eq 'FileSystem') { $e + ']9;9;' + $l.ProviderPath + $e + '\\' + ($p -join '') } "
           L"else { $p } }\"");
}

/* Where the focused pane's shell last said it was. */
static bool current_folder(char *out, size_t cap) {
  Pane *p = focused_pane();
  if (!p) return false;
  char host[256] = "";
  DWORD hn = sizeof host;
  if (!GetComputerNameExA(ComputerNameDnsHostname, host, &hn)) host[0] = 0;
  GhosttyString pwd = { 0 };
  pane_lock(p);
  bool ok = ghostty_terminal_get(p->term, GHOSTTY_TERMINAL_DATA_PWD, &pwd) == GHOSTTY_SUCCESS && pwd.len &&
            text_folder((const char *)pwd.ptr, pwd.len, host, out, cap);
  pane_unlock(p);
  return ok;
}

/* cmdline NULL: the shell. dir NULL: wherever the settings say. */
static Pane *new_pane(const wchar_t *cmdline, const char *dir) {
  wchar_t shell[1024];
  char folder[1024] = ""; /* where to start it; empty: the home folder */
  if (!cmdline) {
    shell_command(shell, 1024);
    cmdline = shell;
    if (app.set.new_dir == NEWDIR_CURRENT) {
      report_folder(shell, 1024);
      if (!current_folder(folder, sizeof folder)) folder[0] = 0;
    }
  }
  if (dir) strncpy_s(folder, sizeof folder, dir, _TRUNCATE);
  Box area = app_pane_area();
  int cols = area.w / app.cell_w, rows = area.h / app.cell_h;
  Pane *p = NULL;
  if (!pane_create(&p, app.hwnd, cmdline, folder, cols > 2 ? cols : 80, rows > 1 ? rows : 24,
                   app.cell_w, app.cell_h, &app.set)) {
    wchar_t msg[600];
    _snwprintf_s(msg, 600, _TRUNCATE, L"Could not start: %ls", cmdline);
    fail(msg);
    return NULL;
  }
  return p;
}

static bool new_tab(const wchar_t *cmdline, const char *dir) {
  if (app.ntabs >= MAX_TABS) { app_toast(L"Tab limit reached"); return false; }
  Pane *p = new_pane(cmdline, dir);
  if (!p) return false;
  Tab *t = &app.tab[app.ntabs];
  memset(t, 0, sizeof *t);
  layout_init(&t->layout, p->id);
  t->focus = p->id;
  app.cur = app.ntabs++;
  app_relayout();
  return true;
}

static void split(bool side_by_side, const wchar_t *cmdline) {
  if (!app.ntabs) return;
  Tab *t = cur_tab();
  if (layout_count(&t->layout) >= LAYOUT_MAX_PANES) { app_toast(L"Pane limit reached"); return; }
  Pane *p = new_pane(cmdline, NULL);
  if (!p) return;
  if (!layout_split(&t->layout, t->focus, p->id, side_by_side)) { pane_kill(p); return; }
  t->focus = p->id;
  t->zoomed = false;
  app_relayout();
}

static UndoClose undo_slot; /* the pane closed last, still running (undoclose.h) */

static void end_pane(int id) {
  if (id) pane_kill(pane_by_id(id));
}

/* Takes a pane out of its tab. `undoable` keeps its program running for
 * UNDO_CLOSE_MS instead of ending it; not for a program that has ended, nor
 * for the last pane of the window (that closes the window). */
static void close_pane_ex(int id, bool undoable) {
  for (int ti = 0; ti < app.ntabs; ti++) {
    Tab *t = &app.tab[ti];
    int ids[LAYOUT_MAX_PANES];
    int n = layout_panes(&t->layout, ids, LAYOUT_MAX_PANES);
    for (int i = 0; i < n; i++) {
      if (ids[i] != id) continue;
      Pane *dying = pane_by_id(id);
      undoable = undoable && dying && !dying->exited && (n > 1 || app.ntabs > 1);
      UndoClose item = { .pane = id, .tab = ti };
      if (undoable) {
        undoclose_where(&t->layout, id, &item);
        if (n == 1) wcsncpy_s(item.tab_name, TAB_NAME_MAX, t->name, _TRUNCATE);
      }
      int next = layout_remove(&t->layout, id);
      if (undoable) end_pane(undoclose_put(&undo_slot, &item, GetTickCount64()));
      else pane_kill(dying);
      if (next) {
        if (t->focus == id) t->focus = next;
        t->zoomed = false;
      } else {
        memmove(t, t + 1, (size_t)(app.ntabs - ti - 1) * sizeof *t);
        app.ntabs--;
        if (app.cur > ti || app.cur >= app.ntabs) app.cur--;
        if (app.cur < 0) app.cur = 0;
      }
      if (!app.ntabs) PostMessageW(app.hwnd, WM_CLOSE, 0, 0);
      else app_relayout();
      if (undoable) app_toast(L"Pane closed. Undo with Ctrl+Shift+U within 10 seconds");
      return;
    }
  }
}

static void close_pane(int id) { close_pane_ex(id, false); }

static void focus_changed(void);

/* Puts the pane closed last back: beside its neighbor, or as a tab of its own. */
static void undo_close(void) {
  UndoClose it;
  if (!undoclose_take(&undo_slot, GetTickCount64(), &it)) { app_toast(L"Nothing to undo"); return; }
  Pane *p = pane_by_id(it.pane);
  if (!p || p->exited) { /* it ended while it waited: nothing to bring back */
    if (p) pane_kill(p);
    app_toast(L"That program has ended");
    return;
  }
  for (int ti = 0; ti < app.ntabs; ti++) {
    if (!undoclose_restore(&app.tab[ti].layout, &it)) continue; /* false: not this tab */
    app.cur = ti;
    app.tab[ti].focus = it.pane;
    app.tab[ti].zoomed = false;
    focus_changed();
    return;
  }
  if (app.ntabs >= MAX_TABS) { pane_kill(p); app_toast(L"Tab limit reached"); return; }
  int at = it.tab < app.ntabs ? it.tab : app.ntabs;
  memmove(&app.tab[at + 1], &app.tab[at], (size_t)(app.ntabs - at) * sizeof app.tab[0]);
  Tab *t = &app.tab[at];
  memset(t, 0, sizeof *t);
  layout_init(&t->layout, it.pane);
  wcsncpy_s(t->name, TAB_NAME_MAX, it.tab_name, _TRUNCATE);
  t->focus = it.pane;
  app.ntabs++;
  app.cur = at;
  focus_changed();
}

void app_close_tab(int tab) {
  if (tab < 0 || tab >= app.ntabs) return;
  int ids[LAYOUT_MAX_PANES];
  int n = layout_panes(&app.tab[tab].layout, ids, LAYOUT_MAX_PANES);
  for (int i = 0; i < n; i++) close_pane(ids[i]);
}

/* ------------------------------------------------------------------ sessions */
/* Tells the host how the window looks, for the next window. */
static void save_workspace(void) {
  static Workspace w;
  static char text[WORKSPACE_MAX_TEXT];
  WINDOWPLACEMENT place = { sizeof place };
  if (!app.ntabs) return;
  memset(&w, 0, sizeof w);
  memcpy(w.tab, app.tab, (size_t)app.ntabs * sizeof w.tab[0]);
  w.ntabs = app.ntabs;
  w.cur = app.cur;
  if (app.fullscreen) place = app.restore;
  else if (!GetWindowPlacement(app.hwnd, &place)) return;
  w.x = place.rcNormalPosition.left;
  w.y = place.rcNormalPosition.top;
  w.w = place.rcNormalPosition.right - place.rcNormalPosition.left;
  w.h = place.rcNormalPosition.bottom - place.rcNormalPosition.top;
  w.maximized = place.showCmd == SW_SHOWMAXIMIZED ||
                (place.showCmd == SW_SHOWMINIMIZED && (place.flags & WPF_RESTORETOMAXIMIZED));
  client_layout(text, workspace_format(&w, text, sizeof text));
}

/* Puts back the tabs, splits and window rectangle. Returns whether to maximize. */
static bool restore_workspace(const Attached *a) {
  static Workspace w;
  int ids[MAX_PANES];
  int n = pane_ids(ids, MAX_PANES);
  if (!workspace_parse(&w, a->layout, a->layout_len)) memset(&w, 0, sizeof w);
  workspace_reconcile(&w, ids, n);
  memcpy(app.tab, w.tab, sizeof app.tab);
  app.ntabs = w.ntabs;
  app.cur = w.cur;
  if (!n || w.w < 200 || w.h < 100) return false;
  RECT r = { w.x, w.y, w.x + w.w, w.y + w.h };
  UINT flags = SWP_NOZORDER | SWP_NOACTIVATE;
  if (!MonitorFromRect(&r, MONITOR_DEFAULTTONULL)) flags |= SWP_NOMOVE; /* that screen is gone */
  /* rcNormalPosition is in workspace coordinates: SetWindowPlacement takes them back */
  WINDOWPLACEMENT place = { sizeof place };
  if (!(flags & SWP_NOMOVE) && GetWindowPlacement(app.hwnd, &place)) {
    place.rcNormalPosition = r;
    place.showCmd = SW_HIDE;
    SetWindowPlacement(app.hwnd, &place);
  } else SetWindowPos(app.hwnd, NULL, 0, 0, w.w, w.h, flags);
  return w.maximized;
}

void app_rename_tab(int pane, const wchar_t *name) {
  for (int t = 0; t < app.ntabs; t++) {
    int ids[LAYOUT_MAX_PANES];
    int n = layout_panes(&app.tab[t].layout, ids, LAYOUT_MAX_PANES);
    for (int i = 0; i < n; i++) {
      if (ids[i] != pane) continue;
      while (*name == L' ') name++;
      wcsncpy_s(app.tab[t].name, TAB_NAME_MAX, name, _TRUNCATE);
      size_t len = wcslen(app.tab[t].name);
      if (len && IS_HIGH_SURROGATE(app.tab[t].name[len - 1])) app.tab[t].name[len - 1] = 0;
      save_workspace(); /* now, so the name outlives a window that dies */
      set_window_title();
      app_redraw();
      return;
    }
  }
}

static void focus_changed(void) {
  Pane *p = focused_pane();
  if (p) {
    focushist_visit(&app.focus_hist, p->id);
    pane_lock(p);
    status_seen(&p->meta.status);
    pane_unlock(p);
  }
  app.cursor_on = true;
  app_relayout();
}

static void focus_dir(Dir d) {
  Tab *t = cur_tab();
  int next = layout_neighbor(&t->layout, t->focus, d);
  if (next) { t->focus = next; focus_changed(); }
}

static bool pane_in_tabs(int pane, void *ctx, int *tab) {
  (void)ctx;
  for (int t = 0; t < app.ntabs; t++) {
    int ids[LAYOUT_MAX_PANES];
    int n = layout_panes(&app.tab[t].layout, ids, LAYOUT_MAX_PANES);
    for (int i = 0; i < n; i++)
      if (ids[i] == pane) { if (tab) *tab = t; return true; }
  }
  return false;
}

static bool focus_alive(int pane, void *ctx) { return pane_in_tabs(pane, ctx, NULL); }

/* Back or forward through the panes you have been in, across tabs. */
static void focus_history(int dir) {
  int pane = focushist_step(&app.focus_hist, dir, focus_alive, NULL), t;
  if (pane && pane_in_tabs(pane, NULL, &t)) {
    app.cur = t;
    app.tab[t].focus = pane;
    focus_changed();
  }
}

bool app_has_pane(int pane) { return pane > 0 && pane_in_tabs(pane, NULL, NULL); }

void app_focus_pane(int pane) {
  int t;
  if (!pane_in_tabs(pane, NULL, &t)) { app_toast(L"That pane is not in this window"); return; }
  app.cur = t;
  app.tab[t].focus = pane;
  app.tab[t].zoomed = false;
  focus_changed();
}

/* A shell of its own for the task: `lb run N --agent X` is typed, so what happens is in front of you, the claim is
 * the pane's, and the agent starts there and reads the task with `lb show`. agent is a name from agents.txt: lower
 * case letters, digits, - and _, so it is safe to type. */
void app_start_task(int64_t id, const char *agent) {
  if (!new_tab(NULL, NULL)) return;
  Pane *p = focused_pane();
  char text[80];
  int n = agent ? snprintf(text, sizeof text, "lb run %lld --agent %s\r", (long long)id, agent) : snprintf(text, sizeof text, "lb run %lld\r", (long long)id);
  if (p && n > 0 && n < (int)sizeof text) pane_write(p, text, (size_t)n);
}

void app_start_task_dir(int64_t id, const char *agent, const char *dir, const char *label, bool background) {
  int before = app.cur, had = app.ntabs;
  if (background && dir && *dir) { /* a folder that is gone: say so quietly, not with a box over what you are doing */
    wchar_t wd[300];
    DWORD attr = MultiByteToWideChar(CP_UTF8, 0, dir, -1, wd, 300) > 0 ? GetFileAttributesW(wd) : INVALID_FILE_ATTRIBUTES;
    if (attr == INVALID_FILE_ATTRIBUTES || !(attr & FILE_ATTRIBUTE_DIRECTORY)) {
      app_toast(L"#%lld has a folder that is not there: %ls", (long long)id, wd);
      return;
    }
  }
  if (!new_tab(NULL, dir && *dir ? dir : NULL)) return;
  Pane *p = focused_pane();
  wchar_t wl[128];
  if (p && label && *label && MultiByteToWideChar(CP_UTF8, 0, label, -1, wl, 128) > 0) app_rename_tab(p->id, wl); /* "#4 Fix login": the tab row says which task it is */
  char text[80];
  int n = agent ? snprintf(text, sizeof text, "lb run %lld --agent %s\r", (long long)id, agent) : snprintf(text, sizeof text, "lb run %lld\r", (long long)id);
  if (p && n > 0 && n < (int)sizeof text) pane_write(p, text, (size_t)n);
  if (background && had > 0) { /* what you are typing in stays where it is; the tab appears in the row, and its status says what it does */
    app.cur = before;
    app_relayout();
    focus_changed();
  }
}

void app_start_task_in(int tab, int64_t id, const char *agent) {
  if (tab == app.ntabs) { app_start_task(id, agent); return; }
  if (tab < 0 || tab >= app.ntabs) return;
  Pane *p = pane_by_id(app.tab[tab].focus);
  bool idle = p && !p->exited;
  if (idle) {
    pane_lock(p);
    const StatusRecord *r = status_top(&p->meta.status);
    idle = !r || (r->state != ST_WORKING && r->state != ST_BLOCKED);
    pane_unlock(p);
  }
  if (!idle) { app_toast(L"That pane is busy. Pick an idle tab, or drop it on +"); return; }
  app.cur = tab;
  app.tab[tab].zoomed = false;
  focus_changed();
  char text[80];
  int n = agent ? snprintf(text, sizeof text, "lb run %lld --agent %s\r", (long long)id, agent) : snprintf(text, sizeof text, "lb run %lld\r", (long long)id);
  if (n > 0 && n < (int)sizeof text) pane_write(p, text, (size_t)n);
}

/* Blocked panes first, then finished ones you have not looked at. */
static void jump_to_attention(void) {
  for (int want_blocked = 1; want_blocked >= 0; want_blocked--) {
    for (int k = 0; k < app.ntabs; k++) {
      int ti = (app.cur + k) % app.ntabs;
      int ids[LAYOUT_MAX_PANES];
      int n = layout_panes(&app.tab[ti].layout, ids, LAYOUT_MAX_PANES);
      for (int i = 0; i < n; i++) {
        Pane *p = pane_by_id(ids[i]);
        if (!p || p == focused_pane()) continue;
        pane_lock(p);
        const StatusRecord *r = status_top(&p->meta.status);
        bool hit = want_blocked ? r && r->state == ST_BLOCKED : p->meta.status.unseen;
        pane_unlock(p);
        if (hit) {
          app.cur = ti;
          app.tab[ti].focus = ids[i];
          app.tab[ti].zoomed = false;
          focus_changed();
          return;
        }
      }
    }
  }
  app_toast(L"Nothing is waiting for you");
}

static void toggle_fullscreen(void) {
  LONG_PTR style = GetWindowLongPtrW(app.hwnd, GWL_STYLE);
  if (!app.fullscreen) {
    MONITORINFO mi = { sizeof mi };
    app.restore.length = sizeof app.restore;
    if (!GetWindowPlacement(app.hwnd, &app.restore) ||
        !GetMonitorInfoW(MonitorFromWindow(app.hwnd, MONITOR_DEFAULTTONEAREST), &mi)) return;
    app.fullscreen = true;
    SetWindowLongPtrW(app.hwnd, GWL_STYLE, style & ~WS_OVERLAPPEDWINDOW);
    SetWindowPos(app.hwnd, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top,
                 mi.rcMonitor.right - mi.rcMonitor.left, mi.rcMonitor.bottom - mi.rcMonitor.top,
                 SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
  } else {
    app.fullscreen = false;
    SetWindowLongPtrW(app.hwnd, GWL_STYLE, style | WS_OVERLAPPEDWINDOW);
    SetWindowPlacement(app.hwnd, &app.restore);
    SetWindowPos(app.hwnd, NULL, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_FRAMECHANGED);
  }
}

static void scroll_focused(int pages, int edge) {
  Pane *p = focused_pane();
  if (!p) return;
  GhosttyTerminalScrollViewport v = { .tag = GHOSTTY_TERMINAL_SCROLL_VIEWPORT_DELTA };
  if (edge < 0) v.tag = GHOSTTY_TERMINAL_SCROLL_VIEWPORT_TOP;
  else if (edge > 0) v.tag = GHOSTTY_TERMINAL_SCROLL_VIEWPORT_BOTTOM;
  else v.value.delta = pages * (p->rows > 1 ? p->rows - 1 : 1);
  pane_lock(p);
  ghostty_terminal_scroll_viewport(p->term, v);
  pane_unlock(p);
  app_redraw();
}

/* To the previous or next shell prompt. The shell has to mark its prompts
 * (OSC 133); without marks the view does not move. */
static void scroll_to_prompt(int dir) {
  Pane *p = focused_pane();
  if (!p) return;
  GhosttyTerminalScrollViewport v = { .tag = GHOSTTY_TERMINAL_SCROLL_VIEWPORT_DELTA_PROMPT };
  v.value.delta_prompt = dir;
  GhosttyTerminalScrollbar before = { 0 }, after = { 0 };
  GhosttyTerminalScreen screen = GHOSTTY_TERMINAL_SCREEN_PRIMARY;
  pane_lock(p);
  ghostty_terminal_get(p->term, GHOSTTY_TERMINAL_DATA_ACTIVE_SCREEN, &screen);
  if (screen == GHOSTTY_TERMINAL_SCREEN_PRIMARY) { /* a full-screen program has no prompts */
    ghostty_terminal_get(p->term, GHOSTTY_TERMINAL_DATA_SCROLLBAR, &before);
    ghostty_terminal_scroll_viewport(p->term, v);
    ghostty_terminal_get(p->term, GHOSTTY_TERMINAL_DATA_SCROLLBAR, &after);
  }
  pane_unlock(p);
  /* no move: nothing marked that way, or already there (the last prompt can be in view) */
  if (screen == GHOSTTY_TERMINAL_SCREEN_PRIMARY && before.offset == after.offset)
    app_toast(dir < 0 ? L"No earlier prompt (needs shell prompt marks, OSC 133)" : L"No later prompt");
  app_redraw();
}

static void demo(const wchar_t *args, bool in_split) {
  wchar_t cmd[MAX_PATH + 32];
  _snwprintf_s(cmd, MAX_PATH + 32, _TRUNCATE, L"\"%ls\\demo-agent.exe\"%ls", exe_dir, args);
  if (in_split) split(true, cmd);
  else new_tab(cmd, NULL);
}

void action_run(Action a) {
  if (!app.ntabs && a != ACT_NEW_TAB) return;
  if (a >= ACT_TAB_1 && a <= ACT_TAB_9) {
    int i = (int)(a - ACT_TAB_1);
    if (i < app.ntabs) { app.cur = i; focus_changed(); }
    return;
  }
  if (a >= ACT_PRESET_1 && a <= ACT_PRESET_LAST) {
    settings_preset_apply(&app.set, (int)(a - ACT_PRESET_1));
    app.last_setting = -1;
    app_settings_changed();
    app_toast(L"Preset: %hs  (not saved yet)", settings_preset_name((int)(a - ACT_PRESET_1)));
    return;
  }
  Pane *p = focused_pane();
  switch (a) {
    case ACT_PALETTE: if (app.palette.open) palette_close(); else palette_open(); break;
    case ACT_TASKS: if (app.palette.open && app.palette.tasks) tasks_close(); else tasks_open(); break;
    case ACT_NEW_TAB: new_tab(NULL, NULL); break;
    case ACT_RENAME_TAB: palette_rename(cur_tab()->focus, cur_tab()->name); break;
    case ACT_CLOSE_PANE: if (p) close_pane_ex(p->id, true); break;
    case ACT_UNDO_CLOSE: undo_close(); break;
    case ACT_SPLIT_RIGHT: split(true, NULL); break;
    case ACT_SPLIT_DOWN: split(false, NULL); break;
    case ACT_FOCUS_LEFT: focus_dir(DIR_LEFT); break;
    case ACT_FOCUS_RIGHT: focus_dir(DIR_RIGHT); break;
    case ACT_FOCUS_UP: focus_dir(DIR_UP); break;
    case ACT_FOCUS_DOWN: focus_dir(DIR_DOWN); break;
    case ACT_RESIZE_LEFT: case ACT_RESIZE_RIGHT: case ACT_RESIZE_UP: case ACT_RESIZE_DOWN:
      layout_resize(&cur_tab()->layout, cur_tab()->focus, (Dir)(DIR_LEFT + (a - ACT_RESIZE_LEFT)), 0.05f);
      app_relayout();
      break;
    case ACT_NEXT_TAB: app.cur = (app.cur + 1) % app.ntabs; focus_changed(); break;
    case ACT_PREV_TAB: app.cur = (app.cur + app.ntabs - 1) % app.ntabs; focus_changed(); break;
    case ACT_COPY: if (p) input_copy(p); break;
    case ACT_PASTE: if (p) input_paste(p); break;
    case ACT_ZOOM:
      if (layout_count(&cur_tab()->layout) > 1) { cur_tab()->zoomed = !cur_tab()->zoomed; app_relayout(); }
      break;
    case ACT_FULLSCREEN: toggle_fullscreen(); break;
    case ACT_FONT_BIGGER: app_change_setting(settings_find("font_size"), 1); break;
    case ACT_FONT_SMALLER: app_change_setting(settings_find("font_size"), -1); break;
    case ACT_FONT_RESET:
      app.set.font_size = settings_def(settings_find("font_size"))->def;
      app_settings_changed();
      break;
    case ACT_ATTENTION: jump_to_attention(); break;
    case ACT_FOCUS_BACK: focus_history(-1); break;
    case ACT_FOCUS_FORWARD: focus_history(1); break;
    case ACT_FLIP_LAST:
      if (app.last_setting >= 0) {
        int now = settings_get(&app.set, app.last_setting);
        settings_put(&app.set, app.last_setting, app.last_value);
        app.last_value = now;
        app_settings_changed();
        char v[96];
        settings_value_text(&app.set, app.last_setting, v, sizeof v);
        app_toast(L"%hs: %hs", settings_def(app.last_setting)->label, v);
      } else app_toast(L"Change a setting first");
      break;
    case ACT_SAVE: app_toast(save_config() ? L"Settings saved" : L"Could not save settings"); break;
    case ACT_RELOAD:
      if (load_config(true)) app_settings_changed();
      else app_toast(L"No settings file yet (Ctrl+Shift+S creates it)");
      break;
    case ACT_RESET_SETTINGS:
      settings_defaults(&app.set);
      app.last_setting = -1;
      app_settings_changed();
      app_toast(L"Defaults restored (not saved yet)");
      break;
    case ACT_OPEN_CONFIG: {
      if (GetFileAttributesW(config_path) == INVALID_FILE_ATTRIBUTES && !save_config()) break;
      wchar_t quoted[MAX_PATH + 2];
      _snwprintf_s(quoted, MAX_PATH + 2, _TRUNCATE, L"\"%ls\"", config_path);
      ShellExecuteW(app.hwnd, L"open", L"notepad.exe", quoted, NULL, SW_SHOWNORMAL);
      break;
    }
    case ACT_FIND:
      if (p && !app.palette.open) {
        if (find_shown() && find_pane() == p->id) find_step(true);
        else find_open(p, copy_pane() == p->id);
      }
      break;
    case ACT_QUIT_AND_END:
      end_asked = true;
      PostMessageW(app.hwnd, WM_CLOSE, 0, 0);
      break;
    case ACT_COPY_MODE:
      if (p) {
        if (copy_pane() == p->id) copy_end(true);
        else copy_start(p);
      }
      break;
    case ACT_SCROLL_PAGE_UP: scroll_focused(-1, 0); break;
    case ACT_SCROLL_PAGE_DOWN: scroll_focused(1, 0); break;
    case ACT_SCROLL_TOP: scroll_focused(0, -1); break;
    case ACT_SCROLL_BOTTOM: scroll_focused(0, 1); break;
    case ACT_PROMPT_PREV: scroll_to_prompt(-1); break;
    case ACT_PROMPT_NEXT: scroll_to_prompt(1); break;
    case ACT_DEMO_AGENT: demo(L"", true); break;
    case ACT_DEMO_TEXT: demo(L" --text", false); break;
    default: break;
  }
  app_redraw();
}

/* ------------------------------------------------------------------ events from panes */
static bool pane_visible(int id) {
  if (!app.ntabs) return false;
  Tab *t = cur_tab();
  if (t->zoomed) return t->focus == id;
  int ids[LAYOUT_MAX_PANES];
  int n = layout_panes(&t->layout, ids, LAYOUT_MAX_PANES);
  for (int i = 0; i < n; i++)
    if (ids[i] == id) return true;
  return false;
}

static void set_window_title(void) {
  wchar_t title[300] = L"berth";
  Pane *p = focused_pane();
  if (app.ntabs && cur_tab()->name[0]) {
    _snwprintf_s(title, 300, _TRUNCATE, L"%ls - berth", cur_tab()->name);
  } else if (p) {
    pane_lock(p);
    if (p->meta.title[0]) _snwprintf_s(title, 300, _TRUNCATE, L"%ls - berth", p->meta.title);
    pane_unlock(p);
  }
  SetWindowTextW(app.hwnd, title);
}

static void flash_window(void) {
  FLASHWINFO f = { sizeof f, app.hwnd, FLASHW_TRAY | FLASHW_TIMERNOFG, 3, 0 };
  FlashWindowEx(&f);
}

static void set_clipboard(const wchar_t *text) {
  size_t bytes = (wcslen(text) + 1) * sizeof *text;
  HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, bytes);
  void *dst = mem ? GlobalLock(mem) : NULL;
  if (dst) {
    memcpy(dst, text, bytes);
    GlobalUnlock(mem);
    if (OpenClipboard(app.hwnd)) {
      EmptyClipboard();
      if (SetClipboardData(CF_UNICODETEXT, mem)) mem = NULL;
      CloseClipboard();
    }
  }
  if (mem) GlobalFree(mem);
}

static void pane_meta(int id) {
  Pane *p = pane_by_id(id);
  if (!p) return;
  InterlockedExchange(&p->meta_posted, 0);

  pane_lock(p);
  bool bell = p->bell, flash = p->flash_wanted;
  p->bell = p->flash_wanted = false;
  wchar_t *clip = p->pending_clip;
  p->pending_clip = NULL;
  const StatusRecord *r = status_top(&p->meta.status);
  StatusState state = r ? r->state : ST_NONE;
  bool looking = app.focused && focused_pane() == p;
  if (looking) status_seen(&p->meta.status);
  pane_unlock(p);

  if (clip) {
    set_clipboard(clip);
    free(clip);
    app_toast(L"A program set the clipboard");
  }
  if (bell) {
    if (app.set.bell == BELL_VISUAL) p->bell_until = GetTickCount64() + 150;
    else if (app.set.bell == BELL_SOUND) MessageBeep(MB_OK);
    else if (app.set.bell == BELL_TASKBAR) flash_window();
  }
  if (flash && !looking && app.set.flash != FLASH_OFF &&
      (state == ST_BLOCKED || app.set.flash == FLASH_BLOCKED_DONE))
    flash_window();
  set_window_title();
  app_redraw();
}

static void pane_exited(int id, DWORD code) {
  Pane *p = pane_by_id(id);
  if (!p) return;
  p->exited = true;
  p->exit_code = code;
  pane_lock(p);
  pane_meta_end(&p->meta);
  pane_unlock(p);
  /* a failure stays on screen so you can read it */
  if (app.set.on_exit == EXIT_CLOSE && p->exit_code == 0) close_pane(id);
  else app_redraw();
}

static void host_lost(void) {
  int ids[MAX_PANES];
  int n = pane_ids(ids, MAX_PANES);
  for (int i = 0; i < n; i++) {
    Pane *p = pane_by_id(ids[i]);
    if (p->exited) continue;
    p->exited = true; /* nothing more will arrive, and input has nowhere to go */
    p->lost = true;
  }
  app_toast(L"Lost the session host. Reopen berth: programs still running are there");
}

static void ui_tick(void) {
  static ULONGLONG last_watch;
  static bool had_bell;
  ULONGLONG now = GetTickCount64();
  bool redraw = false;
  end_pane(undoclose_expired(&undo_slot, now)); /* too late to take back */
  if (now - app.blink_since >= 530) {
    app.blink_since = now;
    app.cursor_on = !app.cursor_on;
    if (app.set.cursor_blink && app.focused) redraw = true;
    /* a program may ask for a blinking cursor by itself */
    Pane *p = focused_pane();
    GhosttyRenderStateCursor c = GHOSTTY_INIT_SIZED(GhosttyRenderStateCursor);
    if (p && ghostty_render_state_get(p->rs, GHOSTTY_RENDER_STATE_DATA_CURSOR, &c) == GHOSTTY_SUCCESS && c.blinking && app.focused)
      redraw = true;
  }
  if (app.toast[0] && now >= app.toast_until) { app.toast[0] = 0; redraw = true; }
  bool bell = false;
  if (app.ntabs) {
    int ids[LAYOUT_MAX_PANES];
    int n = layout_panes(&cur_tab()->layout, ids, LAYOUT_MAX_PANES);
    for (int i = 0; i < n; i++) {
      Pane *p = pane_by_id(ids[i]);
      if (p && now < p->bell_until) bell = true;
      if (p && p->render_held && now - p->held_since >= 200) redraw = true;
    }
  }
  if (had_bell && !bell) redraw = true;
  had_bell = bell;
  if (now - last_watch >= 1000) { last_watch = now; watch_config(); }
  mouse_tick();
  save_workspace();
  if (redraw) app_redraw();
}

/* ------------------------------------------------------------------ window */
static LRESULT CALLBACK wndproc(HWND h, UINT m, WPARAM wp, LPARAM lp) {
  if (app.ntabs && !app.scripted) {
    if (input_message(h, m, wp, lp)) return 0;
  }
  if (app.ntabs && !app.scripted && mouse_message(h, m, wp, lp)) return 0;
  switch (m) {
    case WM_SIZE:
      if (app.cell_w) app_relayout();
      return 0;
    case WM_DPICHANGED: {
      app.dpi = HIWORD(wp);
      const RECT *r = (const RECT *)lp;
      fonts_update();
      SetWindowPos(h, NULL, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
      app_relayout();
      return 0;
    }
    case WM_ERASEBKGND:
      return 1;
    case WM_GETMINMAXINFO: /* tests draw more than the screen could hold */
      if (!app.scripted) break;
      ((MINMAXINFO *)lp)->ptMaxTrackSize = (POINT){ 8192, 8192 };
      return 0;
    case WM_PAINT: {
      PAINTSTRUCT ps;
      BeginPaint(h, &ps);
      EndPaint(h, &ps);
      if (!app.modal || !render_frame(true, NULL)) app.dirty = true;
      return 0;
    }
    case WM_NCLBUTTONDOWN: { /* holding the title bar also runs Windows' own loop */
      app.modal = true;
      LRESULT result = DefWindowProcW(h, m, wp, lp);
      app.modal = false;
      app.dirty = true;
      return result;
    }
    case WM_ENTERSIZEMOVE:
    case WM_ENTERMENULOOP:
      app.modal = true;
      return 0;
    case WM_EXITSIZEMOVE:
    case WM_EXITMENULOOP:
      app.modal = false;
      app.dirty = true;
      return 0;
    case WM_SETCURSOR:
      if (LOWORD(lp) == HTCLIENT) {
        POINT pt;
        GetCursorPos(&pt);
        ScreenToClient(h, &pt);
        LPCWSTR shape = IDC_IBEAM;
        Box a = app_pane_area();
        if (app.palette.open || pt.x < a.x || pt.x >= a.x + a.w || pt.y < a.y || pt.y >= a.y + a.h)
          shape = IDC_ARROW;
        else if (app.ntabs && !cur_tab()->zoomed) {
          int node = layout_divider_at(&cur_tab()->layout, pt.x, pt.y, app_scale(3));
          if (node >= 0) shape = cur_tab()->layout.node[node].side_by_side ? IDC_SIZEWE : IDC_SIZENS;
        }
        if (mouse_over_link(pt.x, pt.y)) shape = IDC_HAND;
        SetCursor(LoadCursorW(NULL, shape));
        return TRUE;
      }
      break;
    case WM_SETFOCUS:
      app.focused = true;
      if (app.ntabs) focus_changed();
      return 0;
    case WM_KILLFOCUS:
      app.focused = false;
      app.keys.leader_pending = false;
      app.keys.window_pending = false;
      app_redraw();
      return 0;
    case WM_APP_OUTPUT:
      /* no new message from this pane until a frame has shown it */
      if (pane_visible((int)wp)) app_redraw();
      return 0;
    case WM_APP_META: pane_meta((int)wp); return 0;
    case WM_APP_SIZED: pane_size_answered((int)wp); return 0;
    case WM_APP_EXIT: pane_exited((int)wp, (DWORD)lp); return 0;
    case WM_APP_FAILED:
      fail(L"Could not start the program");
      close_pane((int)wp);
      return 0;
    case WM_APP_LOST: host_lost(); return 0;
    case WM_TIMER:
      if (wp == TIMER_UI) { ui_tick(); if (tasks_tick()) app_redraw(); }
      else if (wp == TIMER_SCRIPT && !script_tick()) KillTimer(h, TIMER_SCRIPT);
      return 0;
    case WM_CLOSE: {
      /* keeping the programs loses nothing, so there is nothing to confirm */
      bool end = private_session || end_asked || app.set.on_close == CLOSE_END;
      end_asked = false; /* "no" below leaves the next close an ordinary one */
      int busy = end && app.set.confirm_close && !app.scripted ? client_busy() : 0;
      if (busy) {
        wchar_t msg[160];
        _snwprintf_s(msg, 160, _TRUNCATE, L"%d pane%ls still running something. Close berth anyway?",
                     busy, busy == 1 ? L" is" : L"s are");
        if (app_ask(msg, MB_YESNO | MB_ICONQUESTION) != IDYES) return 0;
      }
      end_on_exit = end;
      end_pane(undoclose_flush(&undo_slot));
      save_workspace();
      DestroyWindow(h);
      return 0;
    }
    case WM_ENDSESSION:
      if (wp) save_workspace();
      return 0;
    case WM_DESTROY:
      PostQuitMessage(app.scripted ? script_exit_code() : 0);
      return 0;
  }
  return DefWindowProcW(h, m, wp, lp);
}

/* Handles pending messages, then draws if something changed and the swap chain
 * can take a frame; otherwise sleeps up to `timeout`. False: time to quit. */
bool app_step(DWORD timeout, int *exit_code) {
  MSG msg;
  /* a program spamming titles or status must not keep us from drawing */
  for (int handled = 0; handled < 100 && PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE); handled++) {
    if (msg.message == WM_QUIT) {
      if (exit_code) *exit_code = (int)msg.wParam;
      return false;
    }
    TranslateMessage(&msg);
    DispatchMessageW(&msg);
  }
  if (app.ntabs) modes_check();
  input_focus_sync();
  if (find_pump()) timeout = 0; /* keep searching between messages */
  if (app.dirty && IsWindowVisible(app.hwnd) && !IsIconic(app.hwnd)) {
    HANDLE ready = gpu_waitable();
    DWORD r = ready ? MsgWaitForMultipleObjectsEx(1, &ready, 100, QS_ALLINPUT, MWMO_INPUTAVAILABLE)
                    : WAIT_TIMEOUT;
    /* woken by a message instead: handle it first, it may change the picture */
    if (r != WAIT_OBJECT_0 + 1 && !render_frame(true, NULL)) {
      app.dirty = true;
      Sleep(15); /* no device right now; try again shortly */
    }
  } else {
    MsgWaitForMultipleObjectsEx(0, NULL, timeout, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
  }
  return true;
}

static void locate_files(const wchar_t *config_override) {
  DWORD n = GetModuleFileNameW(NULL, exe_dir, MAX_PATH);
  wchar_t *slash = n && n < MAX_PATH ? wcsrchr(exe_dir, L'\\') : NULL;
  if (slash) *slash = 0;
  if (config_override) {
    if (!GetFullPathNameW(config_override, MAX_PATH, config_path, NULL)) config_path[0] = 0;
    return;
  }
  wchar_t appdata[MAX_PATH];
  DWORD an = GetEnvironmentVariableW(L"APPDATA", appdata, MAX_PATH);
  if (an && an < MAX_PATH) _snwprintf_s(config_path, MAX_PATH, _TRUNCATE, L"%ls\\berth\\berth.conf", appdata);
  else _snwprintf_s(config_path, MAX_PATH, _TRUNCATE, L"%ls\\berth.conf", exe_dir);
}

/* The folder named on the command line, absolute, as UTF-8. */
static bool start_folder(const wchar_t *given, char *out, size_t cap) {
  wchar_t path[MAX_PATH], full[MAX_PATH];
  wcsncpy_s(path, MAX_PATH, given, _TRUNCATE);
  size_t n = wcslen(path);
  /* "C:\" in quotes arrives as C:": the backslash escaped the quote */
  if (n && path[n - 1] == L'"') path[n - 1] = L'\\';
  DWORD got = GetFullPathNameW(path, MAX_PATH, full, NULL);
  if (!got || got >= MAX_PATH) return false;
  DWORD what = GetFileAttributesW(full);
  if (what == INVALID_FILE_ATTRIBUTES || !(what & FILE_ATTRIBUTE_DIRECTORY)) return false;
  return WideCharToMultiByte(CP_UTF8, 0, full, -1, out, (int)cap, NULL, NULL) > 0;
}

int WINAPI wWinMain(_In_ HINSTANCE inst, _In_opt_ HINSTANCE prev, _In_ PWSTR cmdline, _In_ int show) {
  (void)prev;
  (void)cmdline;
  const wchar_t *config = NULL, *script = NULL, *session = NULL, *dir = NULL;
  bool as_host = false, kill = false;
  int argc = 0;
  wchar_t **argv = CommandLineToArgvW(GetCommandLineW(), &argc);
  for (int i = 1; argv && i < argc; i++) {
    if (wcscmp(argv[i], L"--") == 0) break; /* the rest is the command to run */
    else if (wcscmp(argv[i], L"--host") == 0) as_host = true;
    else if (wcscmp(argv[i], L"--kill") == 0) kill = true;
    else if (i + 1 >= argc) break;
    else if (wcscmp(argv[i], L"--config") == 0) config = argv[++i];
    else if (wcscmp(argv[i], L"-d") == 0 || wcscmp(argv[i], L"--dir") == 0) dir = argv[++i];
    else if (wcscmp(argv[i], L"--script") == 0) script = argv[++i];
    else if (wcscmp(argv[i], L"--session") == 0) session = argv[++i];
  }
  if (session && !link_session_ok(session)) return 2;

  SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
  SetEnvironmentVariableW(L"TERM_PROGRAM", L"berth");
  SetEnvironmentVariableW(L"COLORTERM", L"truecolor");
  /* "Ignore Ctrl+C" is inherited. If whatever started us had it set, every shell
   * in berth would be uninterruptible, so clear it before spawning any. */
  SetConsoleCtrlHandler(NULL, FALSE);
  if (as_host) return session ? host_run(session) : 2;
  if (kill) { client_kill(session); return 0; }
  app.scripted = script != NULL;
  static wchar_t own[33];
  if (script && !session) {
    _snwprintf_s(own, 33, _TRUNCATE, L"script-%lu", GetCurrentProcessId());
    session = own;
    private_session = true;
  }
  app.last_setting = -1;
  focushist_init(&app.focus_hist);
  app.cursor_on = true;
  app.focused = true;
  app.hover = (POINT){ -1, -1 };

  locate_files(config);
  fonts_init();
  settings_defaults(&app.set);
  load_config(false);
  if (!input_init() || !mouse_init()) { fail(L"Could not initialise libghostty-vt"); return 2; }
  if (script && !script_load(script)) { fail(L"Could not read the script"); return 2; }

  WNDCLASSEXW wc = { sizeof wc };
  wc.lpfnWndProc = wndproc;
  wc.hInstance = inst;
  wc.hCursor = LoadCursorW(NULL, IDC_IBEAM);
  /* the large one for Alt+Tab, the small one for the title bar and taskbar */
  wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1));
  wc.hIconSm = LoadImageW(inst, MAKEINTRESOURCEW(1), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON),
                          GetSystemMetrics(SM_CYSMICON), LR_DEFAULTCOLOR);
  wc.lpszClassName = L"Berth";
  if (!RegisterClassExW(&wc)) return 2;
  app.hwnd = CreateWindowExW(0, wc.lpszClassName, L"berth", WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT,
                             1100, 700, NULL, NULL, inst, NULL);
  if (!app.hwnd) return 2;
  app.dpi = GetDpiForWindow(app.hwnd);
  SetWindowPos(app.hwnd, NULL, 0, 0, app_scale(1000), app_scale(640), SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
  if (!gpu_init(app.hwnd)) { fail(L"Could not initialise Direct3D 11"); return 2; }
  fonts_update();
  apply_window_style();

  static Attached attached;
  if (!client_attach(session, app.hwnd, &app.set, &attached)) {
    fail(attached.old_host ? L"This session belongs to an older build; berth.exe --kill ends it"
                           : L"Could not start or reach the session host");
    return 2;
  }
  app_settings_changed();
  bool maximize = restore_workspace(&attached);
  if (app.ntabs) app_relayout();

  /* -d FOLDER and -- COMMAND ask for a tab of their own, next to any that are
   * still running */
  const wchar_t *command = (const wchar_t *)text_after_dashes((const uint16_t *)GetCommandLineW());
  char folder[WIRE_MAX_FOLDER + 1];
  bool found = dir && start_folder(dir, folder, sizeof folder);
  if (found || command) {
    /* a command starts where berth was started, unless told otherwise */
    if (!found && !start_folder(L".", folder, sizeof folder)) folder[0] = 0;
    new_tab(command, folder);
  }
  if (!app.ntabs && !new_tab(NULL, NULL)) return 2;
  DragAcceptFiles(app.hwnd, TRUE);
  if (!app.scripted) {
    ShowWindow(app.hwnd, maximize ? SW_SHOWMAXIMIZED : show);
    UpdateWindow(app.hwnd);
    if (dir && !found) app_toast(L"No such folder: %ls", dir);
    else if (attached.old_host)
      app_toast(L"Sessions from an older build are still running; berth.exe --kill ends them");
    else if (GetFileAttributesW(config_path) == INVALID_FILE_ATTRIBUTES)
      app_toast(L"Welcome. Ctrl+Shift+P opens every setting; try the presets first.");
  } else {
    app_relayout();
    SetTimer(app.hwnd, TIMER_SCRIPT, 20, NULL);
  }
  SetTimer(app.hwnd, TIMER_UI, 100, NULL);

  int exit_code = 0;
  while (app_step(INFINITE, &exit_code)) {
  }
  client_detach(end_on_exit);
  app.ntabs = 0;
  pane_destroy_all();
  LocalFree(argv);
  gpu_shutdown();
  return exit_code;
}
