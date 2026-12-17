#include "session.h"
#include "check.h"
#include "resume.h"
#include "settings.h"
#include "status.h"
#include "term.h"
#include "text.h"
#include "workspace.h"
#include <stdlib.h>
#include <string.h>

#define PANE_ID_MAX 999999999u

typedef struct {
  int id;
  Session *session; /* for the terminal's callbacks */
  GhosttyTerminal term;
  PaneMeta meta;
  TermWatch watch;
  bool exited;
  uint32_t exit_code;
  int cols, rows;
  uint32_t status_key; /* what a control was last told of the status: count and winning state */
  /* what the pane was started with, kept for a restart (OSC 7577) */
  wchar_t cmdline[WIRE_MAX_CMDLINE + 1];
  char folder[WIRE_MAX_FOLDER + 1];
  char token[RESUME_TOKEN_MAX + 1]; /* OSC7577_TOKEN, "" when resume is not offered */
  ResumeRecord record; /* the last report this pane accepted; NULL record.pid 0: none */
  bool record_live;   /* a record is held */
} Pane;

typedef struct {
  bool used;
  uint32_t tag, pane;
  uint64_t deadline; /* 0: none */
} Wait;

/* A control connection. */
typedef struct {
  int conn; /* 0: free */
  uint32_t watch;
  Wait wait[CTL_WAITS_PER_CONN];
  uint8_t *cap; /* a capture on its way out */
  size_t cap_len, cap_at;
  uint32_t cap_tag;
  bool capturing;
  uint64_t cap_since; /* when the last chunk went out */
  size_t least; /* the smallest backlog seen since it last shrank */
  uint64_t since;
  bool backed_up;
  bool over; /* hung up or dropped: it is heard and answered no more, and keeps its place until the close */
  bool closing; /* over by a hangup, so what is queued must leave first; `since` is when */
} Ctl;

struct Session {
  SessionIo io;
  Pane *pane[MAX_PANES]; /* non-NULL: complete, and its program was started */
  int next_id;
  Settings set;
  char layout[WORKSPACE_MAX_TEXT];
  size_t layout_len;

  int view;          /* the window's connection, 0 if there is none */
  bool attaching;    /* it is still being sent the panes */
  int sent_up_to;    /* while attaching: the highest pane id sent */
  int waiting;       /* the next window, until the closed one's end arrives */

  bool quit, had_view;
  uint8_t encoded[WIRE_MAX_STATE];

  Ctl ctl[CTL_CONNS];
  bool control_on, freeing;
  uint64_t revision, now;
  uint64_t wall_ms;    /* the wall clock, for the 7577 time window */
};

/* ------------------------------------------------------------------ to the window */
/* Does the window have this pane? Then every change to it must be sent. */
static bool streams(const Session *s, const Pane *p) {
  return s->view && (!s->attaching || p->id <= s->sent_up_to);
}

static void view_send(Session *s, const WireMsg *m, const void *data, size_t len) {
  ASSERT(s->view);
  s->io.send(s->io.ctx, s->view, m, data, len);
}

static void event(Session *s, uint8_t kind, uint32_t id, uint32_t value);
static void wait_fire(Session *s, uint32_t pane, uint8_t outcome, uint32_t code);

/* ------------------------------------------------------------------ terminal callbacks */
static Pane *owner_of(void *userdata) { return ((TermWatch *)userdata)->owner; }

static void on_write_pty(GhosttyTerminal t, void *ud, const uint8_t *data, size_t len) {
  (void)t;
  Pane *p = owner_of(ud);
  p->session->io.input(p->session->io.ctx, p->id, data, len);
}

/* Only the reply is ours; the window does the writing from the same output.
 * With no window there is no clipboard to write to. */
static void on_clipboard(GhosttyTerminal t, void *ud, const GhosttyClipboardWrite *w) {
  (void)t;
  const Session *s = owner_of(ud)->session;
  GhosttyClipboardWriteReply reply = GHOSTTY_INIT_SIZED(GhosttyClipboardWriteReply);
  reply.result = s->set.clipboard_write && s->view ? GHOSTTY_CLIPBOARD_WRITE_RESULT_SUCCESS
                                                   : GHOSTTY_CLIPBOARD_WRITE_RESULT_DENIED;
  if (w->reply) w->reply(w, &reply);
}

static GhosttyString on_xtversion(GhosttyTerminal t, void *ud) {
  (void)t; (void)ud;
  return (GhosttyString){ (const uint8_t *)"berth 0.1", 9 };
}

