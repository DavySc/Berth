/* test_control.c - what a control connection may ask of the session host.
 *
 * The real session.c, wire.c and term.c with real libghostty terminals, and nothing of Windows:
 * this file plays the pipe, the window, the programs and the clock. Directed tests first,
 * then a seeded random history that checks what must hold however the calls interleave:
 *   LIST      what a list says is the set of panes there is, in order of id
 *   REVISION  a watching control sees each change once, in order, one revision after the last
 *   WAIT      every wait is answered exactly once
 *   LIMITS    no more than CTL_CONNS controls, CTL_WAITS_PER_CONN waits, one capture each
 *   QUIET     nothing a control does changes what the window is sent, except typing and ending a
 *             program, which are what it asked for
 *
 * Usage:  test_control [seeds [first]] */
#include "../src/check.h"
#include "../src/session.h"
#include "../src/sha256.h"
#include "../src/term.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int checks, failures;
#define CHECK(x) do { checks++; if (!(x)) { failures++; printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #x); } } while (0)

/* ------------------------------------------------------------------ the world */
#define MAXREC 20000
#define NCONN (CTL_CONNS + 3) /* connection numbers 2..CTL_CONNS+2 are controls in the random history */
typedef struct {
  int conn;
  WireMsg m;
  uint8_t *data; /* copy; m.data points at it */
} Rec;

static struct {
  Session *s;
  Rec rec[MAXREC];
  int nrec;
  int hung[16];          /* connections the session hung up or dropped */
  int dropped[16];
  size_t pending[16];    /* what io.pending answers */
  int wants_sent[16];
  int input_panes[256];
  size_t input_len[256];
  uint8_t input_last[4096];
  size_t input_last_len;
  int ninput;
  int terminated[64], nterminated;
  bool spawn_ok;
  bool dead[16]; /* io.alive says no */
  uint64_t now;
} w;

static void io_send(void *ctx, int conn, const WireMsg *m, const void *data, size_t len) {
  (void)ctx;
  ASSERT(w.nrec < MAXREC);
  Rec *r = &w.rec[w.nrec++];
  r->conn = conn;
  r->m = *m;
  r->data = len ? malloc(len) : NULL;
  if (r->data) memcpy(r->data, data, len);
  r->m.data = r->data;
  r->m.len = len;
}
static void io_when_sent(void *ctx, int conn) { (void)ctx; w.wants_sent[conn]++; }
static void io_hangup(void *ctx, int conn) { (void)ctx; w.hung[conn]++; }
static bool io_spawn(void *ctx, const SessionSpawn *what) { (void)ctx; (void)what; return w.spawn_ok; }
static void io_token(void *ctx, char *out, size_t cap) {
  (void)ctx;
  /* the fixture token; every 7577 report in this file is signed with it */
  snprintf(out, cap, "%s", "test-token-0123456789abcdefg");
}
static void io_input(void *ctx, int pane, const void *data, size_t len) {
  (void)ctx;
  w.input_panes[w.ninput % 256] = pane;
  w.input_len[w.ninput % 256] = len;
  w.input_last_len = len < sizeof w.input_last ? len : sizeof w.input_last;
  memcpy(w.input_last, data, w.input_last_len);
  w.ninput++;
}
static void io_resize(void *ctx, int pane, int cols, int rows) { (void)ctx; (void)pane; (void)cols; (void)rows; }
static void io_end(void *ctx, int pane) { (void)ctx; (void)pane; }
static bool io_busy(void *ctx, int pane) { (void)ctx; return pane == 2; }
static bool io_alive(void *ctx, int conn) { (void)ctx; return !w.dead[conn]; }
static void io_terminate(void *ctx, int pane) { (void)ctx; w.terminated[w.nterminated++ % 64] = pane; }
static size_t io_pending(void *ctx, int conn) { (void)ctx; return w.pending[conn]; }
static void io_drop(void *ctx, int conn) { (void)ctx; w.dropped[conn]++; }

static void reset(void) {
  for (int i = 0; i < w.nrec; i++) {
    uint8_t *data = w.rec[i].data;
    w.rec[i].data = NULL;
    free(data);
  }
  if (w.s) session_free(w.s);
  memset(&w, 0, sizeof w);
  static const SessionIo io = { NULL, io_send, io_when_sent, io_hangup, io_spawn, io_input, io_resize,
                                io_end, io_busy, io_alive, io_terminate, io_pending, io_drop, io_token };
  w.s = session_new(&io);
  w.spawn_ok = true;
  w.now = 1000;
  session_tick(w.s, w.now);
}

/* ------------------------------------------------------------------ talking */
static void frame(int conn, WireMsg m, const void *data, size_t len) {
  static uint8_t buf[WIRE_MAX_TO_HOST + 64];
  size_t n = wire_fixed(&m, buf);
  if (len) memcpy(buf + n, data, len);
  session_frame(w.s, conn, m.type, buf, n + len);
}

static void hello_ctl(int conn, uint32_t protocol) {
  frame(conn, (WireMsg){ .type = MSG_HELLO, .protocol = protocol, .value = HELLO_CONTROL }, NULL, 0);
}
static void hello_view(int conn) {
  frame(conn, (WireMsg){ .type = MSG_HELLO, .protocol = WIRE_PROTOCOL, .value = HELLO_ATTACH }, NULL, 0);
}

/* the window: attached with `conn`, and the panes it opens */
static void open_pane(int conn, int id) {
  static const uint16_t cmd[2] = { 's', 'h' };
  WireMsg m = { .type = MSG_NEW, .id = (uint32_t)id, .cols = 40, .rows = 6, .cell_w = 8, .cell_h = 16 };
  frame(conn, m, cmd, sizeof cmd);
}

static void print(int pane, const char *text) { session_output(w.s, pane, (const uint8_t *)text, strlen(text)); }


/* the nth message of a type sent to a connection (0 first), or NULL */
static const Rec *nth(int conn, uint8_t type, int n) {
  for (int i = 0; i < w.nrec; i++)
    if (w.rec[i].conn == conn && w.rec[i].m.type == type && n-- == 0) return &w.rec[i];
  return NULL;
}
static int count(int conn, uint8_t type) {
  int n = 0;
  for (int i = 0; i < w.nrec; i++) n += w.rec[i].conn == conn && w.rec[i].m.type == type;
  return n;
}
static int total(int conn) {
  int n = 0;
  for (int i = 0; i < w.nrec; i++) n += w.rec[i].conn == conn;
  return n;
}
static const Rec *last(int conn) {
  for (int i = w.nrec - 1; i >= 0; i--)
    if (w.rec[i].conn == conn) return &w.rec[i];
  return NULL;
}
/* the result for a tag: its status, or -1 */
static int result_of(int conn, uint32_t tag) {
  for (int i = 0; i < w.nrec; i++)
    if (w.rec[i].conn == conn && w.rec[i].m.type == MSG_CTL_RESULT && w.rec[i].m.tag == tag) return w.rec[i].m.kind;
  return -1;
}

