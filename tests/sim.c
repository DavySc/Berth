/* sim.c - the session host, driven through random histories.
 *
 * The real session.c, wire.c and mirror.c, real libghostty terminals on both
 * sides, and nothing of Windows: this file plays the pipe, the windows and the
 * programs, and a seeded generator picks what happens next. The pipe delivers
 * each direction in order, but how the two directions, the connections and the
 * programs interleave is anybody's guess, as it is in real life.
 *
 * What must hold, however the code is written:
 *   SAME      what a window shows is a state the host's terminal has been in
 *   CAUGHTUP  with nothing in flight, window and host agree
 *   HOME      opening a window after the last one is gone gets the session
 *
 * Usage:  sim [seeds [first]]      a failure prints its seed; "sim 1 SEED -v"
 *                                  replays it and tells the whole story
 *         --no-resize              windows never resize
 *         --tidy                   the host notices that a window is gone before
 *                                  it reads another window's greeting
 * (The two options switch off what protocol 1 is known to get wrong.) */
#include "../src/check.h"
#include "../src/mirror.h"
#include "../src/session.h"
#include "../src/settings.h"
#include "../src/term.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define STEPS 400     /* per history */
#define WINDOWS 6     /* connections in one history, at most */
#define PANES 4       /* panes at a time: enough to attach several */
#define QUEUE 512     /* frames in flight in one direction */
#define TRACE 48

static bool no_resize, tidy, verbose;

/* ------------------------------------------------------------------ chance and story */
static uint64_t rng;
static uint32_t pick(uint32_t n) { /* 0..n-1 */
  rng ^= rng << 13;
  rng ^= rng >> 7;
  rng ^= rng << 17;
  return (uint32_t)((rng >> 11) % n);
}
static bool chance(uint32_t percent) { return pick(100) < percent; }

static char trace[TRACE][120];
static unsigned ntrace;
static void tell(const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(trace[ntrace % TRACE], sizeof trace[0], fmt, ap);
  va_end(ap);
  if (verbose) puts(trace[ntrace % TRACE]);
  ntrace++;
}

/* ------------------------------------------------------------------ what is compared */
/* Size, cursor, screen and all text of a terminal, as one number. */
static uint64_t digest(GhosttyTerminal t) {
  uint16_t cols = 0, rows = 0, x = 0, y = 0;
  GhosttyTerminalScreen screen = GHOSTTY_TERMINAL_SCREEN_PRIMARY;
  ghostty_terminal_get(t, GHOSTTY_TERMINAL_DATA_COLS, &cols);
  ghostty_terminal_get(t, GHOSTTY_TERMINAL_DATA_ROWS, &rows);
  ghostty_terminal_get(t, GHOSTTY_TERMINAL_DATA_CURSOR_X, &x);
  ghostty_terminal_get(t, GHOSTTY_TERMINAL_DATA_CURSOR_Y, &y);
  ghostty_terminal_get(t, GHOSTTY_TERMINAL_DATA_ACTIVE_SCREEN, &screen);
  uint64_t h = 1469598103934665603u;
  const uint32_t head[5] = { cols, rows, x, y, (uint32_t)screen };
  for (size_t i = 0; i < sizeof head; i++) h = (h ^ ((const uint8_t *)head)[i]) * 1099511628211u;

  GhosttyFormatter f = NULL;
  uint8_t *text = NULL;
  size_t len = 0;
  bool yes = true;
  ASSERT(ghostty_formatter_terminal_new(NULL, &f, t) == GHOSTTY_SUCCESS);
  ghostty_formatter_set(f, GHOSTTY_FORMATTER_OPT_TRIM, &yes);
  ASSERT(ghostty_formatter_format_alloc(f, NULL, &text, &len) == GHOSTTY_SUCCESS);
  for (size_t i = 0; i < len; i++) h = (h ^ text[i]) * 1099511628211u;
  ghostty_free(NULL, text, len);
  ghostty_formatter_free(f);
  return h;
}

/* ------------------------------------------------------------------ the world */
typedef struct {
  uint8_t type;
  bool eof;
  uint8_t *data;
  size_t len;
  uint64_t shows; /* toward a window: the host's terminal right after this */
  bool checked;   /* shows is meant to be compared */
} Frame;

typedef struct { Frame at[QUEUE]; unsigned head, n; } Pipe;

