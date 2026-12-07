#include "session.h"
#include "check.h"
#include "settings.h"
#include "status.h"
#include "term.h"
#include "workspace.h"
#include <stdlib.h>
#include <string.h>

#define PANES 64
#define PANE_ID_MAX 999999999u

typedef struct {
  int id;
  Session *session; /* for the terminal's callbacks */
  GhosttyTerminal term;
  wchar_t title[256];
  StatusSet status;
  int progress;
  bool exited;
  uint32_t exit_code;
  int cols, rows;
} Pane;

struct Session {
  SessionIo io;
  Pane *pane[PANES]; /* non-NULL: complete, and its program was started */
  int next_id;
  Settings set;
  char layout[WORKSPACE_MAX_TEXT];
  size_t layout_len;

  int view;          /* the window's connection, 0 if there is none */
  bool attaching;    /* it is still being sent the panes */
  int sent_up_to;    /* while attaching: the highest pane id sent */
  int waiting;       /* the next window, until the closed one's end arrives */

  bool quit, had_view;
  PaneState state;                    /* room to build a message in */
  uint8_t encoded[WIRE_MAX_STATE];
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

/* ------------------------------------------------------------------ terminal callbacks */
static void on_write_pty(GhosttyTerminal t, void *ud, const uint8_t *data, size_t len) {
  (void)t;
  Pane *p = ud;
  p->session->io.input(p->session->io.ctx, p->id, data, len);
}

static void on_title(GhosttyTerminal t, void *ud) { term_title(t, ((Pane *)ud)->title, 256); }

static void on_status(GhosttyTerminal t, void *ud, const GhosttyTerminalProgramStatus *r) {
  (void)t;
  StatusReport rep;
  if (term_status_report(r, &rep)) status_apply(&((Pane *)ud)->status, &rep);
}

static void on_progress(GhosttyTerminal t, void *ud, const GhosttyTerminalProgressReport *r) {
  (void)t;
  ((Pane *)ud)->progress = term_progress(r);
}

static void on_prompt(GhosttyTerminal t, void *ud, const GhosttyTerminalSemanticPrompt *ev) {
  (void)t;
  Pane *p = ud;
  if (ev->kind != GHOSTTY_SEMANTIC_PROMPT_PROMPT_START) return;
  status_end_of_program(&p->status);
  p->progress = -1;
}

static void on_notify(GhosttyTerminal t, void *ud, const GhosttyTerminalDesktopNotification *n) {
  (void)t; (void)n;
  ((Pane *)ud)->status.unseen = true;
}

/* Only the reply is ours; the window does the writing from the same output.
 * With no window there is no clipboard to write to. */
static void on_clipboard(GhosttyTerminal t, void *ud, const GhosttyClipboardWrite *w) {
  (void)t;
  const Session *s = ((Pane *)ud)->session;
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
  *out = term_color_scheme(&((Pane *)ud)->session->set);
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
  for (int i = 0; i < PANES; i++)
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
  ASSERT(slot >= 0 && slot < PANES && s->pane[slot]);
  Pane *p = s->pane[slot];
  s->pane[slot] = NULL;
  s->io.end(s->io.ctx, p->id);
  free_pane(p);
}

static bool set_callbacks(Pane *p) {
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
  return ok && ghostty_terminal_set(p->term, GHOSTTY_TERMINAL_OPT_CONTINUATION_MAX_BYTES, &keep) == GHOSTTY_SUCCESS;
}

/* The caller has checked that no pane has this id. */
static bool new_pane(Session *s, const WireMsg *m) {
  int slot = -1;
  for (int i = 0; i < PANES; i++)
    if (!s->pane[i]) { slot = i; break; }
  if (slot < 0 || !m->id || m->id > PANE_ID_MAX) return false;
  /* wire_parse has checked both lengths */
  char folder[WIRE_MAX_FOLDER + 1] = { 0 };
  if (m->folder_len) memcpy(folder, m->data, m->folder_len);
  size_t command = m->len - m->folder_len;
  wchar_t cmd[WIRE_MAX_CMDLINE + 1] = { 0 };
  memcpy(cmd, m->data + m->folder_len, command);
  if (wcslen(cmd) != command / 2) return false;

  Pane *p = calloc(1, sizeof *p);
  if (!p) return false;
  p->id = (int)m->id;
  p->session = s;
  p->progress = -1;
  term_program_title(cmd, p->title, 256);
  p->cols = m->cols < 2 ? 2 : m->cols;
  p->rows = m->rows;
  if (ghostty_terminal_new(NULL, &p->term, (uint16_t)p->cols, (uint16_t)p->rows) != GHOSTTY_SUCCESS) {
    free(p);
    return false;
  }
  if (!set_callbacks(p)) { free_pane(p); return false; }
  term_apply_scrollback(p->term, &s->set);
  ghostty_terminal_resize(p->term, (uint16_t)p->cols, (uint16_t)p->rows, m->cell_w, m->cell_h);
  term_apply_settings(p->term, &s->set, true);

  SessionSpawn what = { .pane = p->id, .cmdline = cmd, .folder = folder, .cols = p->cols,
                        .rows = p->rows, .bundled = s->set.conpty == CONPTY_BUNDLED };
  if (!s->io.spawn(s->io.ctx, &what)) { free_pane(p); return false; }
  s->pane[slot] = p;
  if (p->id >= s->next_id) s->next_id = p->id + 1;
  return true;
}

/* Programs that ended well while nobody was looking go away, as they would have
 * with the window open. */
static void reap(Session *s) {
  if (s->view || s->set.on_exit != EXIT_CLOSE) return;
  for (int i = 0; i < PANES; i++)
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
  for (int i = 0; i < PANES; i++)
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
  memset(&s->state, 0, sizeof s->state);
  memcpy(s->state.title, p->title, sizeof s->state.title);
  s->state.progress = p->progress;
  s->state.status = p->status;
  WireMsg m = { .type = MSG_PANE, .id = (uint32_t)p->id, .cols = (uint16_t)p->cols,
                .rows = (uint16_t)p->rows, .cell_w = 1, .cell_h = 1,
                .exited = p->exited, .value = p->exit_code };
  view_send(s, &m, s->encoded, wire_state_put(&s->state, s->encoded));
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
  for (int i = 0; i < PANES; i++) {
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
  welcome(s, conn, why);
  s->io.hangup(s->io.ctx, conn);
}

static bool alive(const Session *s, int conn) { return s->io.alive(s->io.ctx, conn); }

static void hello(Session *s, int conn, const WireMsg *m) {
  /* stopping must work across versions, so it is checked first */
  if (m->value == HELLO_SHUTDOWN) {
    s->quit = true;
    return; /* the connection stays open until the host is gone */
  }
  if (m->protocol != WIRE_PROTOCOL) refuse(s, conn, WELCOME_WRONG_VERSION);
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
  int cols = m->cols < 2 ? 2 : m->cols;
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
      for (int i = 0; i < PANES; i++)
        if (s->pane[i] && s->io.busy(s->io.ctx, s->pane[i]->id)) busy++;
      WireMsg r = { .type = MSG_BUSY_REPLY, .value = busy };
      view_send(s, &r, NULL, 0);
      break;
    }
    case MSG_SHUTDOWN: s->quit = true; break;
    default: break;
  }
}