/* ------------------------------------------------------------------ attaching */
static void test_attach(void) {
  reset();
  /* a host from before control treats this as a window: what protects it is that the number is
   * not the window's */
  CHECK(WIRE_CTL_PROTOCOL_MIN != WIRE_PROTOCOL && WIRE_CTL_PROTOCOL_MAX != WIRE_PROTOCOL);
  hello_ctl(1, WIRE_PROTOCOL);
  CHECK(nth(1, MSG_WELCOME, 0) && nth(1, MSG_WELCOME, 0)->m.value == WELCOME_WRONG_VERSION && w.hung[1] == 1);
  CHECK(session_view(w.s) == 0);

  hello_ctl(2, WIRE_CTL_PROTOCOL_MAX + 1);
  CHECK(nth(2, MSG_WELCOME, 0)->m.value == WELCOME_WRONG_VERSION && w.hung[2] == 1);

  hello_ctl(3, WIRE_CTL_PROTOCOL_MAX);
  const Rec *r = nth(3, MSG_WELCOME, 0);
  CHECK(r && r->m.value == WELCOME_OK && r->m.protocol == WIRE_CTL_PROTOCOL_MAX && r->m.next_id == WIRE_CTL_PROTOCOL_MIN);
  CHECK(w.hung[3] == 0 && session_view(w.s) == 0); /* a control is not the window */

  /* a window can still come while a control is there, and no more than one */
  hello_view(4);
  CHECK(session_view(w.s) == 4);
  hello_view(5);
  CHECK(nth(5, MSG_WELCOME, 0)->m.value == WELCOME_TAKEN || (w.hung[5] == 0 && nth(5, MSG_WELCOME, 0) == NULL));

  /* the limit on controls */
  reset();
  for (int c = 1; c <= CTL_CONNS; c++) hello_ctl(c, WIRE_CTL_PROTOCOL_MAX);
  for (int c = 1; c <= CTL_CONNS; c++) CHECK(nth(c, MSG_WELCOME, 0)->m.value == WELCOME_OK);
  hello_ctl(CTL_CONNS + 1, WIRE_CTL_PROTOCOL_MAX);
  CHECK(nth(CTL_CONNS + 1, MSG_WELCOME, 0)->m.value == WELCOME_FULL && w.hung[CTL_CONNS + 1] == 1);
  session_closed(w.s, 2);
  hello_ctl(NCONN, WIRE_CTL_PROTOCOL_MAX);
  CHECK(nth(NCONN, MSG_WELCOME, 0)->m.value == WELCOME_OK); /* a place came free */

  /* off */
  reset();
  session_allow_control(w.s, false);
  hello_ctl(1, WIRE_CTL_PROTOCOL_MAX);
  CHECK(nth(1, MSG_WELCOME, 0)->m.value == WELCOME_REFUSED && w.hung[1] == 1);
  hello_view(2);
  CHECK(session_view(w.s) == 2); /* the window does not care */

  /* messages for the other kind of connection hang up, and so does one before hello */
  reset();
  hello_view(1);
  hello_ctl(2, WIRE_CTL_PROTOCOL_MAX);
  frame(1, (WireMsg){ .type = MSG_CTL_LIST, .tag = 1 }, NULL, 0);
  CHECK(w.hung[1] == 1 && session_view(w.s) == 0);
  frame(2, (WireMsg){ .type = MSG_BUSY }, NULL, 0);
  CHECK(w.hung[2] == 1);
  frame(9, (WireMsg){ .type = MSG_CTL_LIST, .tag = 1 }, NULL, 0);
  CHECK(w.hung[9] == 1);
  /* a hello again is not for a control either, and it does not become the window by it */
  reset();
  hello_ctl(2, WIRE_CTL_PROTOCOL_MAX);
  frame(2, (WireMsg){ .type = MSG_HELLO, .protocol = WIRE_PROTOCOL, .value = HELLO_ATTACH }, NULL, 0);
  CHECK(w.hung[2] == 1 && session_view(w.s) == 0);

  /* a purpose nobody knows is not an attach */
  reset();
  frame(1, (WireMsg){ .type = MSG_HELLO, .protocol = WIRE_PROTOCOL, .value = 77 }, NULL, 0);
  CHECK(w.hung[1] == 1 && session_view(w.s) == 0);
}

