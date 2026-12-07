/* host.c - the session host.
 *
 * It owns every program (ConPTY + job) and the authoritative terminal for each,
 * which is also what answers the programs' queries. A window gets a snapshot of
 * each terminal when it attaches and the raw output from then on.
 *
 * Locks, always taken in this order:
 *   world      the pane list, settings, layout        (connection threads, main)
 *   pane.lock  that pane's terminal and state         (also pty threads)
 *   view_lock  which window is attached               (innermost)
 * Pty callbacks never take `world`: closing a pty waits for them.
 *
 * Invariants:
 *   - A non-NULL host.pane[i] is a complete pane: terminal and callbacks set up.
 *     Its pty is NULL only while new_pane is starting it, which holds `world`.
 *   - pane ids are unique, and next_id is above every id ever used.
 *   - A pane streams only while a window is attached, and from the moment the
 *     window has its snapshot, so no output is lost or sent twice. */
#include "berth.h"
#include "check.h"
#include "host.h"
#include "link.h"
#include "pty.h"
#include "term.h"
#include <stdlib.h>
#include <string.h>

#define VIEW_BACKLOG (4u * 1024u * 1024u) /* then programs wait for the window */
#define VIEW_STUCK_MS 10000               /* then the window is dropped instead */
#define IDLE_START_MS 15000               /* nobody ever connected */

typedef struct {
  int id;                /* never changes */
  SRWLOCK lock;
  DWORD owner;           /* thread holding lock, 0 when free */
  volatile LONG waiting;
  volatile LONG closing; /* the pane is being removed: its reader must not wait */
  GhosttyTerminal term;  /* [lock] */
  Pty *pty;              /* set once by new_pane, closed by remove_pane */
  wchar_t title[256];    /* [lock] */
  StatusSet status;      /* [lock] */
  int progress;          /* [lock] */
  bool streaming;        /* [lock] the window has this pane: forward output */
  bool exited;           /* [lock] */
  DWORD exit_code;       /* [lock] */
  int cols, rows;        /* [world] */
} HostPane;

static struct {
  SRWLOCK world;
  HostPane *pane[MAX_PANES];
  int next_id;
  Settings set;          /* [world] */
  /* the two settings that pty callbacks need, which cannot take `world` */
  volatile LONG clipboard_write, color_scheme;
  char start_folder[1024]; /* for the next new pane, UTF-8; empty: home */
  char layout[WORKSPACE_MAX_TEXT];
  size_t layout_len;
  bool had_view;

  SRWLOCK view_lock;
  Link *view;

  HANDLE quit, changed;
  volatile LONG connections;
} host;

/* ------------------------------------------------------------------ to the window */
static void view_send(const WireMsg *m, const void *data, size_t len) {
  AcquireSRWLockShared(&host.view_lock);
  if (host.view) link_send(host.view, m, data, len);
  ReleaseSRWLockShared(&host.view_lock);
}

static bool view_attached(void) {
  AcquireSRWLockShared(&host.view_lock);
  bool yes = host.view != NULL;
  ReleaseSRWLockShared(&host.view_lock);
  return yes;
}

/* Called by a pty reader before it takes any lock. A slow window slows the
 * program down, as in any terminal; a hung one is disconnected. Hung means no
 * progress: a window taking a large snapshot is slow, not stuck. */
static void throttle(const HostPane *p) {
  size_t least = SIZE_MAX;
  ULONGLONG since = 0;
  while (!p->closing) {
    AcquireSRWLockShared(&host.view_lock);
    size_t n = host.view ? link_pending(host.view) : 0;
    if (n < least) {
      least = n;
      since = GetTickCount64();
    }
    if (n > VIEW_BACKLOG && GetTickCount64() - since > VIEW_STUCK_MS) link_break(host.view);
    ReleaseSRWLockShared(&host.view_lock);
    if (n <= VIEW_BACKLOG) return;
    Sleep(1);
  }
}

/* An SRW lock is not recursive: taking one twice hangs without a trace. */
static void pane_lock_h(HostPane *p) {
  ASSERT(p->owner != GetCurrentThreadId());
  InterlockedIncrement(&p->waiting);
  AcquireSRWLockExclusive(&p->lock);
  InterlockedDecrement(&p->waiting);
  p->owner = GetCurrentThreadId();
}
static void pane_unlock_h(HostPane *p) {
  ASSERT(p->owner == GetCurrentThreadId());
  p->owner = 0;
  ReleaseSRWLockExclusive(&p->lock);
}

