/* pane.c - one terminal: ConPTY + process + libghostty-vt + its two threads. */
#include "berth.h"
#include <stdlib.h>
#include <string.h>

#define INPUT_QUEUE_MAX (64u * 1024u * 1024u)

static Pane *panes[MAX_PANES];
static HWND main_window;
static int next_id = 1;

Pane *pane_by_id(int id) {
  for (int i = 0; i < MAX_PANES; i++)
    if (panes[i] && panes[i]->id == id) return panes[i];
  return NULL;
}

void pane_lock(Pane *p) {
  InterlockedIncrement(&p->ui_waiting);
  AcquireSRWLockExclusive(&p->lock);
  InterlockedDecrement(&p->ui_waiting);
}
void pane_unlock(Pane *p) { ReleaseSRWLockExclusive(&p->lock); }

/* ------------------------------------------------------------------ writing */
void pane_write(Pane *p, const void *data, size_t len) {
  if (!len) return;
  EnterCriticalSection(&p->qlock);
  if (!p->qstop && len <= INPUT_QUEUE_MAX - p->qlen) {
    if (p->qlen + len > p->qcap) {
      size_t cap = p->qcap ? p->qcap : 4096;
      while (cap < p->qlen + len) cap *= 2;
      uint8_t *grown = realloc(p->q, cap);
      if (grown) { p->q = grown; p->qcap = cap; }
    }
    if (p->qlen + len <= p->qcap) {
      memcpy(p->q + p->qlen, data, len);
      p->qlen += len;
      WakeConditionVariable(&p->qcv);
    }
  }
  LeaveCriticalSection(&p->qlock);
}

static DWORD WINAPI writer_main(LPVOID arg) {
  Pane *p = arg;
  for (;;) {
    EnterCriticalSection(&p->qlock);
    while (!p->qlen && !p->qstop) SleepConditionVariableCS(&p->qcv, &p->qlock, INFINITE);
    if (p->qstop) { LeaveCriticalSection(&p->qlock); break; }
    uint8_t *buf = p->q;
    size_t len = p->qlen;
    p->q = NULL;
    p->qlen = p->qcap = 0;
    LeaveCriticalSection(&p->qlock);

    for (size_t off = 0; off < len;) {
      size_t left = len - off;
      DWORD chunk = left > 0x10000u ? 0x10000u : (DWORD)left, done = 0;
      if (!WriteFile(p->in_w, buf + off, chunk, &done, NULL) || !done) break;
      off += done;
    }
    free(buf);
  }
  return 0;
}

/* ------------------------------------------------------------------ callbacks
 * All of these run inside vt_write, on the reader thread, with the lock held. */
static void post_meta(Pane *p) {
  if (InterlockedExchange(&p->meta_posted, 1) == 0)
    PostMessageW(main_window, WM_APP_META, (WPARAM)p->id, 0);
}

static void on_write_pty(GhosttyTerminal t, void *ud, const uint8_t *data, size_t len) {
  (void)t;
  pane_write(ud, data, len);
}

static void utf8_to_wide(const uint8_t *s, size_t len, wchar_t *out, int cap) {
  if (len > 4096) len = 4096;
  /* shorten until it fits; a title does not need to be exact */
  while (len) {
    int n = MultiByteToWideChar(CP_UTF8, 0, (const char *)s, (int)len, out, cap - 1);
    if (n > 0) { out[n] = 0; return; }
    len /= 2;
  }
  out[0] = 0;
}

static void on_title(GhosttyTerminal t, void *ud) {
  Pane *p = ud;
  GhosttyString s = { 0 };
  if (ghostty_terminal_get(t, GHOSTTY_TERMINAL_DATA_TITLE, &s) != GHOSTTY_SUCCESS) return;
  utf8_to_wide(s.ptr, s.len, p->title, 256);
  post_meta(p);
}

