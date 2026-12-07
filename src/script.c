/* script.c - "berth --script file": the window stays hidden and these commands
 * drive it. Results go to <file>.log.
 *
 *   wait MS                 type TEXT   (\r \n \t \e \\)
 *   key Ctrl+Shift+P        expect TEXT (in the focused pane, 20 s timeout)
 *   set NAME VALUE          shot FILE.bmp        dump FILE.txt
 *   size W H                click X Y            drag X1 Y1 X2 Y2
 *   wheel NOTCHES           info                 quit
 *   hover X Y (-1 -1: the mouse left)
 *   show (a real window)    stats (since last)   bench FRAMES
 *   latency KEYS            devicelost           fps FRAMES
 *   ctrl 1|0 (held)         opened (last link)   clip (last copy)
 *   searched TEXT (into the open search bar, timed)
 * For tests that check themselves:
 *   feed TEXT   as if the program had printed it (window's terminal only)
 *   forget      what was sent so far        sent TEXT  exactly this since then
 *   copied TEXT the last copy               openedis TEXT
 *   check K=V   a field of "info"           focus 1|0  of the window
 *   down|up left|middle|right X Y           nudge DX DY (pixels)
 *   capturelost                             unicode HEX  as SendInput types it
 *   drop X Y PATH|PATH   files dragged there titled TEXT    the window's title
 * Wherever X Y is a position, @COL ROW names the middle of a cell. */
#include "script.h"
#include "app.h"
#include "modes.h"
#include "gpu.h"
#include "input.h"
#include "mouse.h"
#include "render.h"
#include <shlobj_core.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char *source, *cursor;
static FILE *log_file;
static ULONGLONG wait_until, expect_deadline;
static char expecting[256];
static int failures;
static char sent[4096]; /* input given to programs since the last "forget" */
static size_t nsent;
static POINT at;        /* where the scripted mouse is */

void script_record(const void *data, size_t len) {
  size_t room = sizeof sent - nsent;
  if (len > room) len = room;
  memcpy(sent + nsent, data, len);
  nsent += len;
}

static void note(const char *fmt, ...) {
  if (!log_file) return;
  va_list ap;
  va_start(ap, fmt);
  vfprintf(log_file, fmt, ap);
  va_end(ap);
  fputc('\n', log_file);
  fflush(log_file);
}

bool script_load(const wchar_t *path) {
  FILE *f = NULL;
  if (_wfopen_s(&f, path, L"rb") || !f) return false;
  source = calloc(1, 65536);
  if (!source || !fread(source, 1, 65535, f)) { fclose(f); return false; }
  fclose(f);
  cursor = source;
  wchar_t log_path[MAX_PATH];
  _snwprintf_s(log_path, MAX_PATH, _TRUNCATE, L"%ls.log", path);
  if (_wfopen_s(&log_file, log_path, L"w")) log_file = NULL;
  wait_until = GetTickCount64() + 300;
  return true;
}

int script_exit_code(void) { return failures ? 1 : 0; }

/* The focused pane's visible text. Caller frees with ghostty_free. */
static uint8_t *screen_text(size_t *len) {
  Pane *p = focused_pane();
  uint8_t *out = NULL;
  GhosttyFormatter f = NULL;
  if (!p) return NULL;
  pane_lock(p);
  if (ghostty_formatter_terminal_new(NULL, &f, p->term) == GHOSTTY_SUCCESS) {
    bool yes = true;
    ghostty_formatter_set(f, GHOSTTY_FORMATTER_OPT_TRIM, &yes);
    if (ghostty_formatter_format_alloc(f, NULL, &out, len) != GHOSTTY_SUCCESS) out = NULL;
    ghostty_formatter_free(f);
  }
  pane_unlock(p);
  return out;
}

static bool screen_contains(const char *needle) {
  size_t len = 0, n = strlen(needle);
  uint8_t *text = screen_text(&len);
  bool found = false;
  if (text) {
    for (size_t i = 0; n && i + n <= len; i++)
      if (memcmp(text + i, needle, n) == 0) { found = true; break; }
    ghostty_free(NULL, text, len);
  }
  return found;
}