/* ------------------------------------------------------------------ terminal callbacks
 * Run inside vt_write with pane.lock held. */
static void on_write_pty(GhosttyTerminal t, void *ud, const uint8_t *data, size_t len) {
  (void)t;
  pty_write(((HostPane *)ud)->pty, data, len);
}

static void on_title(GhosttyTerminal t, void *ud) { term_title(t, ((HostPane *)ud)->title, 256); }

static void on_status(GhosttyTerminal t, void *ud, const GhosttyTerminalProgramStatus *r) {
  (void)t;
  StatusReport rep;
  if (term_status_report(r, &rep)) status_apply(&((HostPane *)ud)->status, &rep);
}

static void on_progress(GhosttyTerminal t, void *ud, const GhosttyTerminalProgressReport *r) {
  (void)t;
  ((HostPane *)ud)->progress = term_progress(r);
}

static void on_prompt(GhosttyTerminal t, void *ud, const GhosttyTerminalSemanticPrompt *ev) {
  (void)t;
  HostPane *p = ud;
  if (ev->kind != GHOSTTY_SEMANTIC_PROMPT_PROMPT_START) return;
  status_end_of_program(&p->status);
  p->progress = -1;
}

static void on_notify(GhosttyTerminal t, void *ud, const GhosttyTerminalDesktopNotification *n) {
  (void)t; (void)n;
  ((HostPane *)ud)->status.unseen = true;
}

/* Only the reply is ours; the window does the writing from the same output.
 * With no window attached there is no clipboard to write to. */
static void on_clipboard(GhosttyTerminal t, void *ud, const GhosttyClipboardWrite *w) {
  (void)t; (void)ud;
  GhosttyClipboardWriteReply reply = GHOSTTY_INIT_SIZED(GhosttyClipboardWriteReply);
  reply.result = host.clipboard_write && view_attached() ? GHOSTTY_CLIPBOARD_WRITE_RESULT_SUCCESS
                                                             : GHOSTTY_CLIPBOARD_WRITE_RESULT_DENIED;
  if (w->reply) w->reply(w, &reply);
}

static GhosttyString on_xtversion(GhosttyTerminal t, void *ud) {
  (void)t; (void)ud;
  return (GhosttyString){ (const uint8_t *)"berth 0.1", 9 };
}

static bool on_color_scheme(GhosttyTerminal t, void *ud, GhosttyColorScheme *out) {
  (void)t; (void)ud;
  *out = (GhosttyColorScheme)host.color_scheme;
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

/* ------------------------------------------------------------------ pty callbacks */
static void on_output(void *ctx, const uint8_t *data, size_t len) {
  HostPane *p = ctx;
  throttle(p);
  /* SRW locks are not fair: step aside so a flood cannot starve an attach. */
  while (InterlockedCompareExchange(&p->waiting, 0, 0)) SwitchToThread();
  AcquireSRWLockExclusive(&p->lock);
  p->owner = GetCurrentThreadId();
  ghostty_terminal_vt_write(p->term, data, len);
  if (p->streaming) {
    WireMsg m = { .type = MSG_DATA, .id = (uint32_t)p->id };
    view_send(&m, data, len);
  }
  pane_unlock_h(p);
}

static void on_exited(void *ctx, DWORD code) {
  HostPane *p = ctx;
  pane_lock_h(p);
  p->exited = true;
  p->exit_code = code;
  status_end_of_program(&p->status);
  p->progress = -1;
  if (p->streaming) {
    WireMsg m = { .type = MSG_EXITED, .id = (uint32_t)p->id, .value = code };
    view_send(&m, NULL, 0);
  }
  pane_unlock_h(p);
  SetEvent(host.changed);
}

/* ------------------------------------------------------------------ panes (world held) */
static int slot_of(uint32_t id) {
  for (int i = 0; i < MAX_PANES; i++)
    if (host.pane[i] && (uint32_t)host.pane[i]->id == id) return i;
  return -1;
}

/* A pane that is not (or no longer) in the table, with no pty. */
static void free_pane(HostPane *p) {
  if (p->term) ghostty_terminal_free(p->term);
  free(p);
}

static void remove_pane(int slot) {
  ASSERT(slot >= 0 && slot < MAX_PANES && host.pane[slot]);
  HostPane *p = host.pane[slot];
  host.pane[slot] = NULL;
  InterlockedExchange(&p->closing, 1);
  pty_close(p->pty); /* waits for both callbacks */
  free_pane(p);
}

static void read_start_folder(const uint8_t *text, size_t len) {
  static const char key[] = "\nstart_folder=";
  const size_t klen = sizeof key - 1;
  host.start_folder[0] = 0;
  for (size_t i = 0; i + klen <= len; i++) {
    if (memcmp(text + i, key, klen)) continue;
    size_t from = i + klen, to = from;
    while (to < len && text[to] != '\n') to++;
    if (to - from < sizeof host.start_folder) {
      memcpy(host.start_folder, text + from, to - from);
      host.start_folder[to - from] = 0;
    }
    return;
  }
}

/* The folder asked for, if it still exists. Used once. */
static const wchar_t *take_start_folder(wchar_t *out, int cap) {
  int n = host.start_folder[0]
              ? MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, host.start_folder, -1, out, cap) : 0;
  host.start_folder[0] = 0;
  if (n <= 0) return NULL;
  DWORD a = GetFileAttributesW(out);
  return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) ? out : NULL;
}