static void on_status(GhosttyTerminal t, void *ud, const GhosttyTerminalProgramStatus *r) {
  (void)t;
  Pane *p = ud;
  StatusReport rep = { 0 };
  switch (r->state) {
    case GHOSTTY_PROGRAM_STATUS_STATE_IDLE: rep.state = ST_IDLE; break;
    case GHOSTTY_PROGRAM_STATUS_STATE_WORKING: rep.state = ST_WORKING; break;
    case GHOSTTY_PROGRAM_STATUS_STATE_DONE: rep.state = ST_DONE; break;
    case GHOSTTY_PROGRAM_STATUS_STATE_BLOCKED: rep.state = ST_BLOCKED; break;
    case GHOSTTY_PROGRAM_STATUS_STATE_ERROR: rep.state = ST_ERROR; break;
    case GHOSTTY_PROGRAM_STATUS_STATE_CLEAR: rep.state = ST_NONE; break;
    default: return;
  }
  rep.kind = r->kind == GHOSTTY_PROGRAM_STATUS_KIND_PERMISSION ? SK_PERMISSION
           : r->kind == GHOSTTY_PROGRAM_STATUS_KIND_QUESTION ? SK_QUESTION
           : r->kind == GHOSTTY_PROGRAM_STATUS_KIND_AUTH ? SK_AUTH : SK_NONE;
  rep.progress = r->progress;
  rep.id = (StatusStr){ (const char *)r->id.ptr, r->id.len };
  rep.app = (StatusStr){ (const char *)r->app.ptr, r->app.len };
  rep.title = (StatusStr){ (const char *)r->title.ptr, r->title.len };
  rep.msg = (StatusStr){ (const char *)r->message.ptr, r->message.len };
  status_apply(&p->status, &rep);
  if (rep.state == ST_BLOCKED || rep.state == ST_DONE || rep.state == ST_ERROR) p->flash_wanted = true;
  post_meta(p);
}

static void on_progress(GhosttyTerminal t, void *ud, const GhosttyTerminalProgressReport *r) {
  (void)t;
  Pane *p = ud;
  if (r->state == GHOSTTY_TERMINAL_PROGRESS_STATE_REMOVE) p->progress_9_4 = -1;
  else if (r->state == GHOSTTY_TERMINAL_PROGRESS_STATE_INDETERMINATE) p->progress_9_4 = 101;
  else p->progress_9_4 = r->progress >= 0 && r->progress <= 100 ? r->progress : 101;
  post_meta(p);
}

static void on_prompt(GhosttyTerminal t, void *ud, const GhosttyTerminalSemanticPrompt *ev) {
  (void)t;
  Pane *p = ud;
  if (ev->kind != GHOSTTY_SEMANTIC_PROMPT_PROMPT_START) return;
  status_end_of_program(&p->status);
  p->progress_9_4 = -1;
  post_meta(p);
}

static void on_bell(GhosttyTerminal t, void *ud) {
  (void)t;
  Pane *p = ud;
  p->bell = true;
  post_meta(p);
}

static void on_notify(GhosttyTerminal t, void *ud, const GhosttyTerminalDesktopNotification *n) {
  (void)t; (void)n;
  Pane *p = ud;
  p->flash_wanted = true;
  p->status.unseen = true;
  post_meta(p);
}

static void on_clipboard(GhosttyTerminal t, void *ud, const GhosttyClipboardWrite *w) {
  (void)t;
  Pane *p = ud;
  GhosttyClipboardWriteReply reply = GHOSTTY_INIT_SIZED(GhosttyClipboardWriteReply);
  reply.result = GHOSTTY_CLIPBOARD_WRITE_RESULT_DENIED;
  /* Setting read without a UI call; it is a plain int that only the UI thread writes. */
  if (app.set.clipboard_write) {
    reply.result = GHOSTTY_CLIPBOARD_WRITE_RESULT_UNSUPPORTED;
    for (size_t i = 0; i < w->contents_len; i++) {
      GhosttyString mime = w->contents[i].mime, data = w->contents[i].data;
      if (mime.len < 10 || memcmp(mime.ptr, "text/plain", 10) != 0) continue;
      if (data.len > 1024 * 1024) { reply.result = GHOSTTY_CLIPBOARD_WRITE_RESULT_INVALID_DATA; break; }
      int n = data.len ? MultiByteToWideChar(CP_UTF8, 0, (const char *)data.ptr, (int)data.len, NULL, 0) : 0;
      wchar_t *text = n >= 0 ? malloc(((size_t)n + 1) * sizeof *text) : NULL;
      if (!text) { reply.result = GHOSTTY_CLIPBOARD_WRITE_RESULT_IO_ERROR; break; }
      if (n) MultiByteToWideChar(CP_UTF8, 0, (const char *)data.ptr, (int)data.len, text, n);
      text[n] = 0;
      free(p->pending_clip);
      p->pending_clip = text;
      reply.result = GHOSTTY_CLIPBOARD_WRITE_RESULT_SUCCESS;
      post_meta(p);
      break;
    }
  }
  if (w->reply) w->reply(w, &reply);
}