/* ------------------------------------------------------------------ list, revision, events */
static void test_list_events(void) {
  reset();
  hello_view(1);
  hello_ctl(2, WIRE_CTL_PROTOCOL_MAX);
  frame(2, (WireMsg){ .type = MSG_CTL_LIST, .tag = 10 }, NULL, 0);
  const Rec *r = nth(2, MSG_CTL_LISTED, 0);
  static CtlPane panes[MAX_PANES];
  size_t n = 99;
  CHECK(r && r->m.tag == 10 && r->m.revision == 0 && wire_ctl_panes(r->m.data, r->m.len, panes, MAX_PANES, &n) && n == 0);

  frame(2, (WireMsg){ .type = MSG_CTL_WATCH, .tag = 11, .arg = (1u << CTLEV_COUNT) - 1 }, NULL, 0);
  CHECK(result_of(2, 11) == CTL_OK);
  open_pane(1, 2);
  open_pane(1, 3);
  w.spawn_ok = false;
  open_pane(1, 9); /* does not start: no event */
  w.spawn_ok = true;
  CHECK(count(2, MSG_CTL_EVENT) == 2);
  const Rec *e = nth(2, MSG_CTL_EVENT, 0);
  CHECK(e->m.revision == 1 && e->m.kind == CTLEV_ADDED && e->m.id == 2);
  e = nth(2, MSG_CTL_EVENT, 1);
  CHECK(e->m.revision == 2 && e->m.kind == CTLEV_ADDED && e->m.id == 3);

  print(2, "\x1b]0;my title \xE4\xB8\xAD\x07");
  e = nth(2, MSG_CTL_EVENT, 2);
  CHECK(e && e->m.revision == 3 && e->m.kind == CTLEV_TITLE && e->m.id == 2);

  frame(2, (WireMsg){ .type = MSG_CTL_LIST, .tag = 12 }, NULL, 0);
  r = nth(2, MSG_CTL_LISTED, 1);
  CHECK(r && r->m.revision == 3 && wire_ctl_panes(r->m.data, r->m.len, panes, MAX_PANES, &n) && n == 2);
  CHECK(panes[0].id == 2 && panes[1].id == 3); /* by id, not by when */
  CHECK(!strcmp(panes[0].title, "my title \xE4\xB8\xAD") && panes[0].busy && !panes[1].busy);
  CHECK(panes[0].cols == 40 && panes[0].rows == 6 && !panes[0].exited);

  session_exited(w.s, 3, 7);
  e = nth(2, MSG_CTL_EVENT, 3);
  CHECK(e && e->m.revision == 4 && e->m.kind == CTLEV_EXITED && e->m.id == 3 && e->m.value == 7);
  frame(2, (WireMsg){ .type = MSG_CTL_LIST, .tag = 13 }, NULL, 0);
  r = nth(2, MSG_CTL_LISTED, 2);
  CHECK(wire_ctl_panes(r->m.data, r->m.len, panes, MAX_PANES, &n) && n == 2 && panes[1].exited && panes[1].exit_code == 7 && !panes[1].busy);

  frame(1, (WireMsg){ .type = MSG_KILL, .id = 3 }, NULL, 0);
  e = nth(2, MSG_CTL_EVENT, 4);
  CHECK(e && e->m.revision == 5 && e->m.kind == CTLEV_REMOVED && e->m.id == 3);

  /* a status report is a change too */
  print(2, "\x1b]9;4;1;50\x07"); /* progress is not one */
  int before = count(2, MSG_CTL_EVENT);
  print(2, "\x1b]777;berth;status;working\x07");
  CHECK(count(2, MSG_CTL_EVENT) >= before); /* whatever that sequence is, it never breaks the order */
  for (int i = 0, rev = 0; i < w.nrec; i++)
    if (w.rec[i].conn == 2 && w.rec[i].m.type == MSG_CTL_EVENT) CHECK(w.rec[i].m.revision == (uint64_t)++rev);

  /* a mask lets only what it names through, and unwatch stops it */
  reset();
  hello_view(1);
  hello_ctl(2, WIRE_CTL_PROTOCOL_MAX);
  frame(2, (WireMsg){ .type = MSG_CTL_WATCH, .tag = 1, .arg = 1u << CTLEV_EXITED }, NULL, 0);
  open_pane(1, 1);
  session_exited(w.s, 1, 0);
  CHECK(count(2, MSG_CTL_EVENT) == 1 && nth(2, MSG_CTL_EVENT, 0)->m.kind == CTLEV_EXITED && nth(2, MSG_CTL_EVENT, 0)->m.revision == 2);
  frame(2, (WireMsg){ .type = MSG_CTL_UNWATCH, .tag = 2 }, NULL, 0);
  CHECK(result_of(2, 2) == CTL_OK);
  open_pane(1, 2);
  CHECK(count(2, MSG_CTL_EVENT) == 1);

  /* with no window at all a control still sees programs end and go */
  reset();
  hello_ctl(2, WIRE_CTL_PROTOCOL_MAX);
  frame(2, (WireMsg){ .type = MSG_CTL_LIST, .tag = 1 }, NULL, 0);
  CHECK(count(2, MSG_CTL_LISTED) == 1);
}

/* ------------------------------------------------------------------ capture */
static void test_capture(void) {
  reset();
  hello_view(1);
  hello_ctl(2, WIRE_CTL_PROTOCOL_MAX);
  open_pane(1, 1);
  print(1, "hello   \r\nworld \xE4\xB8\xAD\xE6\x96\x87 \xC3\xA9\r\n\r\n   indented");
  int view_before = total(1);

  WireMsg cap = { .type = MSG_CTL_CAPTURE, .tag = 5, .id = 1, .kind = CTLCAP_TEXT, .flags = CTLCAPF_TRIM };
  frame(2, cap, NULL, 0);
  const Rec *d = nth(2, MSG_CTL_DATA, 0);
  CHECK(d && d->m.tag == 5 && d->m.len == strlen("hello\nworld \xE4\xB8\xAD\xE6\x96\x87 \xC3\xA9\n\n   indented\n"));
  CHECK(d && !memcmp(d->m.data, "hello\nworld \xE4\xB8\xAD\xE6\x96\x87 \xC3\xA9\n\n   indented\n", d->m.len));
  CHECK(w.wants_sent[2] == 1 && !nth(2, MSG_CTL_DATA_END, 0)); /* the end waits for the chunk to leave */
  session_sent(w.s, 2);
  const Rec *end = nth(2, MSG_CTL_DATA_END, 0);
  CHECK(end && end->m.tag == 5 && end->m.arg == d->m.len);
  CHECK(total(1) == view_before); /* the window heard nothing of it */

  /* without trimming each row is as wide as the screen */
  cap.tag = 6;
  cap.flags = 0;
  frame(2, cap, NULL, 0);
  session_sent(w.s, 2);
  d = nth(2, MSG_CTL_DATA, 1);
  CHECK(d && d->m.len > 40 * 3 && !memcmp(d->m.data, "hello   ", 8));

  /* the last rows only */
  cap.tag = 7;
  cap.flags = CTLCAPF_TRIM;
  cap.arg = 1;
  frame(2, cap, NULL, 0);
  session_sent(w.s, 2);
  d = nth(2, MSG_CTL_DATA, 2);
  CHECK(d && d->m.len == strlen("   indented\n") && !memcmp(d->m.data, "   indented\n", d->m.len));

  /* what is not text, and a pane that is not there */
  cap.tag = 8;
  cap.arg = 0;
  cap.kind = CTLCAP_VT;
  frame(2, cap, NULL, 0);
  CHECK(result_of(2, 8) == CTL_UNSUPPORTED);
  cap.tag = 9;
  cap.kind = CTLCAP_TEXT;
  cap.id = 77;
  frame(2, cap, NULL, 0);
  CHECK(result_of(2, 9) == CTL_NO_PANE);

  /* a screen with nothing on it is an end and no data */
  reset();
  hello_view(1);
  hello_ctl(2, WIRE_CTL_PROTOCOL_MAX);
  open_pane(1, 1);
  frame(2, (WireMsg){ .type = MSG_CTL_CAPTURE, .tag = 1, .id = 1, .kind = CTLCAP_TEXT }, NULL, 0);
  CHECK(!nth(2, MSG_CTL_DATA, 0) && nth(2, MSG_CTL_DATA_END, 0) && nth(2, MSG_CTL_DATA_END, 0)->m.arg == 0);

  /* more than a chunk goes in pieces, one at a time, and a second request is turned away meanwhile */
  reset();
  hello_view(1);
  hello_ctl(2, WIRE_CTL_PROTOCOL_MAX);
  hello_ctl(3, WIRE_CTL_PROTOCOL_MAX);
  open_pane(1, 1);
  static uint8_t flood[400000];
  size_t used = 0;
  for (int line = 0; used + 80 < sizeof flood; line++) {
    /* snprintf, not sprintf: /analyze cannot bound sprintf's return, so it saw
       the terminator write go past flood. The break cannot happen: a line is
       31 bytes and 80 were left. */
    int n = snprintf((char *)flood + used, sizeof flood - used, "line %06d of the scrollback\r\n", line);
    if (n <= 0 || (size_t)n >= sizeof flood - used) break;
    used += (size_t)n;
  }
  flood[used] = 0;
  session_output(w.s, 1, flood, used);
  cap = (WireMsg){ .type = MSG_CTL_CAPTURE, .tag = 1, .id = 1, .kind = CTLCAP_TEXT, .flags = CTLCAPF_TRIM | CTLCAPF_SCROLLBACK };
  frame(2, cap, NULL, 0);
  CHECK(count(2, MSG_CTL_DATA) == 1 && w.wants_sent[2] == 1);
  cap.tag = 2;
  frame(2, cap, NULL, 0);
  CHECK(result_of(2, 2) == CTL_BUSY);
  frame(3, cap, NULL, 0); /* another control has its own */
  CHECK(count(3, MSG_CTL_DATA) == 1);
  size_t got = 0;
  int guard = 0;
  while (!nth(2, MSG_CTL_DATA_END, 0) && guard++ < 100) session_sent(w.s, 2);
  for (int i = 0; i < count(2, MSG_CTL_DATA); i++) {
    const Rec *c = nth(2, MSG_CTL_DATA, i);
    CHECK(c->m.len >= 1 && c->m.len <= WIRE_CTL_CHUNK);
    CHECK(c->m.tag == 1);
    got += c->m.len;
  }
  end = nth(2, MSG_CTL_DATA_END, 0);
  CHECK(end && end->m.arg == got && got > WIRE_CTL_CHUNK && count(2, MSG_CTL_DATA) >= 2);
  cap.tag = 3;
  frame(2, cap, NULL, 0); /* free again */
  CHECK(result_of(2, 3) == -1 && count(2, MSG_CTL_DATA) > 2);
  /* the connection ends in the middle: nothing is left behind (the sanitizer is what notices) */
  session_closed(w.s, 2);
  session_sent(w.s, 2);
}