static void send_key(char *spec) {
  static const struct { const char *name; UINT vk; } names[] = {
    { "Enter", VK_RETURN }, { "Escape", VK_ESCAPE }, { "Tab", VK_TAB }, { "Back", VK_BACK },
    { "Up", VK_UP }, { "Down", VK_DOWN }, { "Left", VK_LEFT }, { "Right", VK_RIGHT },
    { "PageUp", VK_PRIOR }, { "PageDown", VK_NEXT }, { "Home", VK_HOME }, { "End", VK_END },
    { "Space", VK_SPACE }, { "F11", VK_F11 }, { "Plus", VK_OEM_PLUS }, { "Minus", VK_OEM_MINUS },
  };
  KeyPress k = { 0 };
  char *ctx = NULL;
  for (char *part = strtok_s(spec, "+", &ctx); part; part = strtok_s(NULL, "+", &ctx)) {
    if (!strcmp(part, "Ctrl")) k.mods |= GHOSTTY_MODS_CTRL;
    else if (!strcmp(part, "Shift")) k.mods |= GHOSTTY_MODS_SHIFT;
    else if (!strcmp(part, "Alt")) k.mods |= GHOSTTY_MODS_ALT;
    else if (strlen(part) == 1) {
      char c = part[0];
      if (c >= 'a' && c <= 'z') k.vk = (UINT)(c - 'a' + 'A');
      else if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) k.vk = (UINT)c;
      else k.vk = (UINT)(VkKeyScanW((wchar_t)(unsigned char)c) & 0xFF); /* '$' is not VK_HOME */
      if (!(k.mods & (GHOSTTY_MODS_CTRL | GHOSTTY_MODS_ALT))) { k.text[0] = (wchar_t)c; k.ntext = 1; }
    } else {
      for (size_t i = 0; i < sizeof names / sizeof names[0]; i++)
        if (!strcmp(part, names[i].name)) k.vk = names[i].vk;
    }
  }
  if (!k.vk) { note("FAIL unknown key"); failures++; return; }
  input_key(&k);
}

static size_t unescape(char *s) {
  char *start = s, *out = s;
  for (; *s; s++) {
    if (*s == '\\' && s[1]) {
      s++;
      *out++ = *s == 'r' ? '\r' : *s == 'n' ? '\n' : *s == 't' ? '\t' : *s == 'e' ? '\x1b' : *s;
    } else *out++ = *s;
  }
  *out = 0;
  return (size_t)(out - start);
}

/* Bytes as a line of the log can show them. */
static const char *visible(const char *s, size_t len) {
  static char out[1024];
  size_t n = 0;
  for (size_t i = 0; i < len && n + 5 < sizeof out; i++) {
    unsigned char c = (unsigned char)s[i];
    if (c >= 0x20 && c < 0x7F && c != '\\') out[n++] = (char)c;
    else if (c == 0x1B) { out[n++] = '\\'; out[n++] = 'e'; }
    else {
      out[n++] = '\\'; out[n++] = 'x';
      out[n++] = "0123456789abcdef"[c >> 4];
      out[n++] = "0123456789abcdef"[c & 15];
    }
  }
  out[n] = 0;
  return out;
}

static void verdict(bool ok, const char *what, const char *got) {
  if (ok) note("ok   %s", what);
  else { note("FAIL %s  (got: %s)", what, got); failures++; }
}

static void same_wide(const char *what, const wchar_t *got, const char *want) {
  static char utf8[8192];
  utf8[0] = 0;
  WideCharToMultiByte(CP_UTF8, 0, got, -1, utf8, sizeof utf8 - 1, NULL, NULL);
  verdict(!strcmp(utf8, want), what, visible(utf8, strlen(utf8)));
}

/* "X Y" in pixels, or "@COL ROW" for the middle of a cell of the focused pane.
 * Returns what follows, or NULL. */
static const char *point(const char *s, POINT *out) {
  bool cell = *s == '@';
  int x = 0, y = 0, used = 0;
  if (sscanf_s(s + (cell ? 1 : 0), "%d %d%n", &x, &y, &used) != 2) return NULL;
  Pane *p = focused_pane();
  if (cell) {
    if (!p) return NULL;
    x = p->grid.x + x * app.cell_w + app.cell_w / 2;
    y = p->grid.y + y * app.cell_h + app.cell_h / 2;
  }
  out->x = x;
  out->y = y;
  return s + (cell ? 1 : 0) + used;
}

static void paint_now(void) { render_frame(false, NULL); }

static double now_ms(void) {
  LARGE_INTEGER f, t;
  QueryPerformanceFrequency(&f);
  QueryPerformanceCounter(&t);
  return (double)t.QuadPart * 1000.0 / (double)f.QuadPart;
}

