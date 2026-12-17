/* host.c - the session host process: threads and handles around session.c.
 *
 * Nothing about the session is decided here. These threads only carry what
 * happens into one inbox, and the main thread hands it to the session one event
 * at a time:
 *   accept         a window connected
 *   connection     a message arrived, a message left, the pipe closed
 *   pty reader     a program printed
 *   pool thread    a program exited
 *
 * Thread: everything not named above belongs to the main thread.
 * Locks: view_lock only, around "which link is the window", which the pty
 * readers need so that a slow window slows its programs.
 *
 * Invariants:
 *   - the main thread never waits for another thread that might be waiting for
 *     it: a program being closed stops waiting first (Program.closing)
 *   - at most PANE_BACKLOG and one read of a pane's output are in the inbox, so
 *     one busy pane cannot make the others wait behind more than that */
#include "link.h" /* first: windows.h before intrin.h, or /analyze objects */
#include "host.h"
#include "check.h"
#include "pty.h"
#include "queue.h"
#include "session.h"
#include <bcrypt.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define VIEW_BACKLOG (4u * 1024u * 1024u) /* then programs wait for the window */
#define VIEW_STUCK_MS 10000               /* then the window is dropped instead */
#define PANE_BACKLOG (64u * 1024u)
#define INBOX_BUSY (32u * 1024u * 1024u)  /* then windows' messages wait */
#define INBOX_MAX (256u * 1024u * 1024u)
#define IDLE_START_MS 15000               /* nobody ever connected */
#define CONNS 16
#define PROGRAMS 64

enum { EV_OPENED, EV_FRAME, EV_CLOSED, EV_SENT, EV_OUTPUT, EV_EXITED };
typedef struct { uint32_t kind, who, value, len; } Event; /* then len bytes */

typedef struct {
  int id; /* 0: free */
  Link *link;
  HANDLE thread;
  bool ended; /* the session hung up or dropped it: what it still sends is not passed on */
} Conn;

typedef struct {
  int pane;
  Pty *pty;
  volatile LONG backlog; /* bytes of its output not yet handled */
  volatile LONG closing;
  HANDLE room;           /* the backlog shrank, or closing */
} Program;

static struct {
  Queue inbox;
  Session *session;
  Conn conn[CONNS];
  int next_conn;
  Program *program[PROGRAMS];

  SRWLOCK view_lock;
  Link *view;

  const wchar_t *name;
  HANDLE quit;
  volatile LONG quitting, connections;
} host;

/* ------------------------------------------------------------------ into the inbox */
/* Never waits for the main thread, which may be waiting for the caller. Gives up
 * only when the host or the program in question is going away. */
static void post(uint32_t kind, int who, uint32_t value, const void *data, size_t len,
                 const volatile LONG *abandon) {
  Event e = { kind, (uint32_t)who, value, (uint32_t)len };
  while (!queue_push(&host.inbox, &e, sizeof e, data, len)) {
    if (host.quitting || (abandon && *abandon)) return;
    Sleep(1); /* no memory, or the inbox is full */
  }
}

/* A slow window slows the program down, as in any terminal; a hung one is
 * disconnected. Hung means no progress: a window taking a large snapshot is
 * slow, not stuck. */