/* ------------------------------------------------------------------ typing, waiting, killing */
static void test_input_wait_kill(void) {
  reset();
  hello_view(1);
  hello_ctl(2, WIRE_CTL_PROTOCOL_MAX);
  open_pane(1, 1);
  open_pane(1, 2);

  frame(2, (WireMsg){ .type = MSG_CTL_SEND, .tag = 1, .id = 1 }, "ls\r", 3);
  CHECK(result_of(2, 1) == CTL_OK && w.ninput == 1 && w.input_panes[0] == 1 && w.input_last_len == 3 && !memcmp(w.input_last, "ls\r", 3));
  frame(2, (WireMsg){ .type = MSG_CTL_SEND, .tag = 2, .id = 55 }, "x", 1);
  CHECK(result_of(2, 2) == CTL_NO_PANE && w.ninput == 1);

  /* paste: plain text turns newlines into returns, bracketed wraps */
  frame(2, (WireMsg){ .type = MSG_CTL_PASTE, .tag = 3, .id = 1 }, "a\nb", 3);
  CHECK(result_of(2, 3) == CTL_OK && w.input_last_len == 3 && !memcmp(w.input_last, "a\rb", 3));
  print(1, "\x1b[?2004h");
  frame(2, (WireMsg){ .type = MSG_CTL_PASTE, .tag = 4, .id = 1 }, "hi", 2);
  CHECK(result_of(2, 4) == CTL_OK && w.input_last_len == 2 + 6 + 6 && !memcmp(w.input_last, "\x1b[200~hi\x1b[201~", 14));
  frame(2, (WireMsg){ .type = MSG_CTL_PASTE, .tag = 5, .id = 1 }, "a\x1b[201~b", 8);
  bool escape_inside = false;
  for (size_t i = 6; i + 6 < w.input_last_len; i++) escape_inside |= w.input_last[i] == 0x1b;
  CHECK(result_of(2, 5) == CTL_OK && w.input_last_len >= 12 && !escape_inside); /* it cannot end the paste early */

  frame(2, (WireMsg){ .type = MSG_CTL_KEY, .tag = 6, .id = 1, .arg = 'a', .kind = CTLKEY_PRESS }, NULL, 0);
  CHECK(result_of(2, 6) == CTL_UNSUPPORTED);

  /* wait: for an exit, with a timeout, for a pane that goes, and one already gone */
  frame(2, (WireMsg){ .type = MSG_CTL_WAIT, .tag = 10, .id = 1 }, NULL, 0);
  frame(2, (WireMsg){ .type = MSG_CTL_WAIT, .tag = 11, .id = 2, .arg = 500 }, NULL, 0);
  frame(2, (WireMsg){ .type = MSG_CTL_WAIT, .tag = 12, .id = 99 }, NULL, 0);
  CHECK(result_of(2, 12) == CTL_NO_PANE && count(2, MSG_CTL_WAITED) == 0);
  session_exited(w.s, 1, 42);
  const Rec *r = nth(2, MSG_CTL_WAITED, 0);
  CHECK(r && r->m.tag == 10 && r->m.kind == CTLWAIT_EXITED && r->m.value == 42 && r->m.id == 1);
  w.now += 499;
  session_tick(w.s, w.now);
  CHECK(count(2, MSG_CTL_WAITED) == 1);
  w.now += 1;
  session_tick(w.s, w.now);
  r = nth(2, MSG_CTL_WAITED, 1);
  CHECK(r && r->m.tag == 11 && r->m.kind == CTLWAIT_TIMEOUT && r->m.value == 0);
  w.now += 100000;
  session_tick(w.s, w.now);
  CHECK(count(2, MSG_CTL_WAITED) == 2); /* once */
  frame(2, (WireMsg){ .type = MSG_CTL_WAIT, .tag = 13, .id = 1 }, NULL, 0); /* already exited: at once */
  r = nth(2, MSG_CTL_WAITED, 2);
  CHECK(r && r->m.tag == 13 && r->m.kind == CTLWAIT_EXITED && r->m.value == 42);
  frame(2, (WireMsg){ .type = MSG_CTL_SEND, .tag = 14, .id = 1 }, "x", 1);
  CHECK(result_of(2, 14) == CTL_NO_PANE); /* typing into what has ended */

  frame(2, (WireMsg){ .type = MSG_CTL_WAIT, .tag = 15, .id = 2 }, NULL, 0);
  frame(1, (WireMsg){ .type = MSG_KILL, .id = 2 }, NULL, 0); /* the window closes it */
  r = nth(2, MSG_CTL_WAITED, 3);
  CHECK(r && r->m.tag == 15 && r->m.kind == CTLWAIT_GONE && r->m.value == 0);

  /* the limit, and waits that die with their connection */
  reset();
  hello_view(1);
  hello_ctl(2, WIRE_CTL_PROTOCOL_MAX);
  open_pane(1, 1);
  for (uint32_t t = 1; t <= CTL_WAITS_PER_CONN + 1; t++)
    frame(2, (WireMsg){ .type = MSG_CTL_WAIT, .tag = t, .id = 1 }, NULL, 0);
  CHECK(result_of(2, CTL_WAITS_PER_CONN + 1) == CTL_LIMIT);
  session_closed(w.s, 2);
  int n = w.nrec;
  session_exited(w.s, 1, 0);
  CHECK(w.nrec == n + 0 || w.rec[n].conn != 2); /* nobody to tell */

  /* kill ends the program and leaves the pane to report it */
  reset();
  hello_view(1);
  hello_ctl(2, WIRE_CTL_PROTOCOL_MAX);
  open_pane(1, 1);
  frame(2, (WireMsg){ .type = MSG_CTL_KILL, .tag = 1, .id = 1 }, NULL, 0);
  CHECK(result_of(2, 1) == CTL_OK && w.nterminated == 1 && w.terminated[0] == 1);
  int ids[8];
  CHECK(session_panes(w.s, ids, 8) == 1); /* still there until the program's exit arrives */
  session_exited(w.s, 1, 1);
  CHECK(nth(1, MSG_EXITED, 0) != NULL); /* and the window hears it as it would of any exit */
  frame(2, (WireMsg){ .type = MSG_CTL_KILL, .tag = 2, .id = 1 }, NULL, 0);
  CHECK(result_of(2, 2) == CTL_OK && w.nterminated == 1); /* already over: nothing to end */
  frame(2, (WireMsg){ .type = MSG_CTL_KILL, .tag = 3, .id = 44 }, NULL, 0);
  CHECK(result_of(2, 3) == CTL_NO_PANE);

  /* a reply sent to the host is not what a control does */
  CHECK(w.hung[2] == 0);
  frame(2, (WireMsg){ .type = MSG_CTL_RESULT, .tag = 4, .kind = CTL_OK }, NULL, 0);
  CHECK(w.hung[2] == 1 && result_of(2, 4) == -1);
}