typedef struct { int id; GhosttyTerminal term; int cols, rows; bool exited; } Copy;

typedef struct {
  bool used, alive;    /* alive: the window's process runs */
  bool closed;         /* the session has heard that the connection ended */
  bool hung_up;        /* the session asked for it to end */
  bool welcomed, ready;/* got WELCOME_OK; got END */
  bool wants_sent;     /* the session waits to hear that its frames left */
  Pipe up, down;
  Copy copy[PANES * 2];
  int next_id;
} Window;

static struct {
  Session *s;
  Window w[WINDOWS + 1]; /* connection numbers are indexes; 0 is nobody */
  int nwindows;
  struct { int id; bool alive; char held[160]; size_t nheld; } program[64];
  const char *broken;    /* which property, or NULL */
} world;

static void broke(const char *property, const char *why) {
  if (world.broken) return;
  world.broken = property;
  tell("!! %s: %s", property, why);
}

static void push(Pipe *p, uint8_t type, bool eof, const void *a, size_t na, const void *b, size_t nb) {
  ASSERT(p->n < QUEUE);
  Frame *f = &p->at[(p->head + p->n++) % QUEUE];
  *f = (Frame){ .type = type, .eof = eof, .len = na + nb };
  f->data = malloc(f->len ? f->len : 1);
  ASSERT(f->data);
  if (na) memcpy(f->data, a, na);
  if (nb) memcpy(f->data + na, b, nb);
}

static Frame pop(Pipe *p) {
  ASSERT(p->n);
  Frame f = p->at[p->head];
  p->head = (p->head + 1) % QUEUE;
  p->n--;
  return f;
}

static void drop_all(Pipe *p) {
  while (p->n) free(pop(p).data);
}

/* A window's frame, encoded as link_send encodes it. */
static void say(Window *w, const WireMsg *m, const void *data, size_t len) {
  uint8_t fixed[WIRE_MAX_PAYLOAD_FIXED];
  size_t n = wire_fixed(m, fixed);
  if (w->up.n < QUEUE - 1) push(&w->up, m->type, false, fixed, n, data, len);
}

/* ------------------------------------------------------------------ what the session asks for */
static void io_send(void *ctx, int conn, const WireMsg *m, const void *data, size_t len) {
  (void)ctx;
  Window *w = &world.w[conn];
  if (!w->alive || w->closed) return; /* writing to a closed pipe goes nowhere */
  uint8_t fixed[WIRE_MAX_PAYLOAD_FIXED];
  size_t n = wire_fixed(m, fixed);
  push(&w->down, m->type, false, fixed, n, data, len);
  if (m->type == MSG_WELCOME && m->value == WELCOME_TAKEN) {
    bool another = false;
    for (int i = 1; i <= world.nwindows; i++) another |= i != conn && world.w[i].alive;
    if (!another) broke("HOME", "a window was refused with no other window running");
  }
  GhosttyTerminal t = m->type == MSG_DATA || m->type == MSG_SNAPSHOT ? session_terminal(world.s, (int)m->id) : NULL;
  if (t) {
    Frame *f = &w->down.at[(w->down.head + w->down.n - 1) % QUEUE];
    f->shows = digest(t);
    f->checked = true;
  }
}

static void io_when_sent(void *ctx, int conn) { (void)ctx; world.w[conn].wants_sent = true; }
static void io_hangup(void *ctx, int conn) { (void)ctx; world.w[conn].hung_up = true; }

static int program_slot(int pane) {
  for (int i = 0; i < 64; i++)
    if (world.program[i].alive && world.program[i].id == pane) return i;
  return -1;
}

static bool io_spawn(void *ctx, const SessionSpawn *what) {
  (void)ctx;
  if (chance(8)) { tell("   starting pane %d fails", what->pane); return false; }
  ASSERT(program_slot(what->pane) < 0);
  for (int i = 0; i < 64; i++)
    if (!world.program[i].alive) {
      world.program[i].id = what->pane;
      world.program[i].alive = true;
      world.program[i].nheld = 0;
      return true;
    }
  return false;
}

static void io_input(void *ctx, int pane, const void *data, size_t len) {
  (void)ctx; (void)data; (void)len;
  ASSERT(program_slot(pane) >= 0);
}

static void io_resize(void *ctx, int pane, int cols, int rows) {
  (void)ctx;
  ASSERT(program_slot(pane) >= 0 && cols >= 2 && rows >= 1);
}