static void wait_for_window(const Program *g) {
  size_t least = SIZE_MAX;
  ULONGLONG since = 0;
  while (!g->closing && !host.quitting) {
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

static void on_output(void *ctx, const uint8_t *data, size_t len) {
  Program *g = ctx;
  wait_for_window(g);
  while (g->backlog > (LONG)PANE_BACKLOG && !g->closing) WaitForSingleObject(g->room, 50);
  if (g->closing) return; /* the pane is going, and its output with it */
  InterlockedAdd(&g->backlog, (LONG)len);
  post(EV_OUTPUT, g->pane, 0, data, len, &g->closing);
}

static void on_exited(void *ctx, DWORD code) {
  Program *g = ctx;
  post(EV_EXITED, g->pane, code, NULL, 0, &g->closing);
}

static void on_sent(void *ctx) { post(EV_SENT, (int)(intptr_t)ctx, 0, NULL, 0, NULL); }

static DWORD WINAPI connection_main(LPVOID arg) {
  Conn c = *(const Conn *)arg; /* the slot is not reused while we run */
  uint8_t type = 0, *buf = NULL;
  size_t cap = 0;
  uint32_t len = 0;
  DWORD patience = 5000; /* for the hello; then as long as it likes */
  while (link_recv(c.link, &type, &buf, &cap, &len, WIRE_MAX_TO_HOST, patience)) {
    patience = INFINITE;
    queue_wait_below(&host.inbox, INBOX_BUSY, INFINITE);
    post(EV_FRAME, c.id, type, buf, len, NULL);
  }
  free(buf);
  post(EV_CLOSED, c.id, 0, NULL, 0, NULL);
  return 0;
}

/* Waits for windows. The first pipe instance exists already. */
static DWORD WINAPI accept_main(LPVOID arg) {
  HANDLE pipe = arg;
  OVERLAPPED ov = { 0 };
  ov.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
  while (ov.hEvent && WaitForSingleObject(host.quit, 0) != WAIT_OBJECT_0) {
    if (!pipe) {
      /* Making the next pipe instance failed: try again. With no connection
       * left the name is free, so insist on being its first owner. */
      pipe = link_listen(host.name, !host.connections);
      if (!pipe) { WaitForSingleObject(host.quit, 250); continue; }
    }
    ResetEvent(ov.hEvent);
    bool connected = ConnectNamedPipe(pipe, &ov) != 0;
    if (!connected) {
      DWORD err = GetLastError(), n = 0;
      if (err == ERROR_PIPE_CONNECTED) connected = true;
      else if (err == ERROR_IO_PENDING) {
        HANDLE wait[2] = { host.quit, ov.hEvent };
        connected = WaitForMultipleObjects(2, wait, FALSE, INFINITE) == WAIT_OBJECT_0 + 1;
        if (!connected) CancelIoEx(pipe, &ov);
        connected = GetOverlappedResult(pipe, &ov, &n, TRUE) && connected;
      }
      if (!connected && err == ERROR_INVALID_HANDLE) {
        /* not a client coming and going: this instance is unusable. Drop it and
         * make a new one, slowly, rather than spinning at 1 ms forever. */
        pipe = NULL;
        WaitForSingleObject(host.quit, 250);
        continue;
      }
      if (!connected) { /* quitting, or a client came and went already */
        DisconnectNamedPipe(pipe);
        Sleep(1);
        continue;
      }
    }
    Link *l = link_new(pipe);
    pipe = link_listen(host.name, false);
    if (!l) continue;
    link_watch_peer(l);
    InterlockedIncrement(&host.connections);
    post(EV_OPENED, 0, 0, &l, sizeof l, NULL);
  }
  if (pipe) CloseHandle(pipe);
  if (ov.hEvent) CloseHandle(ov.hEvent);
  return 0;
}

/* ------------------------------------------------------------------ connections */
static Conn *conn_of(int id) {
  for (int i = 0; i < CONNS; i++)
    if (id && host.conn[i].id == id) return &host.conn[i];
  return NULL;
}

static void close_conn(Conn *c) {
  link_break(c->link);
  WaitForSingleObject(c->thread, INFINITE);
  CloseHandle(c->thread);
  link_free(c->link);
  c->id = 0;
  InterlockedDecrement(&host.connections);
}

static void open_conn(Link *l) {
  static Conn starting[CONNS]; /* read by the new thread */
  for (int i = 0; i < CONNS; i++) {
    Conn *c = &host.conn[i];
    if (c->id) continue;
    *c = (Conn){ ++host.next_conn, l, NULL, false };
    starting[i] = *c;
    c->thread = CreateThread(NULL, 0, connection_main, &starting[i], 0, NULL);
    if (c->thread) return;
    c->id = 0;
    break;
  }
  link_free(l);
  InterlockedDecrement(&host.connections);
}

/* Tells the pty readers which link the window is on. */
static void publish_view(void) {
  const Conn *c = conn_of(session_view(host.session));
  Link *view = c ? c->link : NULL;
  if (view == host.view) return;
  AcquireSRWLockExclusive(&host.view_lock);
  host.view = view;
  ReleaseSRWLockExclusive(&host.view_lock);
}

/* ------------------------------------------------------------------ what the session asks for */
static void io_send(void *ctx, int conn, const WireMsg *m, const void *data, size_t len) {
  (void)ctx;
  const Conn *c = conn_of(conn);
  if (c) link_send(c->link, m, data, len);
}

/* A link has one thing to do when written: after a hangup that is the hangup, which nothing replaces. */
static void io_when_sent(void *ctx, int conn) {
  (void)ctx;
  const Conn *c = conn_of(conn);
  if (c && !c->ended) link_when_written(c->link, on_sent, (void *)(intptr_t)conn);
}

static void break_link(void *ctx) { link_break(ctx); }

static void io_hangup(void *ctx, int conn) {
  (void)ctx;
  Conn *c = conn_of(conn);
  if (!c || c->ended) return;
  c->ended = true;
  link_when_written(c->link, break_link, c->link);
}

static int program_of(int pane) {
  for (int i = 0; i < PROGRAMS; i++)
    if (host.program[i] && host.program[i]->pane == pane) return i;
  return -1;
}

static Pty *pty_of(int pane) {
  int i = program_of(pane);
  return i >= 0 ? host.program[i]->pty : NULL;
}

/* The folder asked for, if it exists; NULL for the home folder. */
static const wchar_t *start_folder(const char *utf8, wchar_t *out, int cap) {
  int n = utf8[0] ? MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8, -1, out, cap) : 0;
  if (n <= 0) return NULL;
  DWORD a = GetFileAttributesW(out);
  return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) ? out : NULL;
}