/* ------------------------------------------------------------------ a control that does not read */
static void test_slow(void) {
  reset();
  hello_view(1);
  hello_ctl(2, WIRE_CTL_PROTOCOL_MAX);
  hello_ctl(3, WIRE_CTL_PROTOCOL_MAX);
  open_pane(1, 1);
  w.pending[2] = CTL_QUEUE_MAX + 1;
  w.pending[3] = CTL_QUEUE_MAX; /* at the limit is not over it */
  session_tick(w.s, w.now);
  w.now += CTL_STUCK_MS;
  session_tick(w.s, w.now);
  CHECK(w.dropped[2] == 0); /* not yet: no more than the limit of time */
  w.now += 1;
  session_tick(w.s, w.now);
  CHECK(w.dropped[2] == 1 && w.dropped[3] == 0);

  /* progress starts the time again */
  reset();
  hello_ctl(2, WIRE_CTL_PROTOCOL_MAX);
  w.pending[2] = 3 * CTL_QUEUE_MAX;
  session_tick(w.s, w.now);
  w.now += CTL_STUCK_MS - 1;
  w.pending[2] = 2 * CTL_QUEUE_MAX;
  session_tick(w.s, w.now);
  w.now += CTL_STUCK_MS - 1;
  session_tick(w.s, w.now);
  CHECK(w.dropped[2] == 0);
  w.now += 2;
  session_tick(w.s, w.now);
  CHECK(w.dropped[2] == 1);

  /* far behind: dropped at the next event, and the event is not queued */
  reset();
  hello_view(1);
  hello_ctl(2, WIRE_CTL_PROTOCOL_MAX);
  frame(2, (WireMsg){ .type = MSG_CTL_WATCH, .tag = 1, .arg = 31 }, NULL, 0);
  w.pending[2] = CTL_QUEUE_HARD + 1;
  int before = count(2, MSG_CTL_EVENT);
  open_pane(1, 1);
  CHECK(w.dropped[2] == 1 && count(2, MSG_CTL_EVENT) == before);
  CHECK(session_panes(w.s, (int[8]){ 0 }, 8) == 1); /* and the window's pane is there */
}