static GhosttyString on_xtversion(GhosttyTerminal t, void *ud) {
  (void)t; (void)ud;
  return (GhosttyString){ (const uint8_t *)"berth 0.1", 9 };
}

static bool on_color_scheme(GhosttyTerminal t, void *ud, GhosttyColorScheme *out) {
  (void)t; (void)ud;
  uint32_t bg = theme_get(app.set.theme)->bg;
  unsigned lum = ((bg >> 16) & 255) * 3 + ((bg >> 8) & 255) * 6 + (bg & 255);
  *out = lum > 1280 ? GHOSTTY_COLOR_SCHEME_LIGHT : GHOSTTY_COLOR_SCHEME_DARK;
  return true;
}

static bool on_size(GhosttyTerminal t, void *ud, GhosttySizeReportSize *out) {
  (void)ud;
  uint16_t cols = 0, rows = 0;
  uint32_t w = 0, h = 0;
  if (ghostty_terminal_get(t, GHOSTTY_TERMINAL_DATA_COLS, &cols) != GHOSTTY_SUCCESS) return false;
  if (ghostty_terminal_get(t, GHOSTTY_TERMINAL_DATA_ROWS, &rows) != GHOSTTY_SUCCESS) return false;
  ghostty_terminal_get(t, GHOSTTY_TERMINAL_DATA_WIDTH_PX, &w);
  ghostty_terminal_get(t, GHOSTTY_TERMINAL_DATA_HEIGHT_PX, &h);
  out->columns = cols;
  out->rows = rows;
  out->cell_width = cols ? w / cols : 0;
  out->cell_height = rows ? h / rows : 0;
  return true;
}

static void on_render_hold(GhosttyTerminal t, void *ud, bool held) {
  (void)t;
  Pane *p = ud;
  p->render_held = held;
  p->held_since = GetTickCount64();
}

/* ------------------------------------------------------------------ reader */
static DWORD WINAPI reader_main(LPVOID arg) {
  Pane *p = arg;
  uint8_t *buf = malloc(64 * 1024);
  DWORD n = 0;
  if (!buf) return 1;
  while (ReadFile(p->out_r, buf, 64 * 1024, &n, NULL) && n) {
    /* SRW locks are not fair: step aside so a flood cannot starve painting. */
    while (InterlockedCompareExchange(&p->ui_waiting, 0, 0)) SwitchToThread();
    AcquireSRWLockExclusive(&p->lock);
    ghostty_terminal_vt_write(p->term, buf, n);
    InterlockedIncrement(&p->output_seq);
    ReleaseSRWLockExclusive(&p->lock);
    if (InterlockedExchange(&p->output_posted, 1) == 0)
      PostMessageW(main_window, WM_APP_OUTPUT, (WPARAM)p->id, 0);
  }
  free(buf);
  return 0;
}

static void CALLBACK on_process_exit(PVOID arg, BOOLEAN timed_out) {
  (void)timed_out;
  Pane *p = arg;
  PostMessageW(main_window, WM_APP_EXIT, (WPARAM)p->id, 0);
}