static void io_end(void *ctx, int pane) {
  (void)ctx;
  int i = program_slot(pane);
  ASSERT(i >= 0); /* only what was started, and only once */
  world.program[i].alive = false;
  tell("   pane %d ends", pane);
}

static bool io_busy(void *ctx, int pane) { (void)ctx; return pane % 2 == 0; }

/* ------------------------------------------------------------------ what programs print */
static void program_prints(int i) {
  static const char *const bits[] = {
    "hello ", "world", "\r\n", "\r\n", "\r\n", "x", " ", "\t", "\b",
    "a line long enough to wrap more than once on a narrow screen, with words in it ",
    "\x1b[999G<edge>", "\x1b[999G\x1b[3Dok", "\x1b[H", "\x1b[3;3H", "\x1b[2J", "\x1b[K", "\x1b[S", "\x1b[T",
    "\x1b[2;4r", "\x1b[r", "\x1b[31m", "\x1b[0m", "\x1b[?1049h", "\x1b[?1049l", "\x1b]0;a title\x07",
    "\x1b[6n", "\x1b[?25l", "\x1b[4h", "\x1b[4l", "\x1b[?7l", "\x1b[?7h", "\x1b" "7", "\x1b" "8",
    "\xe4\xb8\xad\xe6\x96\x87", "\xf0\x9f\x98\x80", "e\xcc\x81",
  };
  char out[1024];
  size_t n = world.program[i].nheld;
  memcpy(out, world.program[i].held, n);
  world.program[i].nheld = 0;
  for (uint32_t k = 1 + pick(8); k; k--) {
    const char *b = bits[pick((uint32_t)(sizeof bits / sizeof bits[0]))];
    size_t len = strlen(b);
    if (n + len > sizeof out) break;
    memcpy(out + n, b, len);
    n += len;
  }
  /* programs do not write whole sequences: cut anywhere, send the rest later */
  if (chance(40) && n > 1) {
    size_t keep = 1 + pick((uint32_t)(n < 100 ? n - 1 : 100));
    memcpy(world.program[i].held, out + n - keep, keep);
    world.program[i].nheld = keep;
    n -= keep;
  }
  tell("pane %d prints %zu bytes", world.program[i].id, n);
  session_output(world.s, world.program[i].id, (const uint8_t *)out, n);
}

/* ------------------------------------------------------------------ what windows do */
static Copy *copy_of(Window *w, int id) {
  for (int i = 0; i < PANES * 2; i++)
    if (w->copy[i].term && w->copy[i].id == id) return &w->copy[i];
  return NULL;
}

static Copy *new_copy(Window *w, int id, int cols, int rows) {
  for (int i = 0; i < PANES * 2; i++) {
    Copy *c = &w->copy[i];
    if (c->term) continue;
    *c = (Copy){ .id = id, .cols = cols, .rows = rows };
    ASSERT(ghostty_terminal_new(NULL, &c->term, (uint16_t)cols, (uint16_t)rows) == GHOSTTY_SUCCESS);
    Settings set;
    settings_defaults(&set);
    term_apply_scrollback(c->term, &set);
    term_apply_settings(c->term, &set, true);
    return c;
  }
  return NULL;
}

static void drop_copy(Copy *c) {
  ghostty_terminal_free(c->term);
  c->term = NULL;
}

static int copies(const Window *w) {
  int n = 0;
  for (int i = 0; i < PANES * 2; i++) n += w->copy[i].term != NULL;
  return n;
}

static void close_window(int conn) {
  Window *w = &world.w[conn];
  w->alive = false;
  drop_all(&w->down); /* nobody will read it */
  for (int i = 0; i < PANES * 2; i++)
    if (w->copy[i].term) drop_copy(&w->copy[i]);
  push(&w->up, 0, true, NULL, 0, NULL, 0);
}

static bool any_alive(void) {
  for (int i = 1; i <= world.nwindows; i++)
    if (world.w[i].alive) return true;
  return false;
}

static void open_window(void) {
  Window *w = &world.w[++world.nwindows];
  *w = (Window){ .used = true, .alive = true };
  tell("window %d opens", world.nwindows);
  WireMsg m = { .type = MSG_HELLO, .protocol = WIRE_PROTOCOL, .value = HELLO_ATTACH };
  say(w, &m, NULL, 0);
}