static int by_value(const void *a, const void *b) {
  double x = *(const double *)a, y = *(const double *)b;
  return x < y ? -1 : x > y;
}

/* Type a character, then run the main loop until a frame made after the echo
 * has been handed to Windows. Excludes the compositor and the screen. */
static void latency(int keys) {
  static double took[1000];
  int n = 0;
  Pane *p = focused_pane();
  if (!p || !IsWindowVisible(app.hwnd)) { note("FAIL latency needs show"); failures++; return; }
  if (keys > 1000) keys = 1000;
  for (int i = 0; i < keys; i++) {
    double settle = now_ms() + 40; /* let the previous echo finish */
    while (now_ms() < settle) app_step(5, NULL);
    LONG seq = p->output_seq;
    double t0 = now_ms();
    input_text(L"x", 1);
    while (p->output_seq == seq && now_ms() - t0 < 1000) app_step(1, NULL);
    render_stats(true);
    app_redraw();
    while (!render_stats(false).frames && now_ms() - t0 < 1000) app_step(1, NULL);
    took[n++] = now_ms() - t0;
    input_text(L"\b", 1);
  }
  if (!n) return;
  qsort(took, (size_t)n, sizeof *took, by_value);
  note("latency %d keys: median %.2f ms, 90%% %.2f ms, max %.2f ms (key to present)",
       n, took[n / 2], took[n * 9 / 10], took[n - 1]);
}

static void mouse(UINT msg, int x, int y) {
  at.x = x;
  at.y = y;
  mouse_message(app.hwnd, msg, 0, MAKELPARAM(x, y));
}

static int has_selection_locked(Pane *p) {
  GhosttySelection sel;
  return ghostty_terminal_get(p->term, GHOSTTY_TERMINAL_DATA_SELECTION, &sel) == GHOSTTY_SUCCESS;
}

static void describe(char *out, size_t cap) {
  Pane *p = focused_pane();
  int panes = app.ntabs ? layout_count(&cur_tab()->layout) : 0;
  GhosttyTerminalScrollbar sb = { 0 };
  if (!p) {
    _snprintf_s(out, cap, _TRUNCATE, "info tabs=%d", app.ntabs);
    return;
  }
  /* the search bar's counter, as one word: off, -, 3/300, no-match, ... */
  char found[48] = "off";
  if (find_pane()) {
    wchar_t needle[64], count[48];
    find_describe(needle, 64, count, 48);
    const wchar_t *text = count[0] ? count : L"-";
    size_t n = 0; /* digits and plain words: narrowing loses nothing */
    for (; n + 1 < sizeof found && text[n]; n++) found[n] = text[n] == L' ' ? '-' : (char)text[n];
    found[n] = 0;
  }
  pane_lock(p);
  ghostty_terminal_get(p->term, GHOSTTY_TERMINAL_DATA_SCROLLBAR, &sb);
  const StatusRecord *r = status_top(&p->meta.status);
  _snprintf_s(out, cap, _TRUNCATE,
              "info tabs=%d tab=%d panes=%d size=%dx%d cell=%dx%d scroll=%llu/%llu selection=%d atlas=%d rebuilds=%u "
              "find=%s copy=%d status=%s msg=%s",
              app.ntabs, app.cur + 1, panes, p->cols, p->rows, app.cell_w, app.cell_h,
              (unsigned long long)sb.offset, (unsigned long long)sb.total, has_selection_locked(p), gpu_atlas_size(),
              render_rebuilds(), found, copy_pane() != 0,
              r ? status_name(r->state) : "none", r ? r->msg : "");
  pane_unlock(p);
}