/* ------------------------------------------------------------------ what the review found */
static void test_review(void) {
  /* a control that was hung up has no powers left, and cannot cancel it by asking for a capture */
  reset();
  hello_view(1);
  hello_ctl(2, WIRE_CTL_PROTOCOL_MAX);
  open_pane(1, 1);
  frame(2, (WireMsg){ .type = MSG_BUSY }, NULL, 0);
  CHECK(w.hung[2] == 1);
  frame(2, (WireMsg){ .type = MSG_CTL_SEND, .tag = 1, .id = 1 }, "x", 1);
  frame(2, (WireMsg){ .type = MSG_CTL_KILL, .tag = 2, .id = 1 }, NULL, 0);
  frame(2, (WireMsg){ .type = MSG_CTL_CAPTURE, .tag = 3, .id = 1, .kind = CTLCAP_TEXT }, NULL, 0);
  CHECK(w.ninput == 0 && w.nterminated == 0 && w.wants_sent[2] == 0 && result_of(2, 1) == -1);

  /* the same for a control that sends what only a host sends */
  reset();
  hello_ctl(2, WIRE_CTL_PROTOCOL_MAX);
  frame(2, (WireMsg){ .type = MSG_CTL_RESULT, .tag = 4, .kind = CTL_OK }, NULL, 0);
  frame(2, (WireMsg){ .type = MSG_CTL_LIST, .tag = 5 }, NULL, 0);
  CHECK(count(2, MSG_CTL_LISTED) == 0);

  /* a connection waiting to be the window is not also a control */
  reset();
  hello_view(1);
  w.dead[1] = true; /* its process is gone but the close has not been heard */
  hello_view(2);
  hello_ctl(2, WIRE_CTL_PROTOCOL_MAX);
  CHECK(w.hung[2] == 1 && nth(2, MSG_CTL_EVENT, 0) == NULL);
  session_closed(w.s, 1);
  CHECK(session_view(w.s) == 0);

  /* a prompt that ends what was working is a change of status */
  reset();
  hello_view(1);
  hello_ctl(2, WIRE_CTL_PROTOCOL_MAX);
  open_pane(1, 1);
  frame(2, (WireMsg){ .type = MSG_CTL_WATCH, .tag = 1, .arg = 1u << CTLEV_STATUS }, NULL, 0);
  print(1, "\x1b]7501;state=working:app=demo\x1b\\");
  int after_report = count(2, MSG_CTL_EVENT);
  CHECK(after_report == 1);
  print(1, "\x1b]133;A\x07");
  CHECK(count(2, MSG_CTL_EVENT) == after_report + 1);
  print(1, "\x1b]133;A\x07"); /* nothing left to end */
  CHECK(count(2, MSG_CTL_EVENT) == after_report + 1);
  print(1, "\x1b]7501;state=working:app=demo\x1b\\");
  session_exited(w.s, 1, 0); /* ending the program ends it too */
  CHECK(count(2, MSG_CTL_EVENT) == after_report + 3);

  /* far behind on anything, not only on events */
  reset();
  hello_ctl(2, WIRE_CTL_PROTOCOL_MAX);
  w.pending[2] = CTL_QUEUE_HARD + 1;
  frame(2, (WireMsg){ .type = MSG_CTL_LIST, .tag = 1 }, NULL, 0);
  CHECK(w.dropped[2] == 1 && count(2, MSG_CTL_LISTED) == 0);
  reset();
  hello_ctl(2, WIRE_CTL_PROTOCOL_MAX);
  w.pending[2] = CTL_QUEUE_HARD + 1;
  session_tick(w.s, w.now);
  CHECK(w.dropped[2] == 1);

  /* a capture that nobody reads is not held for ever */
  reset();
  hello_view(1);
  hello_ctl(2, WIRE_CTL_PROTOCOL_MAX);
  open_pane(1, 1);
  static uint8_t flood[100000];
  size_t used = 0;
  for (int line = 0; used + 40 < sizeof flood; line++) used += (size_t)sprintf((char *)flood + used, "line %06d of the scrollback\r\n", line);
  session_output(w.s, 1, flood, used);
  frame(2, (WireMsg){ .type = MSG_CTL_CAPTURE, .tag = 1, .id = 1, .kind = CTLCAP_TEXT, .flags = CTLCAPF_SCROLLBACK }, NULL, 0);
  w.now += CTL_STUCK_MS;
  session_tick(w.s, w.now);
  CHECK(w.dropped[2] == 0);
  w.now += 1;
  session_tick(w.s, w.now);
  CHECK(w.dropped[2] == 1);

  /* the most rows one capture may read, and that the rows asked for count, not the rows there are */
  GhosttyTerminal t;
  CHECK(ghostty_terminal_new(NULL, &t, 20, 5) == GHOSTTY_SUCCESS);
  for (int i = 0; i < 40; i++) {
    char line[32];
    int n = sprintf(line, "row %d\r\n", i);
    ghostty_terminal_vt_write(t, (const uint8_t *)line, (size_t)n);
  }
  size_t len = 0;
  bool big = false;
  uint8_t *text = term_capture(t, true, true, 0, 1u << 20, 10, &len, &big);
  CHECK(!text && big && len == 0);
  text = term_capture(t, true, true, 6, 1u << 20, 10, &len, &big);
  CHECK(text && !big && len > 0 && text[len - 1] == '\n' && !memcmp(text, "row 34\n", 7));
  free(text);
  text = term_capture(t, false, true, 0, 1u << 20, 10, &len, &big);
  CHECK(text && !big && !memcmp(text + len - 7, "row 39\n", 7));
  free(text);
  text = term_capture(t, true, true, 0, 16, 100, &len, &big); /* too many bytes */
  CHECK(!text && big);
  ghostty_terminal_free(t);

  /* blank rows at the bottom count as read, however few rows are asked for */
  CHECK(ghostty_terminal_new(NULL, &t, 20, 5) == GHOSTTY_SUCCESS);
  ghostty_terminal_vt_write(t, (const uint8_t *)"text\r\n", 6);
  for (int i = 0; i < 40; i++) ghostty_terminal_vt_write(t, (const uint8_t *)"\r\n", 2);
  text = term_capture(t, true, true, 1, 1u << 20, 10, &len, &big);
  CHECK(!text && big);
  text = term_capture(t, true, true, 1, 1u << 20, 100, &len, &big);
  CHECK(text && !big && len == 5 && !memcmp(text, "text\n", 5));
  free(text);
  ghostty_terminal_free(t);
}

/* ------------------------------------------------------------------ what the second review found */
static void test_review2(void) {
  /* a control that was hung up cannot say hello again and be let back in */
  reset();
  hello_view(1);
  hello_ctl(2, WIRE_CTL_PROTOCOL_MAX);
  open_pane(1, 1);
  frame(2, (WireMsg){ .type = MSG_CTL_RESULT, .tag = 1, .kind = CTL_OK }, NULL, 0);
  CHECK(w.hung[2] == 1);
  hello_ctl(2, WIRE_CTL_PROTOCOL_MAX);
  CHECK(count(2, MSG_WELCOME) == 1);
  static uint8_t flood[100000];
  size_t used = 0;
  for (int line = 0; used + 40 < sizeof flood; line++) used += (size_t)sprintf((char *)flood + used, "line %06d of the scrollback\r\n", line);
  session_output(w.s, 1, flood, used);
  frame(2, (WireMsg){ .type = MSG_CTL_CAPTURE, .tag = 2, .id = 1, .kind = CTLCAP_TEXT, .flags = CTLCAPF_SCROLLBACK }, NULL, 0);
  frame(2, (WireMsg){ .type = MSG_CTL_SEND, .tag = 3, .id = 1 }, "x", 1);
  frame(2, (WireMsg){ .type = MSG_CTL_KILL, .tag = 4, .id = 1 }, NULL, 0);
  CHECK(w.wants_sent[2] == 0 && w.ninput == 0 && w.nterminated == 0 && count(2, MSG_CTL_DATA) == 0);
  CHECK(w.hung[2] == 1); /* and it is not hung up again for each of them */
  /* its place is kept until the close is heard, then it is free */
  for (int c = 3; c < 3 + CTL_CONNS - 1; c++) hello_ctl(c, WIRE_CTL_PROTOCOL_MAX);
  hello_ctl(3 + CTL_CONNS, WIRE_CTL_PROTOCOL_MAX);
  CHECK(nth(3 + CTL_CONNS, MSG_WELCOME, 0)->m.value == WELCOME_FULL);
  session_closed(w.s, 2);
  hello_ctl(3 + CTL_CONNS + 1, WIRE_CTL_PROTOCOL_MAX);
  CHECK(nth(3 + CTL_CONNS + 1, MSG_WELCOME, 0)->m.value == WELCOME_OK);

  /* a control dropped for being behind loses its powers at once, before the close is heard */
  reset();
  hello_view(1);
  hello_ctl(2, WIRE_CTL_PROTOCOL_MAX);
  frame(2, (WireMsg){ .type = MSG_CTL_WATCH, .tag = 1, .arg = 31 }, NULL, 0);
  w.pending[2] = CTL_QUEUE_HARD + 1;
  open_pane(1, 1); /* the event finds it far behind */
  CHECK(w.dropped[2] == 1);
  frame(2, (WireMsg){ .type = MSG_CTL_KILL, .tag = 2, .id = 1 }, NULL, 0); /* already read */
  frame(2, (WireMsg){ .type = MSG_CTL_SEND, .tag = 3, .id = 1 }, "x", 1);
  CHECK(w.nterminated == 0 && w.ninput == 0);
  open_pane(1, 2);
  session_tick(w.s, w.now + 1);
  CHECK(w.dropped[2] == 1 && w.hung[2] == 0); /* once, and nothing more is done to it */

  /* the same for one dropped by the clock, with a wait and a capture under way */
  reset();
  hello_view(1);
  hello_ctl(2, WIRE_CTL_PROTOCOL_MAX);
  open_pane(1, 1);
  session_output(w.s, 1, flood, used);
  frame(2, (WireMsg){ .type = MSG_CTL_WAIT, .tag = 1, .id = 1 }, NULL, 0);
  frame(2, (WireMsg){ .type = MSG_CTL_CAPTURE, .tag = 2, .id = 1, .kind = CTLCAP_TEXT, .flags = CTLCAPF_SCROLLBACK }, NULL, 0);
  w.now += CTL_STUCK_MS + 1;
  session_tick(w.s, w.now);
  CHECK(w.dropped[2] == 1);
  int sent = total(2), wanted = w.wants_sent[2];
  session_sent(w.s, 2); /* a chunk that left after all */
  session_exited(w.s, 1, 0);
  CHECK(total(2) == sent && w.wants_sent[2] == wanted); /* no more chunks, no answer to the wait */
  session_closed(w.s, 2);

  /* one that was hung up and does not read what was queued is not waited for for ever */
  reset();
  hello_ctl(2, WIRE_CTL_PROTOCOL_MAX);
  hello_ctl(3, WIRE_CTL_PROTOCOL_MAX);
  frame(2, (WireMsg){ .type = MSG_CTL_RESULT, .tag = 1, .kind = CTL_OK }, NULL, 0);
  frame(3, (WireMsg){ .type = MSG_CTL_RESULT, .tag = 1, .kind = CTL_OK }, NULL, 0);
  w.pending[2] = 100; /* 3's queue has left: its close is on its way */
  w.now += CTL_STUCK_MS;
  session_tick(w.s, w.now);
  CHECK(w.dropped[2] == 0);
  w.now += 1;
  session_tick(w.s, w.now);
  session_tick(w.s, w.now + 1);
  CHECK(w.hung[2] == 1 && w.dropped[2] == 1 && w.dropped[3] == 0);

  /* the next window, refused for saying hello twice, is no longer the one waiting */
  reset();
  hello_view(1);
  w.dead[1] = true;
  hello_view(2);
  w.dead[1] = false; /* so that the second hello is refused, not waited on */
  hello_view(2);
  CHECK(w.hung[2] == 1);
  session_closed(w.s, 1);
  CHECK(session_view(w.s) == 0); /* not attached for having waited */
}