static bool io_spawn(void *ctx, const SessionSpawn *what) {
  (void)ctx;
  int slot = -1;
  for (int i = 0; i < PROGRAMS; i++)
    if (!host.program[i]) { slot = i; break; }
  Program *g = slot >= 0 ? calloc(1, sizeof *g) : NULL;
  if (!g) return false;
  g->pane = what->pane;
  g->room = CreateEventW(NULL, FALSE, FALSE, NULL);
  wchar_t folder[MAX_PATH];
  wchar_t token[64];
  int tn = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, what->token, -1, token, 64);
  if (!pty_start(&g->pty, what->cmdline, start_folder(what->folder, folder, MAX_PATH), what->cols,
                 what->rows, what->bundled, tn > 0 ? token : NULL, (PtyEvents){ on_output, on_exited, g })) {
    if (g->room) CloseHandle(g->room);
    free(g);
    return false;
  }
  host.program[slot] = g;
  return true;
}

static void io_input(void *ctx, int pane, const void *data, size_t len) {
  (void)ctx;
  pty_write(pty_of(pane), data, len);
}

static void io_resize(void *ctx, int pane, int cols, int rows) {
  (void)ctx;
  pty_resize(pty_of(pane), cols, rows);
}

static void io_end(void *ctx, int pane) {
  (void)ctx;
  int i = program_of(pane);
  ASSERT(i >= 0); /* the session ends only what was started, and only once */
  Program *g = host.program[i];
  host.program[i] = NULL;
  InterlockedExchange(&g->closing, 1);
  SetEvent(g->room);
  pty_close(g->pty); /* waits for both of its callbacks */
  CloseHandle(g->room);
  free(g);
}

static bool io_busy(void *ctx, int pane) {
  (void)ctx;
  return pty_busy(pty_of(pane));
}

static bool io_alive(void *ctx, int conn) {
  (void)ctx;
  const Conn *c = conn_of(conn);
  return c && link_peer_alive(c->link);
}

static void io_terminate(void *ctx, int pane) {
  (void)ctx;
  pty_terminate(pty_of(pane));
}

static size_t io_pending(void *ctx, int conn) {
  (void)ctx;
  const Conn *c = conn_of(conn);
  return c ? link_pending(c->link) : 0;
}

/* A control that does not read: unlike the window's, its link is cut at once. */
static void io_drop(void *ctx, int conn) {
  (void)ctx;
  Conn *c = conn_of(conn);
  if (!c) return;
  c->ended = true;
  link_break(c->link);
}

/* A fresh 7577 token for one pane's first process: 32 random bytes, written
 * as 43 characters of url-safe base64 (no padding, so it stays within the
 * protocol's alphabet; the length sits in its 22..64 range). An empty string
 * would turn resume off for that pane; a generator that fails says so loudly
 * rather than hand out something guessable. */