/* Commands that exist for tests; false if `cmd` is not one of them. */
static bool test_command(const char *cmd, char *arg) {
  POINT to;
  if (!strcmp(cmd, "feed")) {
    size_t len = unescape(arg);
    Pane *p = focused_pane();
    if (p) {
      pane_lock(p);
      ghostty_terminal_vt_write(p->term, (const uint8_t *)arg, len);
      InterlockedIncrement(&p->output_seq);
      pane_unlock(p);
      app_redraw();
    }
  } else if (!strcmp(cmd, "forget")) {
    nsent = 0;
  } else if (!strcmp(cmd, "sent")) {
    char what[600];
    _snprintf_s(what, sizeof what, _TRUNCATE, "sent %s", arg);
    size_t len = unescape(arg);
    verdict(len == nsent && !memcmp(arg, sent, len), what, visible(sent, nsent));
    nsent = 0;
  } else if (!strcmp(cmd, "copied")) {
    unescape(arg);
    same_wide("copied", input_last_copy(), arg);
  } else if (!strcmp(cmd, "openedis")) {
    same_wide("openedis", mouse_last_url(), arg);
  } else if (!strcmp(cmd, "check")) {
    char info[512], what[600], want[300];
    describe(info, sizeof info);
    _snprintf_s(what, sizeof what, _TRUNCATE, "check %s", arg);
    _snprintf_s(want, sizeof want, _TRUNCATE, " %s ", arg);
    strcat_s(info, sizeof info, " ");
    verdict(strstr(info, want) != NULL, what, info);
  } else if (!strcmp(cmd, "focus")) {
    SendMessageW(app.hwnd, atoi(arg) ? WM_SETFOCUS : WM_KILLFOCUS, 0, 0);
  } else if (!strcmp(cmd, "down") || !strcmp(cmd, "up")) {
    bool down = cmd[0] == 'd';
    UINT msg = down ? WM_LBUTTONDOWN : WM_LBUTTONUP;
    char *rest = strchr(arg, ' ');
    if (rest) *rest++ = 0;
    if (!strcmp(arg, "right")) msg = down ? WM_RBUTTONDOWN : WM_RBUTTONUP;
    else if (!strcmp(arg, "middle")) msg = down ? WM_MBUTTONDOWN : WM_MBUTTONUP;
    paint_now();
    if (rest && point(rest, &to)) mouse(msg, to.x, to.y);
    else verdict(false, "down/up", "no position");
  } else if (!strcmp(cmd, "nudge")) {
    int dx = 0, dy = 0;
    if (sscanf_s(arg, "%d %d", &dx, &dy) == 2) mouse(WM_MOUSEMOVE, at.x + dx, at.y + dy);
  } else if (!strcmp(cmd, "titled")) {
    wchar_t title[300] = L"";
    GetWindowTextW(app.hwnd, title, 300);
    same_wide("titled", title, arg);
  } else if (!strcmp(cmd, "drop")) {
    /* what the shell hands a window: a header, then the names, each ended */
    char *paths = strchr(arg, ' ');
    paths = paths ? strchr(paths + 1, ' ') : NULL;
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, sizeof(DROPFILES) + 2048 * sizeof(wchar_t));
    DROPFILES *d = mem ? GlobalLock(mem) : NULL;
    if (paths) *paths++ = 0;
    if (!d || !paths || !point(arg, &to)) { verdict(false, "drop", "X Y PATH"); return true; }
    d->pFiles = sizeof *d;
    d->pt = to;
    d->fWide = TRUE;
    wchar_t *names = (wchar_t *)(d + 1);
    int n = MultiByteToWideChar(CP_UTF8, 0, paths, -1, names, 2046);
    for (int i = 0; i < n; i++)
      if (names[i] == L'|') names[i] = 0;
    GlobalUnlock(mem);
    paint_now();
    mouse_message(app.hwnd, WM_DROPFILES, (WPARAM)mem, 0); /* frees it */
  } else if (!strcmp(cmd, "capturelost")) {
    mouse_message(app.hwnd, WM_CAPTURECHANGED, 0, 0);
  } else if (!strcmp(cmd, "unicode")) {
    /* SendInput's Unicode keys: one key press per UTF-16 unit */
    uint32_t cp = (uint32_t)strtoul(arg, NULL, 16);
    wchar_t units[2] = { (wchar_t)cp, 0 };
    int n = 1;
    if (cp >= 0x10000) {
      units[0] = (wchar_t)(0xD800 + ((cp - 0x10000) >> 10));
      units[1] = (wchar_t)(0xDC00 + ((cp - 0x10000) & 0x3FF));
      n = 2;
    }
    for (int i = 0; i < n; i++) {
      PostMessageW(app.hwnd, WM_CHAR, units[i], 0);
      input_message(app.hwnd, WM_KEYDOWN, VK_PACKET, 0);
    }
  } else {
    return false;
  }
  return true;
}