/* The caller has checked that no pane has this id. */
static bool new_pane(const WireMsg *m) {
  int slot = -1;
  for (int i = 0; i < MAX_PANES; i++)
    if (!host.pane[i]) { slot = i; break; }
  if (slot < 0 || !m->id || m->id > 999999999u) return false;
  wchar_t cmd[WIRE_MAX_CMDLINE + 1] = { 0 };
  memcpy(cmd, m->data, m->len);
  if (wcslen(cmd) != m->len / 2) return false;

  HostPane *p = calloc(1, sizeof *p);
  if (!p) return false;
  p->id = (int)m->id;
  p->progress = -1;
  term_program_title(cmd, p->title, 256);
  p->cols = m->cols < 2 ? 2 : m->cols;
  p->rows = m->rows;
  InitializeSRWLock(&p->lock);
  if (ghostty_terminal_new(NULL, &p->term, (uint16_t)p->cols, (uint16_t)p->rows) != GHOSTTY_SUCCESS) {
    free(p);
    return false;
  }
  static const struct { GhosttyTerminalOption opt; const void *fn; } callbacks[] = {
    { GHOSTTY_TERMINAL_OPT_WRITE_PTY, (const void *)on_write_pty },
    { GHOSTTY_TERMINAL_OPT_TITLE_CHANGED, (const void *)on_title },
    { GHOSTTY_TERMINAL_OPT_PROGRAM_STATUS, (const void *)on_status },
    { GHOSTTY_TERMINAL_OPT_PROGRESS_REPORT, (const void *)on_progress },
    { GHOSTTY_TERMINAL_OPT_SEMANTIC_PROMPT, (const void *)on_prompt },
    { GHOSTTY_TERMINAL_OPT_DESKTOP_NOTIFICATION, (const void *)on_notify },
    { GHOSTTY_TERMINAL_OPT_CLIPBOARD_WRITE, (const void *)on_clipboard },
    { GHOSTTY_TERMINAL_OPT_XTVERSION, (const void *)on_xtversion },
    { GHOSTTY_TERMINAL_OPT_COLOR_SCHEME, (const void *)on_color_scheme },
    { GHOSTTY_TERMINAL_OPT_SIZE, (const void *)on_size },
  };
  bool ok = ghostty_terminal_set(p->term, GHOSTTY_TERMINAL_OPT_USERDATA, p) == GHOSTTY_SUCCESS;
  for (size_t i = 0; ok && i < sizeof callbacks / sizeof callbacks[0]; i++)
    ok = ghostty_terminal_set(p->term, callbacks[i].opt, callbacks[i].fn) == GHOSTTY_SUCCESS;
  size_t keep = TERM_CONTINUATION_MAX;
  ok = ok && ghostty_terminal_set(p->term, GHOSTTY_TERMINAL_OPT_CONTINUATION_MAX_BYTES, &keep) == GHOSTTY_SUCCESS;
  if (!ok) { free_pane(p); return false; }
  term_apply_scrollback(p->term, &host.set);
  ghostty_terminal_resize(p->term, (uint16_t)p->cols, (uint16_t)p->rows, m->cell_w, m->cell_h);
  term_apply_settings(p->term, &host.set, true);
  p->streaming = view_attached();
  host.pane[slot] = p; /* before the first callback can arrive */
  wchar_t folder[MAX_PATH];
  if (!pty_start(&p->pty, cmd, take_start_folder(folder, MAX_PATH), p->cols, p->rows,
                 host.set.conpty == CONPTY_BUNDLED, (PtyEvents){ on_output, on_exited, p })) {
    remove_pane(slot);
    return false;
  }
  if (p->id >= host.next_id) host.next_id = p->id + 1;
  return true;
}