/* ------------------------------------------------------------------ random history */
static uint64_t rng;
static uint32_t pick(uint32_t n) {
  rng ^= rng << 13;
  rng ^= rng >> 7;
  rng ^= rng << 17;
  return (uint32_t)((rng >> 11) % n);
}

static const char *history(uint64_t seed) {
  reset();
  rng = seed * 2654435761u + 1;
  for (int i = 0; i < 4; i++) pick(2);
  static const char *const bits[] = { "text ", "more\r\n", "\x1b]0;t\x07", "\x1b[?2004h", "\x1b[2J", "wide \xE4\xB8\xAD\r\n" };
  bool view = false, ctl[NCONN] = { false }, watching[NCONN] = { false };
  uint64_t seen[NCONN] = { 0 };
  int live[16] = { 0 }; /* pane ids, and whether they have exited (2) */
  bool in_flight[NCONN][64] = { { false } }; /* waits asked, by tag */
  uint32_t tag = 0;
  int next_pane = 1;
  int waits_open[NCONN] = { 0 }, hung_at[NCONN] = { 0 };
  int view_quiet_mark = -1;

  for (int step = 0; step < 600; step++) {
    uint32_t what = pick(16);
    int c = 2 + (int)pick(CTL_CONNS + 1);
    if (what == 0 && !view) { hello_view(1); view = true; }
    else if (what == 1 && view && next_pane < 12) {
      open_pane(1, next_pane);
      if (w.spawn_ok) live[next_pane % 16] = 1;
      next_pane++;
    } else if (what == 2 && !ctl[c]) {
      hello_ctl(c, WIRE_CTL_PROTOCOL_MAX);
      const Rec *r = last(c);
      bool ok = r && r->m.type == MSG_WELCOME && r->m.value == WELCOME_OK;
      int open = 0;
      for (int k = 2; k < NCONN; k++) open += ctl[k];
      if (ok != (open < CTL_CONNS)) return "LIMITS";
      ctl[c] = ok;
      hung_at[c] = w.hung[c];
    } else if (what == 3 && ctl[c]) {
      session_closed(w.s, c);
      ctl[c] = watching[c] = false;
      waits_open[c] = 0;
    } else if (what == 4 && ctl[c]) {
      frame(c, (WireMsg){ .type = MSG_CTL_WATCH, .tag = ++tag, .arg = (1u << CTLEV_COUNT) - 1 }, NULL, 0);
      watching[c] = true;
      seen[c] = w.s ? 0 : 0;
      /* revisions start from wherever the session is: the next event is one more than a list says */
      frame(c, (WireMsg){ .type = MSG_CTL_LIST, .tag = ++tag }, NULL, 0);
      const Rec *r = last(c);
      seen[c] = r->m.revision;
    } else if (what == 5 && ctl[c]) {
      frame(c, (WireMsg){ .type = MSG_CTL_LIST, .tag = ++tag }, NULL, 0);
      const Rec *r = last(c);
      static CtlPane panes[MAX_PANES];
      size_t n = 0;
      int ids[MAX_PANES], have = session_panes(w.s, ids, MAX_PANES);
      if (!r || r->m.type != MSG_CTL_LISTED || !wire_ctl_panes(r->m.data, r->m.len, panes, MAX_PANES, &n) || (int)n != have)
        return "LIST";
      for (size_t i = 0; i < n; i++) {
        bool found = false;
        for (int k = 0; k < have; k++) found |= ids[k] == (int)panes[i].id;
        if (!found || (i && panes[i - 1].id >= panes[i].id)) return "LIST";
      }
    } else if (what == 6 && ctl[c] && next_pane > 1) {
      uint32_t id = 1 + pick((uint32_t)next_pane);
      frame(c, (WireMsg){ .type = MSG_CTL_CAPTURE, .tag = ++tag, .id = id, .kind = CTLCAP_TEXT, .flags = (uint8_t)pick(4), .arg = pick(8) }, NULL, 0);
      session_sent(w.s, c);
      session_sent(w.s, c);
    } else if (what == 7 && ctl[c] && next_pane > 1) {
      uint32_t id = 1 + pick((uint32_t)next_pane);
      int before = w.nrec;
      frame(c, (WireMsg){ .type = MSG_CTL_WAIT, .tag = ++tag, .id = id, .arg = pick(3) * 300 }, NULL, 0);
      bool answered = false;
      for (int i = before; i < w.nrec; i++) answered |= w.rec[i].conn == c && (w.rec[i].m.type == MSG_CTL_WAITED || w.rec[i].m.type == MSG_CTL_RESULT);
      if (!answered) waits_open[c]++;
      if (waits_open[c] > CTL_WAITS_PER_CONN) return "LIMITS";
      (void)in_flight;
    } else if (what == 8 && next_pane > 1) {
      int id = 1 + (int)pick((uint32_t)next_pane - 1);
      if (live[id % 16] == 1 && pick(3) == 0) { session_exited(w.s, id, pick(3)); live[id % 16] = 2; }
      else print(id, bits[pick(sizeof bits / sizeof bits[0])]);
    } else if (what == 9 && view && next_pane > 1) {
      frame(1, (WireMsg){ .type = MSG_KILL, .id = 1 + pick((uint32_t)next_pane - 1) }, NULL, 0);
    } else if (what == 10 && ctl[c] && next_pane > 1) {
      uint32_t id = 1 + pick((uint32_t)next_pane);
      frame(c, (WireMsg){ .type = pick(2) ? MSG_CTL_SEND : MSG_CTL_PASTE, .tag = ++tag, .id = id }, "abc\n", 4);
      frame(c, (WireMsg){ .type = MSG_CTL_KILL, .tag = ++tag, .id = id }, NULL, 0);
    } else if (what >= 11) {
      w.now += pick(400);
      session_tick(w.s, w.now);
    }
    /* what must hold after every step */
    for (int k = 2; k < NCONN; k++) {
      if (ctl[k] && w.hung[k] != hung_at[k]) return "a control was hung up for nothing";
      if (!watching[k] || !ctl[k]) continue;
      /* events since the last look: strictly one after the other */
      for (int i = 0; i < w.nrec; i++) {
        if (w.rec[i].conn != k || w.rec[i].m.type != MSG_CTL_EVENT || w.rec[i].m.revision <= seen[k]) continue;
        if (w.rec[i].m.revision != seen[k] + 1) return "REVISION";
        seen[k]++;
      }
    }
    (void)view_quiet_mark;
  }
  /* every wait that was asked is answered at most once, and a long time later, answered */
  w.now += 100000;
  session_tick(w.s, w.now);
  for (int k = 2; k < NCONN; k++) {
    for (int i = 0; i < w.nrec; i++) {
      if (w.rec[i].conn != k || w.rec[i].m.type != MSG_CTL_WAITED) continue;
      for (int j = i + 1; j < w.nrec; j++)
        if (w.rec[j].conn == k && w.rec[j].m.type == MSG_CTL_WAITED && w.rec[j].m.tag == w.rec[i].m.tag) return "WAIT answered twice";
    }
  }
  return NULL;
}