/* ------------------------------------------------------------------ settings */
static GhosttyColorRgb rgb_of(uint32_t c) {
  return (GhosttyColorRgb){ (uint8_t)(c >> 16), (uint8_t)(c >> 8), (uint8_t)c };
}

void pane_apply_settings(Pane *p, const Settings *s) {
  const Theme *th = theme_get(s->theme);
  GhosttyColorRgb fg = rgb_of(th->fg), bg = rgb_of(th->bg), cur = rgb_of(th->cursor);
  GhosttyColorRgb pal[256];
  ghostty_color_palette_default(pal);
  for (int i = 0; i < 16; i++) pal[i] = rgb_of(th->ansi[i]);
  GhosttyCursorStyle style = s->cursor_style == CUR_BAR ? GHOSTTY_CURSOR_STYLE_BAR
                           : s->cursor_style == CUR_UNDERLINE ? GHOSTTY_CURSOR_STYLE_UNDERLINE
                           : s->cursor_style == CUR_HOLLOW ? GHOSTTY_CURSOR_STYLE_BLOCK_HOLLOW
                           : GHOSTTY_CURSOR_STYLE_BLOCK;
  bool blink = s->cursor_blink != 0;
  pane_lock(p);
  ghostty_terminal_set(p->term, GHOSTTY_TERMINAL_OPT_COLOR_FOREGROUND, &fg);
  ghostty_terminal_set(p->term, GHOSTTY_TERMINAL_OPT_COLOR_BACKGROUND, &bg);
  ghostty_terminal_set(p->term, GHOSTTY_TERMINAL_OPT_COLOR_CURSOR, &cur);
  ghostty_terminal_set(p->term, GHOSTTY_TERMINAL_OPT_COLOR_PALETTE, pal);
  ghostty_terminal_set(p->term, GHOSTTY_TERMINAL_OPT_DEFAULT_CURSOR_STYLE, &style);
  ghostty_terminal_set(p->term, GHOSTTY_TERMINAL_OPT_DEFAULT_CURSOR_BLINK, &blink);
  /* DECSCUSR 0 re-applies the new default to the live cursor */
  ghostty_terminal_vt_write(p->term, (const uint8_t *)"\x1b[0 q", 5);
  pane_unlock(p);
}

/* ------------------------------------------------------------------ lifetime */
static bool spawn(Pane *p, const wchar_t *cmdline, int cols, int rows) {
  HANDLE in_r = NULL, out_w = NULL;
  LPPROC_THREAD_ATTRIBUTE_LIST attrs = NULL;
  bool ok = false;
  PROCESS_INFORMATION pi = { 0 };

  if (!CreatePipe(&in_r, &p->in_w, NULL, 0)) goto cleanup;
  if (!CreatePipe(&p->out_r, &out_w, NULL, 1u << 20)) goto cleanup; /* default is only 4 kB */
  COORD size = { (SHORT)cols, (SHORT)rows };
  if (FAILED(CreatePseudoConsole(size, in_r, out_w, 0, &p->pc))) { p->pc = NULL; goto cleanup; }

  SIZE_T n = 0;
  InitializeProcThreadAttributeList(NULL, 1, 0, &n);
  attrs = malloc(n);
  if (!attrs || !InitializeProcThreadAttributeList(attrs, 1, 0, &n)) { free(attrs); attrs = NULL; goto cleanup; }
  if (!UpdateProcThreadAttribute(attrs, 0, PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE, p->pc, sizeof p->pc, NULL, NULL))
    goto cleanup;

  STARTUPINFOEXW si = { 0 };
  si.StartupInfo.cb = sizeof si;
  si.lpAttributeList = attrs;
  /* Null std handles: otherwise a parent with redirected output leaks it into the child. */
  si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;

  wchar_t cmd[1024];
  if (wcslen(cmdline) >= 1024) goto cleanup;
  wcscpy_s(cmd, 1024, cmdline); /* CreateProcess may write to it */
  wchar_t home[MAX_PATH];
  DWORD hn = GetEnvironmentVariableW(L"USERPROFILE", home, MAX_PATH);

  if (!CreateProcessW(NULL, cmd, NULL, NULL, FALSE, EXTENDED_STARTUPINFO_PRESENT | CREATE_SUSPENDED,
                      NULL, hn && hn < MAX_PATH ? home : NULL, &si.StartupInfo, &pi))
    goto cleanup;
  p->proc = pi.hProcess;

  /* The job takes the whole process tree down with the pane. */
  p->job = CreateJobObjectW(NULL, NULL);
  if (p->job) {
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION li = { 0 };
    li.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (SetInformationJobObject(p->job, JobObjectExtendedLimitInformation, &li, sizeof li))
      AssignProcessToJobObject(p->job, pi.hProcess);
  }
  ResumeThread(pi.hThread);
  ok = true;

cleanup:
  if (pi.hThread) CloseHandle(pi.hThread);
  if (attrs) { DeleteProcThreadAttributeList(attrs); free(attrs); }
  if (in_r) CloseHandle(in_r);
  if (out_w) CloseHandle(out_w);
  return ok;
}