static bool on_color_scheme(GhosttyTerminal t, void *ud, GhosttyColorScheme *out) {
  (void)t;
  *out = term_color_scheme(&owner_of(ud)->session->set);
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

/* ------------------------------------------------------------------ panes */
static int slot_of(const Session *s, uint32_t id) {
  for (int i = 0; i < MAX_PANES; i++)
    if (s->pane[i] && (uint32_t)s->pane[i]->id == id) return i;
  return -1;
}

static Pane *pane_of(const Session *s, uint32_t id) {
  int slot = slot_of(s, id);
  return slot >= 0 ? s->pane[slot] : NULL;
}

static void free_pane(Pane *p) {
  if (p->term) ghostty_terminal_free(p->term);
  free(p);
}

static void remove_pane(Session *s, int slot) {
  ASSERT(slot >= 0 && slot < MAX_PANES && s->pane[slot]);
  Pane *p = s->pane[slot];
  s->pane[slot] = NULL;
  s->io.end(s->io.ctx, p->id);
  uint32_t id = (uint32_t)p->id;
  free_pane(p);
  if (s->freeing) return;
  wait_fire(s, id, CTLWAIT_GONE, 0);
  event(s, CTLEV_REMOVED, id, 0);
}

/* The status as one number: how many records, and which state wins. */
static uint32_t status_key(const Pane *p) {
  const StatusRecord *top = status_top(&p->meta.status);
  return (uint32_t)p->meta.status.count << 8 | (top ? (uint32_t)top->state : 0);
}

/* Something may have changed the status: tell a control if it did, or if a report arrived (it may
 * have changed a message only). */
static void status_changed(Pane *p, bool report) {
  uint32_t key = status_key(p);
  if (!report && key == p->status_key) return;
  p->status_key = key;
  event(p->session, CTLEV_STATUS, (uint32_t)p->id, 0);
}

/* from inside vt_write: what a program said that a control may be watching */
static void on_changed(void *owner, TermChange what, StatusState reported) {
  (void)reported;
  Pane *p = owner;
  if (what == TERM_TITLE) event(p->session, CTLEV_TITLE, (uint32_t)p->id, 0);
  else if (what == TERM_STATUS) status_changed(p, true);
  else if (what == TERM_PROMPT) status_changed(p, false); /* a new prompt ends what was working */
}

/* The 7577 report, from inside vt_write. The bytes are the program's, so
 * nothing happens until the signature and the clock check pass; those
 * failures change nothing at all. The watch hands the owner, not the pane. */
static void on_resume_watch(void *owner, const uint8_t *content, size_t len, bool bel, bool truncated) {
  (void)bel;
  if (truncated) return; /* the protocol's reports fit; a longer one is not a report */
  Pane *p = owner;
  Session *s = p->session;
  /* the number is part of the content: "7577;..." */
  if (len < 6 || memcmp(content, "7577;", 5)) return;
  ResumeReport r;
  char why[128];
  if (resume_parse((const char *)content + 5, len - 5, p->token[0] ? p->token : NULL, &r, why,
                   sizeof why) != RESUME_ACCEPTED)
    return;
  /* the clock: the protocol's window around the wall clock, and never
   * earlier than the last report accepted for the same pid */
  uint64_t t = s->wall_ms / 1000;
  if (r.time + RESUME_TIME_WINDOW < t || r.time > t + RESUME_TIME_WINDOW) return;
  if (p->record_live && p->record.pid == r.pid && r.time < p->record.time) return;
  if (r.clear) {
    p->record_live = false;
    return;
  }
  p->record = (ResumeRecord){ 0 };
  p->record.pid = r.pid;
  p->record.time = r.time;
  p->record.argc = r.argc < RESUME_MAX_ARGV ? r.argc : RESUME_MAX_ARGV;
  for (int i = 0; i < p->record.argc; i++)
    strcpy(p->record.argv[i], r.argv[i]);
  p->record.has_cwd = r.has_cwd;
  if (r.has_cwd) strcpy(p->record.cwd, r.cwd);
  p->record_live = true;
}

static bool set_callbacks(Pane *p) {
  static const struct { GhosttyTerminalOption opt; const void *fn; } callbacks[] = {
    { GHOSTTY_TERMINAL_OPT_WRITE_PTY, (const void *)on_write_pty },
    { GHOSTTY_TERMINAL_OPT_CLIPBOARD_WRITE, (const void *)on_clipboard },
    { GHOSTTY_TERMINAL_OPT_XTVERSION, (const void *)on_xtversion },
    { GHOSTTY_TERMINAL_OPT_COLOR_SCHEME, (const void *)on_color_scheme },
    { GHOSTTY_TERMINAL_OPT_SIZE, (const void *)on_size },
  };
  p->watch = (TermWatch){ .meta = &p->meta, .changed = on_changed, .owner = p, .unknown = on_resume_watch };
  bool ok = term_watch(p->term, &p->watch);
  for (size_t i = 0; ok && i < sizeof callbacks / sizeof callbacks[0]; i++)
    ok = ghostty_terminal_set(p->term, callbacks[i].opt, callbacks[i].fn) == GHOSTTY_SUCCESS;
  size_t keep = TERM_CONTINUATION_MAX;
  return ok && ghostty_terminal_set(p->term, GHOSTTY_TERMINAL_OPT_CONTINUATION_MAX_BYTES, &keep) == GHOSTTY_SUCCESS;
}

/* The caller has checked that no pane has this id. An id below next_id was used
 * before, by a pane that has since gone, and may still have events in flight to
 * the window; it is refused so those can never reach a new pane (session.h). */
static bool new_pane(Session *s, const WireMsg *m) {
  int slot = -1;
  for (int i = 0; i < MAX_PANES; i++)
    if (!s->pane[i]) { slot = i; break; }
  if (slot < 0 || !m->id || m->id > PANE_ID_MAX || m->id < (uint32_t)s->next_id) return false;
  /* wire_parse has checked both lengths */
  char folder[WIRE_MAX_FOLDER + 1] = { 0 };
  if (m->folder_len) memcpy(folder, m->data, m->folder_len);
  size_t command = m->len - m->folder_len;
  wchar_t cmd[WIRE_MAX_CMDLINE + 1] = { 0 };
  memcpy(cmd, m->data + m->folder_len, command);
  if (wcslen(cmd) != command / 2) return false;

  /* the token: fresh for every pane, from the host's own generator */
  char token[RESUME_TOKEN_MAX + 1];
  s->io.token(s->io.ctx, token, sizeof token);

  Pane *p = calloc(1, sizeof *p);
  if (!p) return false;
  p->id = (int)m->id;
  p->session = s;
  p->meta.progress = -1;
  term_program_title(cmd, p->meta.title, PANE_TITLE_MAX);
  p->cols = m->cols < TERM_MIN_COLS ? TERM_MIN_COLS : m->cols;
  p->rows = m->rows;
  if (ghostty_terminal_new(NULL, &p->term, (uint16_t)p->cols, (uint16_t)p->rows) != GHOSTTY_SUCCESS) {
    free(p);
    return false;
  }
  if (!set_callbacks(p)) { free_pane(p); return false; }
  term_apply_scrollback(p->term, &s->set);
  ghostty_terminal_resize(p->term, (uint16_t)p->cols, (uint16_t)p->rows, m->cell_w, m->cell_h);
  term_apply_settings(p->term, &s->set, true);
  wcscpy(p->cmdline, cmd); /* kept, for a restart */
  strcpy(p->folder, folder);
  strcpy(p->token, token);

  SessionSpawn what = { .pane = p->id, .cmdline = cmd, .folder = folder, .cols = p->cols,
                        .rows = p->rows, .bundled = s->set.conpty == CONPTY_BUNDLED, .token = token };
  if (!s->io.spawn(s->io.ctx, &what)) { free_pane(p); return false; }
  s->pane[slot] = p;
  if (p->id >= s->next_id) s->next_id = p->id + 1;
  event(s, CTLEV_ADDED, (uint32_t)p->id, 0);
  return true;
}

/* Programs that ended well while nobody was looking go away, as they would have
 * with the window open. */
static void reap(Session *s) {
  if (s->view || s->set.on_exit != EXIT_CLOSE) return;
  for (int i = 0; i < MAX_PANES; i++)
    if (s->pane[i] && s->pane[i]->exited && s->pane[i]->exit_code == 0) remove_pane(s, i);
}

/* ------------------------------------------------------------------ settings */
static void apply_config(Session *s, const uint8_t *text, size_t len) {
  Settings old = s->set, new;
  settings_defaults(&new);
  if (len) settings_parse(&new, (const char *)text, len);
  s->set = new;
  bool colors = old.theme != new.theme;
  bool cursor = old.cursor_style != new.cursor_style || old.cursor_blink != new.cursor_blink;
  if (!colors && !cursor) return;
  for (int i = 0; i < MAX_PANES; i++)
    if (s->pane[i]) term_apply_settings(s->pane[i]->term, &s->set, cursor);
}

/* ------------------------------------------------------------------ attach and detach */
static void welcome(Session *s, int conn, uint32_t status) {
  WireMsg m = { .type = MSG_WELCOME, .protocol = WIRE_PROTOCOL, .value = status,
                .next_id = (uint32_t)s->next_id };
  s->io.send(s->io.ctx, conn, &m, NULL, 0);
}

static void send_pane(Session *s, const Pane *p) {
  uint8_t *snapshot = NULL;
  size_t len = 0;
  WireMsg m = { .type = MSG_PANE, .id = (uint32_t)p->id, .cols = (uint16_t)p->cols,
                .rows = (uint16_t)p->rows, .cell_w = 1, .cell_h = 1,
                .exited = p->exited, .value = p->exit_code };
  view_send(s, &m, s->encoded, wire_state_put(&p->meta, s->encoded));
  /* Fails only inside an unfinished sequence longer than we track; the window
   * then starts from a blank screen and the program's next output. */
  if (ghostty_snapshot_encode_alloc(p->term, NULL, &snapshot, &len) == GHOSTTY_SUCCESS) {
    WireMsg snap = { .type = MSG_SNAPSHOT, .id = (uint32_t)p->id };
    view_send(s, &snap, snapshot, len);
    ghostty_free(NULL, snapshot, len);
  }
}

/* One pane at a time, so that no more than one scrollback is ever waiting to be
 * written; the rest of the session carries on in between. */
static void attach_next(Session *s) {
  ASSERT(s->view && s->attaching);
  const Pane *next = NULL;
  for (int i = 0; i < MAX_PANES; i++) {
    const Pane *p = s->pane[i];
    if (p && p->id > s->sent_up_to && (!next || p->id < next->id)) next = p;
  }
  if (next) {
    send_pane(s, next);
    s->sent_up_to = next->id;
    s->io.when_sent(s->io.ctx, s->view);
    return;
  }
  s->attaching = false;
  if (s->layout_len) {
    WireMsg m = { .type = MSG_LAYOUT };
    view_send(s, &m, s->layout, s->layout_len);
  }
  WireMsg end = { .type = MSG_END };
  view_send(s, &end, NULL, 0);
}

static void attach(Session *s, int conn) {
  s->view = conn;
  s->had_view = true;
  s->attaching = true;
  s->sent_up_to = 0;
  welcome(s, conn, WELCOME_OK);
  attach_next(s);
}

static void refuse(Session *s, int conn, uint32_t why) {
  if (conn == s->waiting) s->waiting = 0; /* a second hello from the next window */
  welcome(s, conn, why);
  s->io.hangup(s->io.ctx, conn);
}

static bool alive(const Session *s, int conn) { return s->io.alive(s->io.ctx, conn); }

static void control_attach(Session *s, int conn, const WireMsg *m);

static void hello(Session *s, int conn, const WireMsg *m) {
  /* stopping must work across versions, so it is checked first */
  if (m->value == HELLO_SHUTDOWN) {
    s->quit = true;
    return; /* the connection stays open until the host is gone */
  }
  if (m->value == HELLO_CONTROL) {
    control_attach(s, conn, m);
    return;
  }
  /* a purpose this host does not know is not an attach */
  if (m->value != HELLO_ATTACH) {
    if (conn == s->waiting) s->waiting = 0;
    s->io.hangup(s->io.ctx, conn);
  } else if (m->protocol != WIRE_PROTOCOL) refuse(s, conn, WELCOME_WRONG_VERSION);
  else if (!s->view) attach(s, conn);
  /* The window we have is gone and we have not heard yet: its last messages are
   * still on their way. Answer when they are in, in detach(). */
  else if (!alive(s, s->view) && (!s->waiting || !alive(s, s->waiting))) s->waiting = conn;
  else refuse(s, conn, WELCOME_TAKEN);
}

static void detach(Session *s) {
  s->view = 0;
  s->attaching = false;
  reap(s);
  if (!s->waiting) return;
  int next = s->waiting;
  s->waiting = 0;
  attach(s, next);
}

/* ------------------------------------------------------------------ requests */
/* The window's copy changes size only when told to here, so that it does so
 * between the same two bytes of output as this terminal. */
static void resize(Session *s, Pane *p, const WireMsg *m) {
  int cols = m->cols < TERM_MIN_COLS ? TERM_MIN_COLS : m->cols;
  if (ghostty_terminal_resize(p->term, (uint16_t)cols, m->rows, m->cell_w, m->cell_h) == GHOSTTY_SUCCESS) {
    if (cols != p->cols || m->rows != p->rows) s->io.resize(s->io.ctx, p->id, cols, m->rows);
    p->cols = cols;
    p->rows = m->rows;
  }
  /* always answered, with the size there is now: the window asks for one at a
   * time and waits (mirror.h) */
  if (streams(s, p)) {
    WireMsg done = { .type = MSG_RESIZED, .id = (uint32_t)p->id, .cols = (uint16_t)p->cols,
                     .rows = (uint16_t)p->rows, .cell_w = m->cell_w, .cell_h = m->cell_h };
    view_send(s, &done, NULL, 0);
  }
}

static void request(Session *s, const WireMsg *m) {
  int slot = slot_of(s, m->id);
  Pane *p = slot >= 0 ? s->pane[slot] : NULL;
  switch (m->type) {
    case MSG_CONFIG: apply_config(s, m->data, m->len); break;
    case MSG_NEW:
      /* a repeated id is a confused window: "failed" would close the live pane */
      if (!p && !new_pane(s, m)) {
        WireMsg f = { .type = MSG_FAILED, .id = m->id };
        view_send(s, &f, NULL, 0);
      }
      break;
    case MSG_INPUT:
      if (p && m->len) s->io.input(s->io.ctx, p->id, m->data, m->len);
      break;
    case MSG_RESIZE:
      if (p) resize(s, p, m);
      break;
    case MSG_KILL:
      if (p) remove_pane(s, slot);
      break;
    case MSG_LAYOUT:
      if (m->len <= sizeof s->layout) {
        if (m->len) memcpy(s->layout, m->data, m->len);
        s->layout_len = m->len;
      }
      break;
    case MSG_BUSY: {
      uint32_t busy = 0;
      for (int i = 0; i < MAX_PANES; i++)
        if (s->pane[i] && s->io.busy(s->io.ctx, s->pane[i]->id)) busy++;
      WireMsg r = { .type = MSG_BUSY_REPLY, .value = busy };
      view_send(s, &r, NULL, 0);
      break;
    }
    case MSG_SHUTDOWN: s->quit = true; break;
    default: break;
  }
}

static Ctl *ctl_of(const Session *s, int conn);
static void ctl_end(Session *s, Ctl *c, bool drop);
static void control_request(Session *s, Ctl *c, const WireMsg *m);

/* ------------------------------------------------------------------ events */
void session_frame(Session *s, int conn, uint8_t type, const uint8_t *payload, size_t len) {
  ASSERT(conn > 0);
  WireMsg m;
  bool parsed = wire_parse(type, payload, len, &m);
  Ctl *c = ctl_of(s, conn);
  /* not our protocol, or talking before saying hello, or a message that is not for
   * this kind of connection: drop it */
  bool fits = conn == s->view ? !wire_is_control(type) : c ? wire_is_control(type) : m.type == MSG_HELLO;
  if (!parsed || !fits) {
    if (conn == s->waiting) s->waiting = 0;
    if (conn == s->view) detach(s);
    if (c) ctl_end(s, c, false);
    else s->io.hangup(s->io.ctx, conn);
    return;
  }
  if (conn == s->view) request(s, &m);
  else if (c && c->over) return; /* sent before it heard it was hung up: not a second hello either */
  else if (c) control_request(s, c, &m);
  else hello(s, conn, &m);
}

static void capture_next(Session *s, Ctl *c);

void session_sent(Session *s, int conn) {
  if (conn == s->view && s->attaching) attach_next(s);
  Ctl *c = ctl_of(s, conn);
  if (c) capture_next(s, c);
}

void session_closed(Session *s, int conn) {
  if (conn == s->waiting) s->waiting = 0;
  if (conn == s->view) detach(s);
  Ctl *c = ctl_of(s, conn);
  if (c) {
    free(c->cap);
    *c = (Ctl){ 0 };
  }
}

void session_output(Session *s, int pane, const uint8_t *data, size_t len) {
  Pane *p = pane_of(s, (uint32_t)pane);
  if (!p || !len) return;
  ghostty_terminal_vt_write(p->term, data, len);
  if (streams(s, p)) {
    WireMsg m = { .type = MSG_DATA, .id = (uint32_t)p->id };
    view_send(s, &m, data, len);
  }
}

void session_exited(Session *s, int pane, uint32_t code) {
  Pane *p = pane_of(s, (uint32_t)pane);
  if (!p) return;
  p->exited = true;
  p->exit_code = code;
  pane_meta_end(&p->meta);
  status_changed(p, false);
  if (streams(s, p)) {
    WireMsg m = { .type = MSG_EXITED, .id = (uint32_t)p->id, .value = code };
    view_send(s, &m, NULL, 0);
  }
  event(s, CTLEV_EXITED, (uint32_t)p->id, code);
  wait_fire(s, (uint32_t)p->id, CTLWAIT_EXITED, code);
  reap(s);
}

/* ------------------------------------------------------------------ lifetime */
Session *session_new(const SessionIo *io) {
  Session *s = calloc(1, sizeof *s);
  if (!s) return NULL;
  s->io = *io;
  s->next_id = 1;
  s->control_on = true;
  settings_defaults(&s->set);
  return s;
}

void session_free(Session *s) {
  if (!s) return;
  s->freeing = true;
  for (int i = 0; i < MAX_PANES; i++)
    if (s->pane[i]) remove_pane(s, i);
  for (int i = 0; i < CTL_CONNS; i++) {
    uint8_t *cap = s->ctl[i].cap;
    s->ctl[i].cap = NULL;
    free(cap);
  }
  free(s);
}

int session_view(const Session *s) { return s->view; }
bool session_quit(const Session *s) { return s->quit; }
bool session_had_view(const Session *s) { return s->had_view; }

bool session_empty(const Session *s) {
  for (int i = 0; i < MAX_PANES; i++)
    if (s->pane[i]) return false;
  return !s->view;
}

GhosttyTerminal session_terminal(const Session *s, int pane) {
  const Pane *p = pane_of(s, (uint32_t)pane);
  return p ? p->term : NULL;
}

int session_panes(const Session *s, int *ids, int cap) {
  int n = 0;
  for (int i = 0; i < MAX_PANES && n < cap; i++)
    if (s->pane[i]) ids[n++] = s->pane[i]->id;
  return n;
}

/* ------------------------------------------------------------------ 7577 records */
bool session_resume_saved(const Session *s, int pane) {
  const Pane *p = pane_of(s, (uint32_t)pane);
  return p && p->record_live;
}

int session_resume_argc(const Session *s, int pane) {
  const Pane *p = pane_of(s, (uint32_t)pane);
  return p && p->record_live ? p->record.argc : 0;
}

const char *session_resume_argv(const Session *s, int pane, int i) {
  const Pane *p = pane_of(s, (uint32_t)pane);
  if (!p || !p->record_live || i < 0 || i >= p->record.argc) return "";
  return p->record.argv[i];
}

const char *session_resume_cwd(const Session *s, int pane) {
  const Pane *p = pane_of(s, (uint32_t)pane);
  return p && p->record_live && p->record.has_cwd ? p->record.cwd : "";
}

/* ------------------------------------------------------------------ control */
void session_allow_control(Session *s, bool on) { s->control_on = on; }

static Ctl *ctl_of(const Session *s, int conn) {
  for (int i = 0; i < CTL_CONNS; i++)
    if (conn && s->ctl[i].conn == conn) return (Ctl *)&s->ctl[i];
  return NULL;
}

/* Hanging up on a control, or dropping one that is far behind, ends its powers at once, not
 * when the close is heard. It keeps its place until then, so that what it sent in the meantime,
 * a hello included, finds it and is ignored rather than taken for a new connection. */
static void ctl_end(Session *s, Ctl *c, bool drop) {
  if (c->over) return;
  if (drop) s->io.drop(s->io.ctx, c->conn);
  else s->io.hangup(s->io.ctx, c->conn);
  free(c->cap);
  *c = (Ctl){ .conn = c->conn, .over = true, .closing = !drop, .since = s->now };
}

/* A control that is far behind is dropped rather than fed: nothing queues without end. */
static void ctl_send(Session *s, Ctl *c, const WireMsg *m, const void *data, size_t len) {
  if (c->over) return;
  if (s->io.pending(s->io.ctx, c->conn) > CTL_QUEUE_HARD) {
    ctl_end(s, c, true);
    return;
  }
  s->io.send(s->io.ctx, c->conn, m, data, len);
}

static void result(Session *s, Ctl *c, uint32_t tag, uint8_t status) {
  WireMsg m = { .type = MSG_CTL_RESULT, .tag = tag, .kind = status };
  ctl_send(s, c, &m, NULL, 0);
}

/* Something about the set of panes changed. A control that cannot keep up is
 * dropped rather than allowed to grow without end. */
static void event(Session *s, uint8_t kind, uint32_t id, uint32_t value) {
  if (s->freeing) return;
  s->revision++;
  for (int i = 0; i < CTL_CONNS; i++) {
    Ctl *c = &s->ctl[i];
    if (!c->conn || !(c->watch & (1u << kind))) continue;
    WireMsg m = { .type = MSG_CTL_EVENT, .revision = s->revision, .kind = kind, .id = id, .value = value };
    ctl_send(s, c, &m, NULL, 0);
  }
}

static void wait_answer(Session *s, Ctl *c, Wait *w, uint8_t outcome, uint32_t code) {
  WireMsg m = { .type = MSG_CTL_WAITED, .tag = w->tag, .id = w->pane, .kind = outcome,
                .value = outcome == CTLWAIT_EXITED ? code : 0 };
  *w = (Wait){ 0 };
  ctl_send(s, c, &m, NULL, 0);
}

static void wait_fire(Session *s, uint32_t pane, uint8_t outcome, uint32_t code) {
  for (int i = 0; i < CTL_CONNS; i++) {
    Ctl *c = &s->ctl[i];
    if (!c->conn) continue;
    for (int k = 0; k < CTL_WAITS_PER_CONN; k++)
      if (c->wait[k].used && c->wait[k].pane == pane) wait_answer(s, c, &c->wait[k], outcome, code);
  }
}

static void control_attach(Session *s, int conn, const WireMsg *m) {
  /* a connection that has asked to be the window is not also a control */
  if (conn == s->waiting) {
    s->waiting = 0;
    s->io.hangup(s->io.ctx, conn);
    return;
  }
  WireMsg w = { .type = MSG_WELCOME, .protocol = WIRE_CTL_PROTOCOL_MAX, .next_id = WIRE_CTL_PROTOCOL_MIN };
  Ctl *free_slot = NULL;
  for (int i = 0; i < CTL_CONNS && !free_slot; i++)
    if (!s->ctl[i].conn) free_slot = &s->ctl[i];
  if (m->protocol < WIRE_CTL_PROTOCOL_MIN || m->protocol > WIRE_CTL_PROTOCOL_MAX) w.value = WELCOME_WRONG_VERSION;
  else if (!s->control_on) w.value = WELCOME_REFUSED;
  else if (!free_slot) w.value = WELCOME_FULL;
  else w.value = WELCOME_OK;
  s->io.send(s->io.ctx, conn, &w, NULL, 0);
  if (w.value != WELCOME_OK) {
    s->io.hangup(s->io.ctx, conn);
    return;
  }
  *free_slot = (Ctl){ .conn = conn };
}

static int by_id(const void *a, const void *b) {
  uint32_t x = ((const CtlPane *)a)->id, y = ((const CtlPane *)b)->id;
  return x < y ? -1 : x > y;
}

static void list_panes(Session *s, Ctl *c, uint32_t tag) {
  static CtlPane panes[MAX_PANES];
  static uint8_t put[WIRE_MAX_CTL_LIST];
  size_t n = 0;
  for (int i = 0; i < MAX_PANES; i++) {
    const Pane *p = s->pane[i];
    if (!p) continue;
    CtlPane *o = &panes[n++];
    *o = (CtlPane){ .id = (uint32_t)p->id, .cols = (uint16_t)p->cols, .rows = (uint16_t)p->rows,
                    .exited = p->exited, .exit_code = p->exited ? p->exit_code : 0,
                    .busy = !p->exited && s->io.busy(s->io.ctx, p->id) };
    const StatusRecord *top = status_top(&p->meta.status);
    o->status = top ? (uint8_t)top->state : 0;
    text_utf8((const uint16_t *)p->meta.title, o->title, sizeof o->title);
  }
  qsort(panes, n, sizeof panes[0], by_id);
  size_t len = wire_ctl_panes_put(panes, n, put);
  ASSERT(len > 0);
  WireMsg m = { .type = MSG_CTL_LISTED, .tag = tag, .revision = s->revision };
  ctl_send(s, c, &m, put, len);
}

/* One chunk at a time: the next goes when the last has left. */
static void capture_next(Session *s, Ctl *c) {
  if (!c->capturing) return;
  size_t left = c->cap_len - c->cap_at;
  if (left) {
    size_t n = left < WIRE_CTL_CHUNK ? left : WIRE_CTL_CHUNK;
    WireMsg m = { .type = MSG_CTL_DATA, .tag = c->cap_tag };
    ctl_send(s, c, &m, c->cap + c->cap_at, n);
    if (c->over) return; /* dropped for being behind, and the capture with it */
    c->cap_at += n;
    c->cap_since = s->now;
    s->io.when_sent(s->io.ctx, c->conn);
    return;
  }
  WireMsg end = { .type = MSG_CTL_DATA_END, .tag = c->cap_tag, .arg = (uint32_t)c->cap_len };
  ctl_send(s, c, &end, NULL, 0);
  free(c->cap);
  c->cap = NULL;
  c->capturing = false;
}

static void capture(Session *s, Ctl *c, const Pane *p, const WireMsg *m) {
  if (c->capturing) {
    result(s, c, m->tag, CTL_BUSY);
    return;
  }
  if (m->kind != CTLCAP_TEXT) {
    result(s, c, m->tag, CTL_UNSUPPORTED);
    return;
  }
  size_t len = 0;
  bool big = false;
  uint8_t *text = term_capture(p->term, (m->flags & CTLCAPF_SCROLLBACK) != 0, (m->flags & CTLCAPF_TRIM) != 0, m->arg,
                               CTL_CAPTURE_MAX, CTL_CAPTURE_ROWS, &len, &big);
  if (big) {
    result(s, c, m->tag, CTL_TOO_BIG);
    return;
  }
  c->cap = text;
  c->cap_len = len;
  c->cap_at = 0;
  c->cap_tag = m->tag;
  c->capturing = true;
  capture_next(s, c);
}

static void wait_for(Session *s, Ctl *c, const Pane *p, const WireMsg *m) {
  if (p->exited) {
    Wait w = { .tag = m->tag, .pane = (uint32_t)p->id };
    wait_answer(s, c, &w, CTLWAIT_EXITED, p->exit_code);
    return;
  }
  for (int i = 0; i < CTL_WAITS_PER_CONN; i++) {
    if (c->wait[i].used) continue;
    c->wait[i] = (Wait){ .used = true, .tag = m->tag, .pane = (uint32_t)p->id,
                         .deadline = m->arg ? s->now + m->arg : 0 };
    if (m->arg && !c->wait[i].deadline) c->wait[i].deadline = 1; /* a clock at 0 and a wait for 0 ms */
    return;
  }
  result(s, c, m->tag, CTL_LIMIT);
}

static void paste(Session *s, Ctl *c, const Pane *p, const WireMsg *m) {
  GhosttyTerminalModeConfig mode = { .mode = GHOSTTY_MODE_BRACKETED_PASTE };
  ghostty_terminal_get(p->term, GHOSTTY_TERMINAL_DATA_MODE, &mode);
  /* the encoder changes its input, and the message is not ours to change */
  uint8_t *copy = malloc(m->len);
  if (!copy) {
    result(s, c, m->tag, CTL_LIMIT);
    return;
  }
  memcpy(copy, m->data, m->len);
  size_t need = 0;
  GhosttyResult r = ghostty_paste_encode((char *)copy, m->len, mode.value, NULL, 0, &need);
  uint8_t *out = r == GHOSTTY_OUT_OF_SPACE || r == GHOSTTY_SUCCESS ? malloc(need ? need : 1) : NULL;
  size_t written = 0;
  if (out && ghostty_paste_encode((char *)copy, m->len, mode.value, out, need, &written) == GHOSTTY_SUCCESS) {
    if (written) s->io.input(s->io.ctx, p->id, out, written);
    result(s, c, m->tag, CTL_OK);
  } else {
    result(s, c, m->tag, CTL_LIMIT);
  }
  free(out);
  free(copy);
}

static void control_request(Session *s, Ctl *c, const WireMsg *m) {
  switch (m->type) {
    case MSG_CTL_LIST: list_panes(s, c, m->tag); return;
    case MSG_CTL_WATCH: c->watch = m->arg; result(s, c, m->tag, CTL_OK); return;
    case MSG_CTL_UNWATCH: c->watch = 0; result(s, c, m->tag, CTL_OK); return;
    default: break;
  }
  switch (m->type) {
    case MSG_CTL_LISTED: case MSG_CTL_DATA: case MSG_CTL_DATA_END: case MSG_CTL_WAITED: case MSG_CTL_EVENT:
    case MSG_CTL_RESULT:
      ctl_end(s, c, false); /* those are what a host says, not what it is told */
      return;
    default: break;
  }
  Pane *p = pane_of(s, m->id);
  if (!p) {
    result(s, c, m->tag, CTL_NO_PANE);
    return;
  }
  switch (m->type) {
    case MSG_CTL_CAPTURE: capture(s, c, p, m); break;
    case MSG_CTL_WAIT: wait_for(s, c, p, m); break;
    case MSG_CTL_SEND:
      /* a program that is gone cannot be typed into */
      if (p->exited) result(s, c, m->tag, CTL_NO_PANE);
      else {
        s->io.input(s->io.ctx, p->id, m->data, m->len);
        result(s, c, m->tag, CTL_OK);
      }
      break;
    case MSG_CTL_PASTE:
      if (p->exited) result(s, c, m->tag, CTL_NO_PANE);
      else paste(s, c, p, m);
      break;
    case MSG_CTL_KEY: result(s, c, m->tag, CTL_UNSUPPORTED); break; /* needs the key encoder: later */
    case MSG_CTL_KILL:
      /* the program ends, and its exit is reported like any other: the window
       * still has the pane and learns of it as it would of a crash */
      if (!p->exited) s->io.terminate(s->io.ctx, p->id);
      result(s, c, m->tag, CTL_OK);
      break;
    default: ASSERT(!"a control message nobody handles"); break;
  }
}

void session_wall(Session *s, uint64_t wall_ms) { s->wall_ms = wall_ms; }

void session_tick(Session *s, uint64_t now) {
  s->now = now;
  for (int i = 0; i < CTL_CONNS; i++) {
    Ctl *c = &s->ctl[i];
    if (!c->conn) continue;
    if (c->over) {
      /* hung up, and what was queued for it is not leaving: the close is not waited for, or a
       * reader that stopped would keep its place for ever */
      if (c->closing && now - c->since > CTL_STUCK_MS && s->io.pending(s->io.ctx, c->conn)) {
        c->closing = false;
        s->io.drop(s->io.ctx, c->conn);
      }
      continue;
    }
    for (int k = 0; k < CTL_WAITS_PER_CONN; k++)
      if (c->wait[k].used && c->wait[k].deadline && now >= c->wait[k].deadline)
        wait_answer(s, c, &c->wait[k], CTLWAIT_TIMEOUT, 0);
    if (c->over) continue; /* an answer found it far behind */
    /* a chunk that has not left in all this time: the reader is gone, and the capture is held in memory */
    if (c->capturing && now - c->cap_since > CTL_STUCK_MS) {
      ctl_end(s, c, true);
      continue;
    }
    size_t n = s->io.pending(s->io.ctx, c->conn);
    if (n > CTL_QUEUE_HARD) {
      ctl_end(s, c, true);
    } else if (n <= CTL_QUEUE_MAX) {
      c->backed_up = false;
    } else if (!c->backed_up || n < c->least) {
      c->backed_up = true; /* no progress is judged from here */
      c->least = n;
      c->since = now;
    } else if (now - c->since > CTL_STUCK_MS) {
      ctl_end(s, c, true);
    }
  }
}