static void apply_config(const uint8_t *text, size_t len) {
  read_start_folder(text, len);
  Settings old = host.set, s;
  settings_defaults(&s);
  if (len) settings_parse(&s, (const char *)text, len);
  host.set = s;
  InterlockedExchange(&host.clipboard_write, s.clipboard_write);
  InterlockedExchange(&host.color_scheme, (LONG)term_color_scheme(&host.set));
  bool colors = old.theme != s.theme;
  bool cursor = old.cursor_style != s.cursor_style || old.cursor_blink != s.cursor_blink;
  if (!colors && !cursor) return;
  for (int i = 0; i < MAX_PANES; i++) {
    HostPane *p = host.pane[i];
    if (!p) continue;
    pane_lock_h(p);
    term_apply_settings(p->term, &host.set, cursor);
    pane_unlock_h(p);
  }
}

/* ------------------------------------------------------------------ attach and detach */
static bool welcome(Link *l, uint32_t status) {
  WireMsg m = { .type = MSG_WELCOME, .protocol = WIRE_PROTOCOL, .value = status,
                .next_id = (uint32_t)host.next_id };
  return link_send(l, &m, NULL, 0);
}

static void send_pane(Link *l, HostPane *p) {
  static PaneState state; /* world is held */
  uint8_t *snapshot = NULL;
  size_t len = 0;
  pane_lock_h(p);
  memset(&state, 0, sizeof state);
  memcpy(state.title, p->title, sizeof state.title);
  state.progress = p->progress;
  state.status = p->status;
  WireMsg m = { .type = MSG_PANE, .id = (uint32_t)p->id, .cols = (uint16_t)p->cols,
                .rows = (uint16_t)p->rows, .cell_w = 1, .cell_h = 1,
                .exited = p->exited, .value = p->exit_code };
  link_send(l, &m, &state, sizeof state);
  /* Fails only inside an unfinished sequence longer than we track; the window
   * then starts from a blank screen and the program's next output. */
  if (ghostty_snapshot_encode_alloc(p->term, NULL, &snapshot, &len) == GHOSTTY_SUCCESS) {
    WireMsg s = { .type = MSG_SNAPSHOT, .id = (uint32_t)p->id };
    link_send(l, &s, snapshot, len);
    ghostty_free(NULL, snapshot, len);
  }
  p->streaming = true; /* from here on, in order behind the snapshot */
  pane_unlock_h(p);
  link_flush(l, VIEW_STUCK_MS); /* one large scrollback at a time */
}

static bool attach(Link *l, uint32_t protocol) {
  AcquireSRWLockExclusive(&host.world);
  bool ok = false;
  if (protocol != WIRE_PROTOCOL) welcome(l, WELCOME_WRONG_VERSION);
  else if (view_attached()) welcome(l, WELCOME_TAKEN);
  else {
    ok = true;
    host.had_view = true;
    AcquireSRWLockExclusive(&host.view_lock);
    host.view = l;
    ReleaseSRWLockExclusive(&host.view_lock);
    welcome(l, WELCOME_OK);
    for (int sent = 0;;) { /* oldest first; a window chooses its ids, up to 1e9 */
      HostPane *next = NULL;
      for (int i = 0; i < MAX_PANES; i++) {
        HostPane *p = host.pane[i];
        if (p && p->id > sent && (!next || p->id < next->id)) next = p;
      }
      if (!next) break;
      sent = next->id;
      send_pane(l, next);
    }
    if (host.layout_len) {
      WireMsg m = { .type = MSG_LAYOUT };
      link_send(l, &m, host.layout, host.layout_len);
    }
    WireMsg end = { .type = MSG_END };
    link_send(l, &end, NULL, 0);
  }
  ReleaseSRWLockExclusive(&host.world);
  if (!ok) link_flush(l, 1000);
  return ok;
}