/* The window reads the next frame from the host. */
static void window_reads(int conn) {
  Window *w = &world.w[conn];
  Frame f = pop(&w->down);
  WireMsg m;
  if (!wire_parse(f.type, f.data, f.len, &m)) broke("SAME", "the host sent a frame that does not parse");
  else switch (m.type) {
    case MSG_WELCOME:
      tell("window %d is told: %s", conn, m.value == WELCOME_OK ? "welcome" : "taken");
      if (m.value != WELCOME_OK) {
        close_window(conn);
        break;
      }
      w->welcomed = true;
      w->next_id = (int)m.next_id;
      break;
    case MSG_PANE: {
      tell("window %d reads pane %u", conn, m.id);
      static PaneState state;
      if (!wire_state(m.data, m.len, &state)) { broke("SAME", "bad pane state"); break; }
      Copy *c = new_copy(w, (int)m.id, m.cols, m.rows);
      if (c) c->exited = m.exited != 0;
      break;
    }
    case MSG_SNAPSHOT: {
      Copy *c = copy_of(w, (int)m.id);
      GhosttyTerminal t = NULL;
      if (!c) break;
      if (!mirror_decode(m.data, m.len, &t)) { broke("SAME", "a snapshot does not decode"); break; }
      ghostty_terminal_free(c->term);
      c->term = t;
      if (f.checked && digest(t) != f.shows) broke("SAME", "a snapshot differs from its terminal");
      break;
    }
    case MSG_DATA: {
      Copy *c = copy_of(w, (int)m.id);
      if (!c) break;
      mirror_frame(c->term, &m);
      if (f.checked && digest(c->term) != f.shows) broke("SAME", "after output the copy differs");
      break;
    }
    case MSG_EXITED: {
      Copy *c = copy_of(w, (int)m.id);
      if (c) c->exited = true;
      break;
    }
    case MSG_FAILED: {
      Copy *c = copy_of(w, (int)m.id);
      if (c) drop_copy(c);
      break;
    }
    case MSG_END:
      tell("window %d has everything", conn);
      w->ready = true;
      break;
    default: break;
  }
  free(f.data);
}

/* The window the user is looking at does something. */
static void window_acts(int conn) {
  Window *w = &world.w[conn];
  Copy *some = NULL;
  int n = 0;
  for (int i = 0; i < PANES * 2; i++)
    if (w->copy[i].term && !pick((uint32_t)++n)) some = &w->copy[i];
  uint32_t what = pick(100);
  if (what < 22) {
    if (copies(w) >= PANES) return;
    int cols = 8 + (int)pick(30), rows = 2 + (int)pick(8);
    Copy *c = new_copy(w, w->next_id, cols, rows);
    if (!c) return;
    ghostty_terminal_resize(c->term, (uint16_t)cols, (uint16_t)rows, 8, 16);
    tell("window %d wants new pane %d, %dx%d", conn, w->next_id, cols, rows);
    WireMsg m = { .type = MSG_NEW, .id = (uint32_t)w->next_id++, .cols = (uint16_t)cols, .rows = (uint16_t)rows,
                  .cell_w = 8, .cell_h = 16 };
    say(w, &m, L"program", 7 * sizeof(wchar_t));
  } else if (what < 60) {
    if (!some || no_resize) return;
    some->cols = 8 + (int)pick(30);
    some->rows = 2 + (int)pick(8);
    WireMsg m = { .type = MSG_RESIZE, .id = (uint32_t)some->id, .cols = (uint16_t)some->cols,
                  .rows = (uint16_t)some->rows, .cell_w = 8, .cell_h = 16 };
    tell("window %d wants pane %d at %dx%d", conn, some->id, some->cols, some->rows);
    mirror_resize_wanted(some->term, &m);
    say(w, &m, NULL, 0);
  } else if (what < 66) {
    if (!some) return;
    tell("window %d closes pane %d", conn, some->id);
    WireMsg m = { .type = MSG_KILL, .id = (uint32_t)some->id };
    say(w, &m, NULL, 0);
    drop_copy(some);
  } else if (what < 80) {
    if (!some) return;
    WireMsg m = { .type = MSG_INPUT, .id = (uint32_t)some->id };
    say(w, &m, "ls\r", 3);
  } else if (what < 85) {
    static const char *const config[] = { "theme = paper\n", "theme = ghostty-ish\n", "on_exit = keep\n",
                                          "on_exit = close\n", "cursor_style = bar\n" };
    const char *text = config[pick(5)];
    WireMsg m = { .type = MSG_CONFIG };
    tell("window %d sets %.*s", conn, (int)strlen(text) - 1, text);
    say(w, &m, text, strlen(text));
  } else if (what < 90) {
    WireMsg m = { .type = chance(50) ? MSG_BUSY : MSG_LAYOUT };
    say(w, &m, "x", m.type == MSG_LAYOUT ? 1 : 0);
  }
}