static void io_token(void *ctx, char *out, size_t cap) {
  (void)ctx;
  uint8_t random[32];
  NTSTATUS r = BCryptGenRandom(NULL, random, sizeof random, BCRYPT_USE_SYSTEM_PREFERRED_RNG);
  if (!BCRYPT_SUCCESS(r)) {
    ASSERT(!"the token generator failed");
    out[0] = 0;
    return;
  }
  static const char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-";
  ASSERT(cap >= 44);
  size_t at = 0;
  for (size_t i = 0; i < sizeof random; i += 3) {
    uint32_t bits = (uint32_t)random[i] << 16 | (uint32_t)random[i + 1] << 8;
    if (i + 2 < sizeof random) bits |= random[i + 2];
    for (int k = 0; k < 4 && at < cap - 1; k++) out[at++] = alphabet[(bits >> (18 - 6 * k)) & 63];
  }
  out[at] = 0;
}

/* ------------------------------------------------------------------ the main thread */
static void handle(const Event *e, const uint8_t *data) {
  Session *s = host.session;
  Conn *c;
  switch (e->kind) {
    case EV_OPENED: {
      Link *l;
      ASSERT(e->len == sizeof l);
      memcpy(&l, data, sizeof l);
      open_conn(l);
      break;
    }
    case EV_FRAME:
      /* frames already in the inbox from a connection that was hung up or dropped are not heard */
      c = conn_of((int)e->who);
      if (c && !c->ended) session_frame(s, (int)e->who, (uint8_t)e->value, data, e->len);
      break;
    case EV_SENT: session_sent(s, (int)e->who); break;
    case EV_CLOSED:
      session_closed(s, (int)e->who);
      publish_view(); /* before the link goes */
      c = conn_of((int)e->who);
      if (c) close_conn(c);
      break;
    case EV_OUTPUT: {
      session_output(s, (int)e->who, data, e->len);
      int i = program_of((int)e->who);
      if (i < 0) break;
      InterlockedAdd(&host.program[i]->backlog, -(LONG)e->len);
      SetEvent(host.program[i]->room);
      break;
    }
    case EV_EXITED: session_exited(s, (int)e->who, e->value); break;
    default: ASSERT(!"an event nobody posts");
  }
}

int host_run(const wchar_t *session) {
  wchar_t name[256];
  if (!link_pipe_name(session, name, 256)) return 2;
  HANDLE pipe = link_listen(name, true); /* fails if this session has a host */
  if (!pipe) return 1;
  host.name = name;
  InitializeSRWLock(&host.view_lock);
  queue_init(&host.inbox, INBOX_MAX);
  static const SessionIo io = { NULL, io_send, io_when_sent, io_hangup, io_spawn,
                                io_input, io_resize, io_end, io_busy, io_alive,
                                io_terminate, io_pending, io_drop, io_token };
  host.session = session_new(&io);
  host.quit = CreateEventW(NULL, TRUE, FALSE, NULL);
  HANDLE accept = host.session && host.quit ? CreateThread(NULL, 0, accept_main, pipe, 0, NULL) : NULL;
  if (!accept) return 2;

  /* Only a request to quit, or nothing left to look after, ends this loop:
   * leaving it ends every program in the session. */
  ULONGLONG started = GetTickCount64();
  while (!session_quit(host.session)) {
    const uint8_t *batch;
    size_t n = queue_take(&host.inbox, &batch, 500);
    session_tick(host.session, GetTickCount64()); /* before the batch: waits count from now */
    session_wall(host.session, (uint64_t)time(NULL) * 1000); /* a 7577 report is measured against the wall clock */
    for (size_t at = 0; at < n && !session_quit(host.session);) {
      Event e;
      ASSERT(n - at >= sizeof e);
      memcpy(&e, batch + at, sizeof e);
      ASSERT(n - at - sizeof e >= e.len);
      handle(&e, batch + at + sizeof e);
      publish_view();
      at += sizeof e + e.len;
    }
    queue_done(&host.inbox, n);
    if (session_empty(host.session) && !host.connections &&
        (session_had_view(host.session) || GetTickCount64() - started > IDLE_START_MS))
      break;
  }

  /* Programs first: closing a connection is what tells a window they are gone. */
  InterlockedExchange(&host.quitting, 1);
  SetEvent(host.quit);
  queue_stop(&host.inbox);
  session_free(host.session);
  WaitForSingleObject(accept, INFINITE);
  CloseHandle(accept);
  AcquireSRWLockExclusive(&host.view_lock);
  host.view = NULL;
  ReleaseSRWLockExclusive(&host.view_lock);
  for (int i = 0; i < CONNS; i++)
    if (host.conn[i].id) close_conn(&host.conn[i]);
  return 0;
}
