/* pane.c - the window's copy of one terminal. The program itself lives in the
 * session host (host.c): output arrives over the link, input goes back.
 * This copy never answers queries; the host's terminal does that. */
#include "berth.h"
#include "check.h"
#include "client.h"
#include "mirror.h"
#include "script.h"
#include "term.h"
#include <stdlib.h>
#include <string.h>

/* The table is changed only by the UI thread, so only the link's reader thread
 * needs the lock to look something up. Order: table, then pane. */
static SRWLOCK table = SRWLOCK_INIT;
static Pane *panes[MAX_PANES];
static HWND main_window;

Pane *pane_by_id(int id) {
  for (int i = 0; i < MAX_PANES; i++)
    if (panes[i] && panes[i]->id == id) return panes[i];
  return NULL;
}

/* An SRW lock is not recursive: taking one twice hangs without a trace. */
void pane_lock(Pane *p) {
  ASSERT(p->owner != GetCurrentThreadId());
  InterlockedIncrement(&p->ui_waiting);
  AcquireSRWLockExclusive(&p->lock);
  InterlockedDecrement(&p->ui_waiting);
  p->owner = GetCurrentThreadId();
}
void pane_unlock(Pane *p) {
  pane_assert_locked(p);
  p->owner = 0;
  ReleaseSRWLockExclusive(&p->lock);
}
void pane_assert_locked(const Pane *p) { ASSERT(p->owner == GetCurrentThreadId()); }

/* ------------------------------------------------------------------ to the program */
void pane_write(Pane *p, const void *data, size_t len) {
  const uint8_t *d = data;
  if (app.scripted) script_record(data, len);
  while (len) {
    size_t n = len > WIRE_INPUT_CHUNK ? WIRE_INPUT_CHUNK : len;
    WireMsg m = { .type = MSG_INPUT, .id = (uint32_t)p->id };
    client_send(&m, d, n);
    d += n;
    len -= n;
  }
}

/* ------------------------------------------------------------------ callbacks
 * All of these run inside vt_write, with the pane lock held. */
/* One message at a time per pane and kind. If posting fails (a full queue) the
 * flag is cleared again, so the next event retries instead of waiting forever. */
static void post_once(volatile LONG *posted, UINT message, int id) {
  if (InterlockedExchange(posted, 1) == 0 && !PostMessageW(main_window, message, (WPARAM)id, 0))
    InterlockedExchange(posted, 0);
}

static void post_meta(Pane *p) { post_once(&p->meta_posted, WM_APP_META, p->id); }

static void on_title(GhosttyTerminal t, void *ud) {
  Pane *p = ud;
  term_title(t, p->title, 256);
  post_meta(p);
}

static void on_status(GhosttyTerminal t, void *ud, const GhosttyTerminalProgramStatus *r) {
  (void)t;
  Pane *p = ud;
  StatusReport rep;
  if (!term_status_report(r, &rep)) return;
  status_apply(&p->status, &rep);
  if (rep.state == ST_BLOCKED || rep.state == ST_DONE || rep.state == ST_ERROR) p->flash_wanted = true;
  post_meta(p);
}