/* ------------------------------------------------------------------ the pipe */
/* --tidy: this window's greeting waits behind the news of one that is gone. */
static bool held_back(int conn) {
  if (!tidy || world.w[conn].welcomed || !world.w[conn].alive) return false;
  for (int i = 1; i <= world.nwindows; i++)
    if (!world.w[i].alive && !world.w[i].closed) return true;
  return false;
}

static void host_reads(int conn) {
  Window *w = &world.w[conn];
  Frame f = pop(&w->up);
  if (f.eof) {
    tell("host sees connection %d end", conn);
    w->closed = true;
    session_closed(world.s, conn);
  } else {
    tell("host reads '%c' from window %d", f.type, conn);
    session_frame(world.s, conn, f.type, f.data, f.len);
  }
  free(f.data);
}

/* A connection the session hung up on ends: it reads nothing more. */
static void finish_hangup(int conn) {
  Window *w = &world.w[conn];
  if (w->down.n && w->alive) { window_reads(conn); return; }
  tell("connection %d is closed by the host", conn);
  if (w->alive) close_window(conn);
  drop_all(&w->up);
  w->closed = true;
  session_closed(world.s, conn);
}

/* Something happens: one of the things that could. */
static void step(void) {
  enum { H_READS, W_READS, SENT, HANGUP, PRINT, EXIT, ACT, CLOSE, OPEN, JUNK };
  struct { int what, who; } can[256];
  uint32_t weight[256], total = 0;
  int n = 0;
#define CAN(k, x, wt) do { if (n < 256) { can[n].what = (k); can[n].who = (x); weight[n] = (wt); total += (wt); n++; } } while (0)
  for (int i = 1; i <= world.nwindows; i++) {
    Window *w = &world.w[i];
    if (w->closed) continue;
    if (w->hung_up) { CAN(HANGUP, i, 20); continue; }
    if (w->up.n && !held_back(i)) CAN(H_READS, i, 18);
    if (w->alive && w->down.n) CAN(W_READS, i, 18);
    if (w->wants_sent) CAN(SENT, i, 10);
    if (w->alive && w->ready) { CAN(ACT, i, 14); CAN(CLOSE, i, 2); }
    else if (w->alive) CAN(CLOSE, i, 1);
  }
  for (int i = 0; i < 64; i++)
    if (world.program[i].alive) { CAN(PRINT, i, 8); CAN(EXIT, i, 1); }
  if (world.nwindows < WINDOWS) CAN(OPEN, 0, any_alive() ? 1 : 12);
  for (int i = 1; i <= world.nwindows; i++)
    if (world.w[i].alive && world.w[i].welcomed && !world.w[i].hung_up) CAN(JUNK, i, 1);
  if (!total) return;
  uint32_t r = pick(total);
  int k = 0;
  while (r >= weight[k]) r -= weight[k++];
  int who = can[k].who;
  switch (can[k].what) {
    case H_READS: host_reads(who); break;
    case W_READS: window_reads(who); break;
    case SENT:
      world.w[who].wants_sent = false;
      tell("host hears that connection %d is written", who);
      session_sent(world.s, who);
      break;
    case HANGUP: finish_hangup(who); break;
    case PRINT: program_prints(who); break;
    case EXIT: {
      uint32_t code = chance(50) ? 0 : 1;
      tell("pane %d's program exits with %u", world.program[who].id, code);
      session_exited(world.s, world.program[who].id, code);
      break;
    }
    case ACT: window_acts(who); break;
    case CLOSE: tell("window %d closes", who); close_window(who); break;
    case OPEN: open_window(); break;
    case JUNK:
      if (chance(10)) { /* a window that stops making sense is dropped */
        uint8_t bytes[4] = { 1, 2, 3, 4 };
        tell("window %d sends nonsense", who);
        if (world.w[who].up.n < QUEUE - 1)
          push(&world.w[who].up, (uint8_t)pick(256), false, bytes, pick(5), NULL, 0);
      }
      break;
  }
#undef CAN
}