bool pane_create(Pane **out, HWND hwnd, const wchar_t *cmdline, int cols, int rows,
                 int cell_w, int cell_h, const Settings *s) {
  int slot = -1;
  for (int i = 0; i < MAX_PANES; i++)
    if (!panes[i]) { slot = i; break; }
  if (slot < 0) return false;
  Pane *p = calloc(1, sizeof *p);
  if (!p) return false;
  main_window = hwnd;
  p->id = next_id++;
  p->progress_9_4 = -1;
  InitializeSRWLock(&p->lock);
  InitializeCriticalSection(&p->qlock);
  InitializeConditionVariable(&p->qcv);
  panes[slot] = p;

  if (cols < 2) cols = 2;
  if (rows < 1) rows = 1;
  p->cols = cols;
  p->rows = rows;
  if (ghostty_terminal_new(NULL, &p->term, (uint16_t)cols, (uint16_t)rows) != GHOSTTY_SUCCESS) goto fail;
  if (ghostty_render_state_new(NULL, &p->rs) != GHOSTTY_SUCCESS) goto fail;
  if (ghostty_render_state_row_iterator_new(NULL, &p->rows_it) != GHOSTTY_SUCCESS) goto fail;
  if (ghostty_render_state_row_cells_new(NULL, &p->cells) != GHOSTTY_SUCCESS) goto fail;

  static const struct { GhosttyTerminalOption opt; const void *fn; } callbacks[] = {
    { GHOSTTY_TERMINAL_OPT_WRITE_PTY, (const void *)on_write_pty },
    { GHOSTTY_TERMINAL_OPT_TITLE_CHANGED, (const void *)on_title },
    { GHOSTTY_TERMINAL_OPT_PROGRAM_STATUS, (const void *)on_status },
    { GHOSTTY_TERMINAL_OPT_PROGRESS_REPORT, (const void *)on_progress },
    { GHOSTTY_TERMINAL_OPT_SEMANTIC_PROMPT, (const void *)on_prompt },
    { GHOSTTY_TERMINAL_OPT_BELL, (const void *)on_bell },
    { GHOSTTY_TERMINAL_OPT_DESKTOP_NOTIFICATION, (const void *)on_notify },
    { GHOSTTY_TERMINAL_OPT_CLIPBOARD_WRITE, (const void *)on_clipboard },
    { GHOSTTY_TERMINAL_OPT_XTVERSION, (const void *)on_xtversion },
    { GHOSTTY_TERMINAL_OPT_COLOR_SCHEME, (const void *)on_color_scheme },
    { GHOSTTY_TERMINAL_OPT_SIZE, (const void *)on_size },
    { GHOSTTY_TERMINAL_OPT_RENDER_HOLD, (const void *)on_render_hold },
  };
  ghostty_terminal_set(p->term, GHOSTTY_TERMINAL_OPT_USERDATA, p);
  for (size_t i = 0; i < sizeof callbacks / sizeof callbacks[0]; i++)
    if (ghostty_terminal_set(p->term, callbacks[i].opt, callbacks[i].fn) != GHOSTTY_SUCCESS) goto fail;

  static const size_t lines[] = { 1000, 10000, 100000, 0 };
  size_t max_lines = lines[s->scrollback >= 0 && s->scrollback < 4 ? s->scrollback : 1];
  size_t max_bytes = max_lines ? (size_t)64 * 1024 * 1024 : 0; /* library default is only 10 kB */
  ghostty_terminal_set(p->term, GHOSTTY_TERMINAL_OPT_SCROLLBACK_MAX_BYTES, &max_bytes);
  if (max_lines) ghostty_terminal_set(p->term, GHOSTTY_TERMINAL_OPT_SCROLLBACK_MAX_LINES, &max_lines);
  ghostty_terminal_resize(p->term, (uint16_t)cols, (uint16_t)rows, (uint32_t)cell_w, (uint32_t)cell_h);
  pane_apply_settings(p, s);

  if (!spawn(p, cmdline, cols, rows)) goto fail;
  p->reader = CreateThread(NULL, 0, reader_main, p, 0, NULL);
  p->writer = CreateThread(NULL, 0, writer_main, p, 0, NULL);
  if (!p->reader || !p->writer) goto fail;
  if (!RegisterWaitForSingleObject(&p->exit_wait, p->proc, on_process_exit, p, INFINITE, WT_EXECUTEONLYONCE))
    goto fail;
  *out = p;
  return true;

fail:
  pane_destroy(p);
  return false;
}