static void run_line(char *line) {
  char *arg = strchr(line, ' ');
  if (arg) *arg++ = 0;
  else arg = line + strlen(line);
  wchar_t wide[MAX_PATH];
  MultiByteToWideChar(CP_UTF8, 0, arg, -1, wide, MAX_PATH);
  wide[MAX_PATH - 1] = 0;
  int a = 0, b = 0;
  POINT from, to;
  const char *rest;

  if (test_command(line, arg)) return;
  if (!strcmp(line, "wait")) wait_until = GetTickCount64() + (ULONGLONG)atoi(arg);
  else if (!strcmp(line, "type")) {
    unescape(arg);
    wchar_t text[512];
    int n = MultiByteToWideChar(CP_UTF8, 0, arg, -1, text, 512) - 1;
    for (int i = 0; i < n; i += 8) input_text(text + i, n - i < 8 ? n - i : 8);
  } else if (!strcmp(line, "key")) send_key(arg);
  else if (!strcmp(line, "expect")) {
    strncpy_s(expecting, sizeof expecting, arg, _TRUNCATE);
    expect_deadline = GetTickCount64() + 20000;
  } else if (!strcmp(line, "set")) {
    char *value = strchr(arg, ' ');
    if (value) *value++ = 0;
    int i = settings_find(arg);
    if (i >= 0 && value && settings_parse_value(&app.set, i, value, strlen(value))) app_settings_changed();
    else { note("FAIL set %s", arg); failures++; }
  } else if (!strcmp(line, "shot")) {
    if (!render_frame(false, wide)) { note("FAIL shot %s", arg); failures++; }
  } else if (!strcmp(line, "dump")) {
    size_t len = 0;
    uint8_t *text = screen_text(&len);
    FILE *f = NULL;
    if (text && !_wfopen_s(&f, wide, L"wb") && f) { fwrite(text, 1, len, f); fclose(f); }
    if (text) ghostty_free(NULL, text, len);
  } else if (!strcmp(line, "size") && sscanf_s(arg, "%d %d", &a, &b) == 2) {
    SetWindowPos(app.hwnd, NULL, 0, 0, a, b, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
  } else if (!strcmp(line, "click") && point(arg, &from)) {
    paint_now();
    mouse(WM_LBUTTONDOWN, from.x, from.y);
    mouse(WM_LBUTTONUP, from.x, from.y);
  } else if (!strcmp(line, "hover") && point(arg, &from)) {
    paint_now();
    if (from.x < 0) mouse(WM_MOUSELEAVE, 0, 0);
    else mouse(WM_MOUSEMOVE, from.x, from.y);
  } else if (!strcmp(line, "drag") && (rest = point(arg, &from)) != NULL && point(rest + 1, &to)) {
    paint_now();
    mouse(WM_LBUTTONDOWN, from.x, from.y);
    mouse(WM_MOUSEMOVE, to.x, to.y);
    mouse(WM_LBUTTONUP, to.x, to.y);
  } else if (!strcmp(line, "wheel")) {
    Pane *p = focused_pane();
    if (p) {
      POINT pt = { p->grid.x + p->grid.w / 2, p->grid.y + p->grid.h / 2 };
      ClientToScreen(app.hwnd, &pt);
      mouse_message(app.hwnd, WM_MOUSEWHEEL, MAKEWPARAM(0, (WORD)(short)(atoi(arg) * WHEEL_DELTA)), MAKELPARAM(pt.x, pt.y));
    }
  } else if (!strcmp(line, "ctrl")) {
    BYTE keys[256];
    if (GetKeyboardState(keys)) {
      keys[VK_CONTROL] = atoi(arg) ? 0x80 : 0;
      SetKeyboardState(keys);
    }
    app_redraw();
  } else if (!strcmp(line, "opened")) {
    char url[4096] = "";
    WideCharToMultiByte(CP_UTF8, 0, mouse_last_url(), -1, url, sizeof url - 1, NULL, NULL);
    note("opened %s", url);
  } else if (!strcmp(line, "clip")) {
    char utf8[8192] = "";
    WideCharToMultiByte(CP_UTF8, 0, input_last_copy(), -1, utf8, sizeof utf8 - 1, NULL, NULL);
    note("clip [%s]", utf8);
  } else if (!strcmp(line, "searched")) {
    /* type into the search bar and run the search to the end */
    wchar_t needle[64], count[48];
    double t0 = now_ms();
    input_text(wide, (int)wcslen(wide));
    int turns = 0;
    double longest = 0;
    for (bool more = true; more; turns++) {
      double t = now_ms();
      more = find_pump();
      if (now_ms() - t > longest) longest = now_ms() - t;
    }
    double done = now_ms();
    find_step(true);
    find_describe(needle, 64, count, 48);
    char shown[48] = "";
    WideCharToMultiByte(CP_UTF8, 0, count, -1, shown, sizeof shown - 1, NULL, NULL);
    note("searched %s: %.1f ms in %d turns (longest %.1f), next match %.2f ms, at %s", arg, done - t0, turns,
         longest, now_ms() - done, shown);
  } else if (!strcmp(line, "info")) {
    char info[512];
    describe(info, sizeof info);
    note("%s", info);
  } else if (!strcmp(line, "bench")) {
    int count = atoi(arg) > 0 ? atoi(arg) : 100;
    paint_now();
    gpu_wait_idle();
    render_stats(true);
    double t0 = now_ms();
    for (int i = 0; i < count; i++) {
      paint_now();
      gpu_wait_idle();
    }
    double each = (now_ms() - t0) / count;
    RenderStats s = render_stats(true);
    Pane *p = focused_pane();
    note("bench %d frames at %dx%d cells, %u quads: %.3f ms each including the GPU; cpu p50 %.3f p99 %.3f max %.3f",
         count, p ? p->cols : 0, p ? p->rows : 0, gpu_last_quads(), each, s.p50, s.p99, s.max);
  } else if (!strcmp(line, "stats")) {
    RenderStats s = render_stats(true);
    note("stats %u frames: cpu p50 %.3f p99 %.3f max %.3f ms (%s)", s.frames, s.p50, s.p99, s.max, gpu_name());
  } else if (!strcmp(line, "show")) {
    ShowWindow(app.hwnd, SW_SHOWNOACTIVATE);
    SetWindowPos(app.hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    app_redraw();
  } else if (!strcmp(line, "fps")) {
    /* how fast do back to back presents go? the refresh rate, if paced */
    int count = atoi(arg) > 0 ? atoi(arg) : 300;
    double waited = 0, presented = 0, t0 = now_ms();
    for (int i = 0; i < count; i++) {
      double before = now_ms();
      DWORD r = WaitForSingleObject(gpu_waitable(), 1000);
      double after = now_ms();
      if (r != WAIT_OBJECT_0) { note("FAIL fps wait"); failures++; break; }
      render_frame(true, NULL);
      waited += after - before;
      presented += now_ms() - after;
    }
    double took = now_ms() - t0;
    DEVMODEW dm = { .dmSize = sizeof dm };
    MONITORINFOEXW mi = { .cbSize = sizeof mi };
    GetMonitorInfoW(MonitorFromWindow(app.hwnd, MONITOR_DEFAULTTONEAREST), (MONITORINFO *)&mi);
    EnumDisplaySettingsW(mi.szDevice, ENUM_CURRENT_SETTINGS, &dm);
    note("fps %.0f over %d frames (monitor %lu Hz): wait %.3f ms, frame+present %.3f ms",
         count * 1000.0 / took, count, dm.dmDisplayFrequency, waited / count, presented / count);
  } else if (!strcmp(line, "latency")) {
    latency(atoi(arg) > 0 ? atoi(arg) : 50);
  } else if (!strcmp(line, "devicelost")) {
    gpu_lose_device();
    app_redraw();
  } else if (!strcmp(line, "quit")) PostMessageW(app.hwnd, WM_CLOSE, 0, 0);
  else { note("FAIL unknown command %s", line); failures++; }
}

bool script_tick(void) {
  static bool running; /* latency pumps messages, which brings the timer back */
  if (running) return true;
  if (!source) return false;
  if (expecting[0]) {
    if (screen_contains(expecting)) note("ok   expect %s", expecting);
    else if (GetTickCount64() < expect_deadline) return true;
    else { note("FAIL expect %s", expecting); failures++; }
    expecting[0] = 0;
  }
  if (GetTickCount64() < wait_until) return true;
  while (*cursor == '\r' || *cursor == '\n') cursor++;
  if (!*cursor) {
    PostMessageW(app.hwnd, WM_CLOSE, 0, 0);
    source = NULL;
    return false;
  }
  char line[600];
  size_t n = strcspn(cursor, "\r\n");
  size_t copy = n < sizeof line - 1 ? n : sizeof line - 1;
  memcpy(line, cursor, copy);
  line[copy] = 0;
  cursor += n;
  running = true;
  if (line[0] && line[0] != '#') run_line(line);
  running = false;
  return true;
}