/* Delivers everything in flight, then compares. */
static void settle(void) {
  for (bool more = true; more && !world.broken;) {
    more = false;
    for (int i = 1; i <= world.nwindows && !world.broken; i++) {
      Window *w = &world.w[i];
      if (w->closed) continue;
      if (w->hung_up) finish_hangup(i);
      else if (w->up.n && !held_back(i)) host_reads(i);
      else if (w->alive && w->down.n) window_reads(i);
      else if (w->wants_sent) { w->wants_sent = false; session_sent(world.s, i); }
      else continue;
      more = true;
    }
  }
  for (int i = 1; i <= world.nwindows && !world.broken; i++) {
    Window *w = &world.w[i];
    if (!w->alive || w->closed) continue;
    if (session_view(world.s) != i) continue;
    if (!w->ready) { broke("CAUGHTUP", "the window never got everything"); continue; }
    int ids[64], npanes = session_panes(world.s, ids, 64);
    if (npanes != copies(w)) broke("CAUGHTUP", "window and host disagree about which panes exist");
    for (int p = 0; p < npanes && !world.broken; p++) {
      Copy *c = copy_of(w, ids[p]);
      if (!c) broke("CAUGHTUP", "the window lacks a pane");
      else if (digest(c->term) != digest(session_terminal(world.s, ids[p])))
        broke("CAUGHTUP", "a copy differs from the host's terminal");
    }
  }
}

/* One history. Returns the property that broke, or NULL. */
static const char *history(uint64_t seed) {
  static const SessionIo io = { NULL, io_send, io_when_sent, io_hangup, io_spawn,
                                io_input, io_resize, io_end, io_busy };
  memset(&world, 0, sizeof world);
  rng = seed * 2654435761u + 1;
  ntrace = 0;
  for (int i = 0; i < 4; i++) pick(2);
  world.s = session_new(&io);
  ASSERT(world.s);
  for (int i = 0; i < STEPS && !world.broken && !session_quit(world.s); i++) {
    step();
    if (chance(3)) settle();
  }
  if (!world.broken) settle();
  session_free(world.s);
  for (int i = 0; i < 64; i++) ASSERT(!world.program[i].alive); /* none left behind */
  for (int i = 1; i <= world.nwindows; i++) {
    drop_all(&world.w[i].up);
    drop_all(&world.w[i].down);
    for (int p = 0; p < PANES * 2; p++)
      if (world.w[i].copy[p].term) drop_copy(&world.w[i].copy[p]);
  }
  return world.broken;
}

int main(int argc, char **argv) {
  unsigned long long seeds = 2000, first = 1;
  int numbers = 0;
  for (int i = 1; i < argc; i++) {
    if (!strcmp(argv[i], "--no-resize")) no_resize = true;
    else if (!strcmp(argv[i], "--tidy")) tidy = true;
    else if (!strcmp(argv[i], "-v")) verbose = true;
    else if (numbers++ == 0) seeds = strtoull(argv[i], NULL, 10);
    else first = strtoull(argv[i], NULL, 10);
  }
  /* each property is reported once, with the first seed that breaks it */
  static const char *const names[] = { "SAME", "CAUGHTUP", "HOME" };
  unsigned long long failed[3] = { 0 }, example[3] = { 0 };
  for (unsigned long long seed = first; seed < first + seeds; seed++) {
    const char *bad = history(seed);
    for (int i = 0; bad && i < 3; i++)
      if (!strcmp(bad, names[i]) && !failed[i]++) example[i] = seed;
  }
  int broken = 0;
  for (int i = 0; i < 3; i++) {
    if (!failed[i]) continue;
    broken++;
    printf("FAIL %s broke in %llu of %llu histories; first with seed %llu:\n", names[i], failed[i], seeds,
           example[i]);
    history(example[i]);
    for (unsigned k = ntrace > TRACE ? ntrace - TRACE : 0; k < ntrace; k++) printf("    %s\n", trace[k % TRACE]);
  }
  if (!broken) printf("sim: %llu histories of %d events, SAME, CAUGHTUP and HOME held\n", seeds, STEPS);
  return broken ? 1 : 0;
}