static void detach(void) {
  AcquireSRWLockExclusive(&host.world);
  for (int i = 0; i < MAX_PANES; i++) {
    HostPane *p = host.pane[i];
    if (!p) continue;
    pane_lock_h(p);
    p->streaming = false;
    pane_unlock_h(p);
  }
  AcquireSRWLockExclusive(&host.view_lock);
  host.view = NULL;
  ReleaseSRWLockExclusive(&host.view_lock);
  ReleaseSRWLockExclusive(&host.world);
}

/* ------------------------------------------------------------------ requests */
static void handle(Link *l, const WireMsg *m) {
  AcquireSRWLockExclusive(&host.world);
  int slot = slot_of(m->id);
  HostPane *p = slot >= 0 ? host.pane[slot] : NULL;
  switch (m->type) {
    case MSG_CONFIG: apply_config(m->data, m->len); break;
    case MSG_NEW:
      /* a repeated id is a confused window: "failed" would close the live pane */
      if (!p && !new_pane(m)) {
        WireMsg f = { .type = MSG_FAILED, .id = m->id };
        link_send(l, &f, NULL, 0);
      }
      break;
    case MSG_INPUT:
      if (p) pty_write(p->pty, m->data, m->len);
      break;
    case MSG_RESIZE:
      if (p) {
        int cols = m->cols < 2 ? 2 : m->cols;
        pane_lock_h(p);
        ghostty_terminal_resize(p->term, (uint16_t)cols, m->rows, m->cell_w, m->cell_h);
        pane_unlock_h(p);
        if (cols != p->cols || m->rows != p->rows) pty_resize(p->pty, cols, m->rows);
        p->cols = cols;
        p->rows = m->rows;
      }
      break;
    case MSG_KILL:
      if (p) remove_pane(slot);
      break;
    case MSG_LAYOUT:
      if (m->len <= sizeof host.layout) {
        if (m->len) memcpy(host.layout, m->data, m->len);
        host.layout_len = m->len;
      }
      break;
    case MSG_BUSY: {
      uint32_t busy = 0;
      for (int i = 0; i < MAX_PANES; i++)
        if (host.pane[i] && pty_busy(host.pane[i]->pty)) busy++;
      WireMsg r = { .type = MSG_BUSY_REPLY, .value = busy };
      link_send(l, &r, NULL, 0);
      break;
    }
    case MSG_SHUTDOWN: SetEvent(host.quit); break;
    default: break;
  }
  ReleaseSRWLockExclusive(&host.world);
}

static DWORD WINAPI connection_main(LPVOID arg) {
  Link *l = arg;
  uint8_t type = 0, *buf = NULL;
  size_t cap = 0;
  uint32_t len = 0;
  WireMsg m;
  bool attached = false;
  if (link_recv(l, &type, &buf, &cap, &len, WIRE_MAX_TO_HOST, 5000) &&
      type == MSG_HELLO && wire_parse(type, buf, len, &m)) {
    /* stopping must work across versions, so it is checked first */
    if (m.value == HELLO_SHUTDOWN) {
      SetEvent(host.quit);
      link_recv(l, &type, &buf, &cap, &len, WIRE_MAX_TO_HOST, 3000); /* hold until gone */
    } else attached = attach(l, m.protocol);
  }
  while (attached && link_recv(l, &type, &buf, &cap, &len, WIRE_MAX_TO_HOST, INFINITE)) {
    if (!wire_parse(type, buf, len, &m)) break; /* not our protocol: drop it */
    handle(l, &m);
  }
  if (attached) detach();
  link_free(l);
  free(buf);
  InterlockedDecrement(&host.connections);
  SetEvent(host.changed);
  return 0;
}

/* Programs that ended well while nobody was looking go away, as they would have
 * with the window open. */