void pane_destroy(Pane *p) {
  if (!p) return;
  /* waits for a running exit callback, which still uses p */
  if (p->exit_wait && !UnregisterWaitEx(p->exit_wait, INVALID_HANDLE_VALUE))
    OutputDebugStringW(L"berth: UnregisterWaitEx failed\n");

  EnterCriticalSection(&p->qlock);
  p->qstop = true;
  WakeConditionVariable(&p->qcv);
  LeaveCriticalSection(&p->qlock);

  if (p->job) CloseHandle(p->job); /* kills the tree */
  /* The reader keeps draining while the pseudo console closes, then sees EOF. */
  if (p->pc) ClosePseudoConsole(p->pc);
  if (p->reader) {
    while (WaitForSingleObject(p->reader, 50) == WAIT_TIMEOUT) CancelSynchronousIo(p->reader);
    CloseHandle(p->reader);
  }
  if (p->writer) {
    while (WaitForSingleObject(p->writer, 50) == WAIT_TIMEOUT) CancelSynchronousIo(p->writer);
    CloseHandle(p->writer);
  }
  if (p->in_w) CloseHandle(p->in_w);
  if (p->out_r) CloseHandle(p->out_r);
  if (p->proc) CloseHandle(p->proc);

  if (p->anchor) ghostty_tracked_grid_ref_free(p->anchor);
  if (p->cells) ghostty_render_state_row_cells_free(p->cells);
  if (p->rows_it) ghostty_render_state_row_iterator_free(p->rows_it);
  if (p->rs) ghostty_render_state_free(p->rs);
  if (p->term) ghostty_terminal_free(p->term);
  DeleteCriticalSection(&p->qlock);
  free(p->q);
  free(p->pending_clip);
  for (int i = 0; i < MAX_PANES; i++)
    if (panes[i] == p) panes[i] = NULL;
  free(p);
}

void pane_resize(Pane *p, int cols, int rows, int cell_w, int cell_h) {
  if (cols < 2) cols = 2;
  if (rows < 1) rows = 1;
  if (cols > 1000) cols = 1000;
  if (rows > 500) rows = 500;
  bool changed = cols != p->cols || rows != p->rows;
  pane_lock(p);
  ghostty_terminal_resize(p->term, (uint16_t)cols, (uint16_t)rows, (uint32_t)cell_w, (uint32_t)cell_h);
  pane_unlock(p);
  p->cols = cols;
  p->rows = rows;
  if (changed && p->pc) {
    COORD size = { (SHORT)cols, (SHORT)rows };
    ResizePseudoConsole(p->pc, size);
  }
}