static void on_progress(GhosttyTerminal t, void *ud, const GhosttyTerminalProgressReport *r) {
  (void)t;
  Pane *p = ud;
  p->progress_9_4 = term_progress(r);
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
      if (mime.len < 10 || memcmp(mime.ptr, "text/plain", 10) != 0 || (mime.len > 10 && mime.ptr[10] != ';')) continue;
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

static void on_render_hold(GhosttyTerminal t, void *ud, bool held) {
  (void)t;
  Pane *p = ud;
  p->render_held = held;
  p->held_since = GetTickCount64();
}

/* ------------------------------------------------------------------ from the program
 * Called on the link's reader thread. */
void pane_apply(const WireMsg *m) {
  AcquireSRWLockShared(&table);
  Pane *p = pane_by_id((int)m->id);
  if (p) {
    /* SRW locks are not fair: step aside so a flood cannot starve painting. */
    while (InterlockedCompareExchange(&p->ui_waiting, 0, 0)) SwitchToThread();
    AcquireSRWLockExclusive(&p->lock);
    p->owner = GetCurrentThreadId();
    mirror_frame(p->term, m);
    InterlockedIncrement(&p->output_seq);
    pane_unlock(p);
    post_once(&p->output_posted, WM_APP_OUTPUT, p->id);
    /* not through post_once: hidden panes have a size too, and there is only
     * ever one answer outstanding */
    if (m->type == MSG_RESIZED) PostMessageW(main_window, WM_APP_SIZED, (WPARAM)p->id, 0);
  }
  ReleaseSRWLockShared(&table);
}

void pane_report_exit(int id, DWORD code) {
  AcquireSRWLockShared(&table);
  Pane *p = pane_by_id(id);
  /* the code travels in the message: exit_code belongs to the UI thread */
  if (p) PostMessageW(main_window, WM_APP_EXIT, (WPARAM)p->id, (LPARAM)code);
  ReleaseSRWLockShared(&table);
}

/* ------------------------------------------------------------------ settings */
void pane_apply_settings(Pane *p, const Settings *s, bool cursor_too) {
  pane_lock(p);
  term_apply_settings(p->term, s, cursor_too);
  pane_unlock(p);
}

/* ------------------------------------------------------------------ lifetime */
static bool hook(Pane *p, GhosttyTerminal term, const Settings *s) {
  static const struct { GhosttyTerminalOption opt; const void *fn; } callbacks[] = {
    { GHOSTTY_TERMINAL_OPT_TITLE_CHANGED, (const void *)on_title },
    { GHOSTTY_TERMINAL_OPT_PROGRAM_STATUS, (const void *)on_status },
    { GHOSTTY_TERMINAL_OPT_PROGRESS_REPORT, (const void *)on_progress },
    { GHOSTTY_TERMINAL_OPT_SEMANTIC_PROMPT, (const void *)on_prompt },
    { GHOSTTY_TERMINAL_OPT_BELL, (const void *)on_bell },
    { GHOSTTY_TERMINAL_OPT_DESKTOP_NOTIFICATION, (const void *)on_notify },
    { GHOSTTY_TERMINAL_OPT_CLIPBOARD_WRITE, (const void *)on_clipboard },
    { GHOSTTY_TERMINAL_OPT_RENDER_HOLD, (const void *)on_render_hold },
  };
  if (ghostty_terminal_set(term, GHOSTTY_TERMINAL_OPT_USERDATA, p) != GHOSTTY_SUCCESS) return false;
  for (size_t i = 0; i < sizeof callbacks / sizeof callbacks[0]; i++)
    if (ghostty_terminal_set(term, callbacks[i].opt, callbacks[i].fn) != GHOSTTY_SUCCESS) return false;
  term_apply_scrollback(term, s);
  return true;
}

static void pane_free(Pane *p) {
  if (p->anchor) ghostty_tracked_grid_ref_free(p->anchor);
  if (p->cells) ghostty_render_state_row_cells_free(p->cells);
  if (p->rows_it) ghostty_render_state_row_iterator_free(p->rows_it);
  if (p->rs) ghostty_render_state_free(p->rs);
  if (p->term) ghostty_terminal_free(p->term);
  free(p->pending_clip);
  free(p);
}

static Pane *pane_new(HWND hwnd, int id, int cols, int rows, const Settings *s) {
  int slot = -1;
  for (int i = 0; i < MAX_PANES; i++)
    if (!panes[i]) { slot = i; break; }
  if (slot < 0 || id <= 0 || pane_by_id(id)) return NULL;
  Pane *p = calloc(1, sizeof *p);
  if (!p) return NULL;
  main_window = hwnd;
  p->id = id;
  p->progress_9_4 = -1;
  p->cols = cols;
  p->rows = rows;
  InitializeSRWLock(&p->lock);
  if (ghostty_terminal_new(NULL, &p->term, (uint16_t)cols, (uint16_t)rows) != GHOSTTY_SUCCESS ||
      ghostty_render_state_new(NULL, &p->rs) != GHOSTTY_SUCCESS ||
      ghostty_render_state_row_iterator_new(NULL, &p->rows_it) != GHOSTTY_SUCCESS ||
      ghostty_render_state_row_cells_new(NULL, &p->cells) != GHOSTTY_SUCCESS ||
      !hook(p, p->term, s)) {
    pane_free(p);
    return NULL;
  }
  term_apply_settings(p->term, s, true);
  AcquireSRWLockExclusive(&table);
  panes[slot] = p;
  ReleaseSRWLockExclusive(&table);
  return p;
}

bool pane_create(Pane **out, HWND hwnd, const wchar_t *cmdline, const char *folder, int cols, int rows,
                 int cell_w, int cell_h, const Settings *s) {
  size_t units = wcslen(cmdline), where = strlen(folder);
  if (!units || units > WIRE_MAX_CMDLINE) return false;
  if (where > WIRE_MAX_FOLDER) where = 0; /* the home folder, then */
  if (cols < 2) cols = 2;
  if (rows < 1) rows = 1;
  if (cols > 1000) cols = 1000;
  if (rows > 500) rows = 500;
  Pane *p = pane_new(hwnd, client_new_id(), cols, rows, s);
  if (!p) return false;
  p->cell_w = cell_w;
  p->cell_h = cell_h;
  term_program_title(cmdline, p->title, 256);
  ghostty_terminal_resize(p->term, (uint16_t)cols, (uint16_t)rows, (uint32_t)cell_w, (uint32_t)cell_h);
  WireMsg m = { .type = MSG_NEW, .id = (uint32_t)p->id, .cols = (uint16_t)cols, .rows = (uint16_t)rows,
                .cell_w = (uint16_t)cell_w, .cell_h = (uint16_t)cell_h, .folder_len = (uint16_t)where };
  uint8_t data[WIRE_MAX_FOLDER + WIRE_MAX_CMDLINE * sizeof(wchar_t)];
  memcpy(data, folder, where);
  memcpy(data + where, cmdline, units * sizeof *cmdline);
  client_send(&m, data, where + units * sizeof *cmdline);
  *out = p;
  return true;
}

void pane_adopt(HWND hwnd, int id, int cols, int rows, const Settings *s,
                const PaneState *state, bool exited, DWORD exit_code) {
  Pane *p = pane_new(hwnd, id, cols, rows, s);
  if (!p) return;
  memcpy(p->title, state->title, sizeof p->title);
  p->status = state->status;
  p->progress_9_4 = state->progress;
  p->exited = exited;
  p->exit_code = exit_code;
}

/* Replaces the blank terminal with the host's. Only used while attaching,
 * before the reader thread exists. */
void pane_restore(Pane *p, const uint8_t *snapshot, size_t len, const Settings *s) {
  GhosttyTerminal term = NULL;
  if (!mirror_decode(snapshot, len, &term)) return;
  if (!hook(p, term, s)) { ghostty_terminal_free(term); return; }
  term_apply_settings(term, s, false); /* the parser may be mid-sequence */
  uint16_t cols = 0, rows = 0;
  if (ghostty_terminal_get(term, GHOSTTY_TERMINAL_DATA_COLS, &cols) == GHOSTTY_SUCCESS &&
      ghostty_terminal_get(term, GHOSTTY_TERMINAL_DATA_ROWS, &rows) == GHOSTTY_SUCCESS) {
    p->cols = cols;
    p->rows = rows;
  }
  ghostty_terminal_free(p->term);
  p->term = term;
}

void pane_destroy(Pane *p) {
  if (!p) return;
  AcquireSRWLockExclusive(&table);
  for (int i = 0; i < MAX_PANES; i++)
    if (panes[i] == p) panes[i] = NULL;
  ReleaseSRWLockExclusive(&table);
  find_forget(p);
  copy_forget(p);
  pane_free(p);
}

void pane_destroy_all(void) {
  for (int i = 0; i < MAX_PANES; i++) pane_destroy(panes[i]);
}

void pane_kill(Pane *p) {
  if (!p) return;
  WireMsg m = { .type = MSG_KILL, .id = (uint32_t)p->id };
  client_send(&m, NULL, 0);
  pane_destroy(p);
}

int pane_ids(int *out, int cap) {
  int n = 0;
  for (int id_from = 0;;) {
    int best = 0;
    for (int i = 0; i < MAX_PANES; i++)
      if (panes[i] && panes[i]->id > id_from && (!best || panes[i]->id < best)) best = panes[i]->id;
    if (!best || n >= cap) return n;
    out[n++] = id_from = best;
  }
}

void pane_resize(Pane *p, int cols, int rows, int cell_w, int cell_h) {
  if (cols < 2) cols = 2;
  if (rows < 1) rows = 1;
  if (cols > 1000) cols = 1000;
  if (rows > 500) rows = 500;
  bool changed = cols != p->cols || rows != p->rows || cell_w != p->cell_w || cell_h != p->cell_h;
  /* The terminal follows when the host says so (mirror.h); until then it is
   * drawn clipped to the new size. With no host left there is nobody to ask. */
  if (p->lost && changed) {
    pane_lock(p);
    ghostty_terminal_resize(p->term, (uint16_t)cols, (uint16_t)rows, (uint32_t)cell_w, (uint32_t)cell_h);
    pane_unlock(p);
  }
  p->cols = cols;
  p->rows = rows;
  p->cell_w = cell_w;
  p->cell_h = cell_h;
  WireMsg m;
  if (mirror_want(&p->size, (uint32_t)p->id, cols, rows, cell_w, cell_h, &m)) client_send(&m, NULL, 0);
}

void pane_size_answered(int id) {
  Pane *p = pane_by_id(id);
  WireMsg m;
  if (p && mirror_answered(&p->size, (uint32_t)id, &m)) client_send(&m, NULL, 0);
}