static void reap(void) {
  if (view_attached() || host.set.on_exit != EXIT_CLOSE) return;
  for (int i = 0; i < MAX_PANES; i++) {
    HostPane *p = host.pane[i];
    if (!p) continue;
    pane_lock_h(p);
    bool done = p->exited && p->exit_code == 0;
    pane_unlock_h(p);
    if (done) remove_pane(i);
  }
}

static int pane_count(void) {
  int n = 0;
  for (int i = 0; i < MAX_PANES; i++)
    if (host.pane[i]) n++;
  return n;
}

int host_run(const wchar_t *session) {
  wchar_t name[256];
  if (!link_pipe_name(session, name, 256)) return 2;
  HANDLE pipe = link_listen(name, true); /* fails if this session has a host */
  if (!pipe) return 1;
  InitializeSRWLock(&host.world);
  InitializeSRWLock(&host.view_lock);
  host.next_id = 1;
  settings_defaults(&host.set);
  host.clipboard_write = host.set.clipboard_write;
  host.color_scheme = (LONG)term_color_scheme(&host.set);
  host.quit = CreateEventW(NULL, TRUE, FALSE, NULL);
  host.changed = CreateEventW(NULL, FALSE, FALSE, NULL);
  OVERLAPPED ov = { 0 };
  ov.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
  if (!host.quit || !host.changed || !ov.hEvent) return 2;

  ULONGLONG started = GetTickCount64();
  bool listening = false;
  /* Only a request to quit, or nothing left to look after, ends this loop:
   * leaving it ends every program in the session. */
  for (;;) {
    bool connected = false;
    if (!pipe) {
      /* Making the next pipe instance failed: try again. With no connection
       * left the name is free, so insist on being its first owner. */
      pipe = link_listen(name, !InterlockedCompareExchange(&host.connections, 0, 0));
      if (!pipe) WaitForSingleObject(host.quit, 250);
    }
    if (pipe && !listening) {
      ResetEvent(ov.hEvent);
      if (ConnectNamedPipe(pipe, &ov)) connected = true;
      else if (GetLastError() == ERROR_PIPE_CONNECTED) connected = true;
      else if (GetLastError() == ERROR_IO_PENDING) listening = true;
      else { /* a client came and went already */
        DisconnectNamedPipe(pipe);
        Sleep(10);
      }
    }
    if (listening) {
      HANDLE wait[3] = { host.quit, ov.hEvent, host.changed };
      DWORD r = WaitForMultipleObjects(3, wait, FALSE, 500);
      if (r == WAIT_OBJECT_0) break;
      if (WaitForSingleObject(ov.hEvent, 0) == WAIT_OBJECT_0) { connected = true; listening = false; }
    }
    if (connected) {
      Link *l = link_new(pipe);
      pipe = link_listen(name, false);
      if (l) {
        InterlockedIncrement(&host.connections);
        HANDLE t = CreateThread(NULL, 0, connection_main, l, 0, NULL);
        if (t) CloseHandle(t);
        else { InterlockedDecrement(&host.connections); link_free(l); }
      }
    }
    if (WaitForSingleObject(host.quit, 0) == WAIT_OBJECT_0) break;

    AcquireSRWLockExclusive(&host.world);
    reap();
    bool nothing = !pane_count() && !view_attached() && !InterlockedCompareExchange(&host.connections, 0, 0) &&
                   (host.had_view || GetTickCount64() - started > IDLE_START_MS);
    ReleaseSRWLockExclusive(&host.world);
    if (nothing) break;
  }

  if (pipe) {
    if (listening) {
      DWORD n = 0;
      CancelIoEx(pipe, &ov);
      GetOverlappedResult(pipe, &ov, &n, TRUE);
    }
    CloseHandle(pipe);
  }
  AcquireSRWLockExclusive(&host.world);
  for (int i = 0; i < MAX_PANES; i++)
    if (host.pane[i]) remove_pane(i);
  AcquireSRWLockShared(&host.view_lock);
  if (host.view) link_break(host.view); /* tells the window we are done */
  ReleaseSRWLockShared(&host.view_lock);
  ReleaseSRWLockExclusive(&host.world);
  for (int i = 0; i < 200 && InterlockedCompareExchange(&host.connections, 0, 0); i++) Sleep(10);
  return 0;
}