/* ------------------------------------------------------------------ events */
void session_frame(Session *s, int conn, uint8_t type, const uint8_t *payload, size_t len) {
  ASSERT(conn > 0);
  WireMsg m;
  bool parsed = wire_parse(type, payload, len, &m);
  /* not our protocol, or talking before saying hello: drop it */
  if (!parsed || (conn != s->view && m.type != MSG_HELLO)) {
    if (conn == s->waiting) s->waiting = 0;
    if (conn == s->view) detach(s);
    s->io.hangup(s->io.ctx, conn);
    return;
  }
  if (conn == s->view) request(s, &m);
  else hello(s, conn, &m);
}

void session_sent(Session *s, int conn) {
  if (conn == s->view && s->attaching) attach_next(s);
}

void session_closed(Session *s, int conn) {
  if (conn == s->waiting) s->waiting = 0;
  if (conn == s->view) detach(s);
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
  status_end_of_program(&p->status);
  p->progress = -1;
  if (streams(s, p)) {
    WireMsg m = { .type = MSG_EXITED, .id = (uint32_t)p->id, .value = code };
    view_send(s, &m, NULL, 0);
  }
  reap(s);
}

/* ------------------------------------------------------------------ lifetime */
Session *session_new(const SessionIo *io) {
  Session *s = calloc(1, sizeof *s);
  if (!s) return NULL;
  s->io = *io;
  s->next_id = 1;
  settings_defaults(&s->set);
  return s;
}

void session_free(Session *s) {
  if (!s) return;
  for (int i = 0; i < PANES; i++)
    if (s->pane[i]) remove_pane(s, i);
  free(s);
}

int session_view(const Session *s) { return s->view; }
bool session_quit(const Session *s) { return s->quit; }
bool session_had_view(const Session *s) { return s->had_view; }

bool session_empty(const Session *s) {
  for (int i = 0; i < PANES; i++)
    if (s->pane[i]) return false;
  return !s->view;
}

GhosttyTerminal session_terminal(const Session *s, int pane) {
  const Pane *p = pane_of(s, (uint32_t)pane);
  return p ? p->term : NULL;
}

int session_panes(const Session *s, int *ids, int cap) {
  int n = 0;
  for (int i = 0; i < PANES && n < cap; i++)
    if (s->pane[i]) ids[n++] = s->pane[i]->id;
  return n;
}