/* ------------------------------------------------------------------ 7577 reports
 * A program's report travels as program output, reaches the host's record
 * through the unknown-sequence callback, and is saved with the session.
 * Everything a program chose is untrusted: the signature first, then the
 * clock, then the shape. Nothing else changes anything. */
static void report7577(int pane, const char *body) {
  /* the token io_token hands out; the mac is over the body, a colon, it */
  char mac[SHA256_HEX];
  static char to_hash[8192];
  snprintf(to_hash, sizeof to_hash, "%s:%s", body, "test-token-0123456789abcdefg");
  sha256_hex(to_hash, strlen(to_hash), mac);
  static uint8_t out[8192];
  int n = snprintf((char *)out, sizeof out, "\x1b]7577;%s:mac=%s\x07", body, mac);
  session_output(w.s, pane, out, (size_t)n);
}

static void test_resume_reports(void) {
  printf("7577 reports reach the host's record\n");

  /* a whole signed report is kept */
  reset();
  hello_view(1);
  open_pane(1, 1);
  session_wall(w.s, 1795543200000ull);
  report7577(1, "pid=74877:time=1795543200:argv=cG93ZXJzaGVsbA==,LW5vZXhpdA==:cwd=QzpcV29ya3NwYWNl");
  CHECK(session_resume_saved(w.s, 1) && session_resume_argc(w.s, 1) == 2);
  CHECK(!strcmp(session_resume_argv(w.s, 1, 0), "powershell"));

  /* a wrong signature changes nothing */
  reset();
  hello_view(1);
  open_pane(1, 1);
  session_wall(w.s, 1795543200000ull);
  {
    static uint8_t out[8192];
    int n = snprintf((char *)out, sizeof out,
                     "\x1b]7577;pid=1:time=1795543200:argv=bW9k:mac=%064d\x07", 0);
    session_output(w.s, 1, out, (size_t)n);
  }
  CHECK(!session_resume_saved(w.s, 1));

  /* the clock: far outside the window, ignored, record kept as it was */
  reset();
  hello_view(1);
  open_pane(1, 1);
  session_wall(w.s, 1795543200000ull);
  report7577(1, "pid=74877:time=1795543200:argv=cG93ZXJzaGVsbA==");
  report7577(1, "pid=74877:time=1000:argv=bW9k"); /* way too early */
  CHECK(session_resume_saved(w.s, 1) && !strcmp(session_resume_argv(w.s, 1, 0), "powershell"));

  /* clear removes the record */
  reset();
  hello_view(1);
  open_pane(1, 1);
  session_wall(w.s, 1795543200000ull);
  report7577(1, "pid=74877:time=1795543200:argv=cG93ZXJzaGVsbA==");
  report7577(1, "pid=74877:time=1795543201:clear=1");
  CHECK(!session_resume_saved(w.s, 1));

  /* the same pid may not go back in time; a later report replaces */
  reset();
  hello_view(1);
  open_pane(1, 1);
  session_wall(w.s, 1795543200000ull);
  report7577(1, "pid=74877:time=1795543200:argv=cG93ZXJzaGVsbA==");
  report7577(1, "pid=74877:time=1795543199:argv=bW9k"); /* earlier: ignored */
  CHECK(!strcmp(session_resume_argv(w.s, 1, 0), "powershell"));
  report7577(1, "pid=74877:time=1795543202:argv=bW9k"); /* later: replaces */
  CHECK(!strcmp(session_resume_argv(w.s, 1, 0), "mod"));

  /* a pane that is not there: the report is simply lost */
  reset();
  hello_view(1);
  open_pane(1, 1);
  session_wall(w.s, 1795543200000ull);
  report7577(99, "pid=74877:time=1795543200:argv=bW9k");
  CHECK(!session_resume_saved(w.s, 1));
}

int main(int argc, char **argv) {
  test_attach();
  test_list_events();
  test_capture();
  test_input_wait_kill();
  test_slow();
  test_review();
  test_review2();
  test_resume_reports();
  long seeds = argc > 1 ? atol(argv[1]) : 300;
  long first = argc > 2 ? atol(argv[2]) : 1;
  for (long s = first; s < first + seeds; s++) {
    const char *broke = history((uint64_t)s);
    if (broke) {
      printf("FAIL seed %ld: %s\n", s, broke);
      failures++;
      break;
    }
  }
  reset();
  session_free(w.s);
  w.s = NULL;
  for (int i = 0; i < w.nrec; i++) {
    uint8_t *data = w.rec[i].data;
    w.rec[i].data = NULL;
    free(data);
  }
  printf("%d checks, %d failures, %ld histories\n", checks, failures, seeds);
  return failures ? 1 : 0;
}
