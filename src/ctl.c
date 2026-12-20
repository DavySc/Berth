#include "ctl.h"
#include "envblock.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ the commands */
enum { O_JSON = 1, O_SCROLL = 2, O_NOTRIM = 4, O_ENTER = 8, O_ESC = 16, O_TIMEOUT = 32, O_ROWS = 64 };

typedef struct {
  const char *name, *usage, *help;
  int min_args, max_args;
  unsigned opts; /* the options besides --session that it takes */
} Command;

/* The same order as CtlCmd. */
static const Command commands[CMD_COUNT] = {
  { "ls", "ls [--json]", "List the panes: id, size, state, status, title.", 0, 0, O_JSON },
  { "capture", "capture ID [--scrollback] [--no-trim] [--rows N]",
    "Print the text of a pane. By default what is on its screen, with the spaces at the end of lines "
    "removed; --scrollback adds what scrolled off, --rows N keeps the last N rows. A pane with more than "
    "32768 rows to read (blank rows at the end count) is too big; --rows usually helps.",
    1, 1, O_SCROLL | O_NOTRIM | O_ROWS },
  { "send", "send ID TEXT [--enter] [-e]",
    "Type TEXT into a pane, as it is. --enter adds Enter. -e reads \\n \\r \\t \\e \\\\ and \\xHH in TEXT. "
    "Put -- before TEXT if it starts with a dash.", 2, 2,
    O_ENTER | O_ESC },
  { "paste", "paste ID",
    "Paste what comes in on the standard input, as a paste: bracketed if the program asked for that.", 1, 1, 0 },
  { "wait", "wait ID [--timeout MS] [--json]",
    "Wait for a pane's program to exit. Prints \"exited CODE\", \"timeout\" or \"gone\", and ends with the "
    "program's exit code, 124 for a timeout or 125 if the pane went away.",
    1, 1, O_TIMEOUT | O_JSON },
  { "kill", "kill ID", "End a pane's program. The pane stays, showing that it exited.", 1, 1, 0 },
  { "events", "events [--json]",
    "Print what happens to the panes, one line each, until interrupted: added, removed, exited, title, "
    "status. Every line starts with a revision; list first, then read the events after it.",
    0, 0, O_JSON },
  { "skill", "skill [show]",
    "Print a short guide to driving Berth from a program or an agent: what the commands do, how to find "
    "your own pane, and the exit codes. Made from this program's own command table.",
    0, 1, 0 },
  { "version", "version", "Print the control protocol this program speaks.", 0, 0, 0 },
  { "help", "help [COMMAND]", "Show this text, or that of one command.", 0, 1, 0 },
};

static const struct { unsigned bit; const char *name; } option_names[] = {
  { O_JSON, "--json" }, { O_SCROLL, "--scrollback" }, { O_NOTRIM, "--no-trim" }, { O_ENTER, "--enter" },
  { O_ESC, "-e" },      { O_TIMEOUT, "--timeout" },   { O_ROWS, "--rows" },
};

const char *ctl_name(CtlCmd c) { return c < CMD_COUNT ? commands[c].name : ""; }
bool ctl_needs_host(CtlCmd c) { return c != CMD_VERSION && c != CMD_HELP && c != CMD_SKILL; }
bool ctl_reads_input(CtlCmd c) { return c == CMD_PASTE; }

static void say(const CtlSink *out, int fd, const char *s) { out->write(out->ctx, fd, s, strlen(s)); }

void ctl_help(CtlCmd c, const CtlSink *out) {
  if (c < CMD_COUNT) {
    say(out, 1, "usage: berthctl [--session NAME] ");
    say(out, 1, commands[c].usage);
    say(out, 1, "\n\n");
    say(out, 1, commands[c].help);
    say(out, 1, "\n");
    return;
  }
  say(out, 1, "usage: berthctl [--session NAME] COMMAND [ARGUMENTS]\n\n"
              "Drives a running Berth. Without --session it uses the one session that is running, and says so\n"
              "if there are several.\n\ncommands:\n");
  for (int i = 0; i < CMD_COUNT; i++) {
    say(out, 1, "  ");
    say(out, 1, commands[i].usage);
    say(out, 1, "\n      ");
    say(out, 1, commands[i].help);
    say(out, 1, "\n");
  }
  say(out, 1, "\nexit codes: 0 done, 1 the host said no, 2 usage, 3 no Berth is running, 4 control is off or\n"
              "refused, 5 the host cannot do that yet; wait ends with the program's exit code (124 timeout,\n"
              "125 pane gone).\n");
}

/* ------------------------------------------------------------------ arguments */
static bool fail(CtlArgs *a, const char *what, const char *arg) {
  if (arg) snprintf(a->error, sizeof a->error, "%.80s: %s", arg, what);
  else snprintf(a->error, sizeof a->error, "%s", what);
  return false;
}

static bool number(const char *s, uint32_t max, uint32_t *out) {
  if (!*s) return false;
  uint64_t v = 0;
  for (; *s; s++) {
    if (*s < '0' || *s > '9') return false;
    v = v * 10 + (uint64_t)(*s - '0');
    if (v > max) return false;
  }
  *out = (uint32_t)v;
  return true;
}

static bool session_ok(const char *s) {
  size_t n = strlen(s);
  if (!n || n > CTL_SESSION_MAX) return false;
  for (; *s; s++) {
    bool ok = (*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z') || (*s >= '0' && *s <= '9') || *s == '_' || *s == '-';
    if (!ok) return false;
  }
  return true;
}

static int hex(char c) {
  return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

bool ctl_unescape(const char *in, uint8_t *out, size_t cap, size_t *len) {
  size_t n = 0;
  for (; *in; in++) {
    uint8_t b = (uint8_t)*in;
    if (b == '\\') {
      in++;
      switch (*in) {
        case 'n': b = '\n'; break;
        case 'r': b = '\r'; break;
        case 't': b = '\t'; break;
        case 'e': b = 0x1b; break;
        case '\\': b = '\\'; break;
        case 'x': {
          int hi = in[1] ? hex(in[1]) : -1, lo = hi >= 0 && in[2] ? hex(in[2]) : -1;
          if (hi < 0 || lo < 0) return false;
          b = (uint8_t)(hi << 4 | lo);
          in += 2;
          break;
        }
        default: return false; /* a backslash at the end too */
      }
    }
    if (n >= cap) return false;
    out[n++] = b;
  }
  *len = n;
  return true;
}

bool ctl_parse(int argc, const char *const *argv, CtlArgs *a) {
  memset(a, 0, sizeof *a);
  a->help_for = CMD_COUNT;
  const char *pos[4];
  int npos = 0;
  unsigned given = 0;
  bool help = false, only_positional = false;
  for (int i = 0; i < argc; i++) {
    const char *s = argv[i];
    if (only_positional || s[0] != '-' || !s[1]) {
      if (npos == 4) return fail(a, "too many arguments", NULL);
      pos[npos++] = s;
    } else if (!strcmp(s, "--")) {
      only_positional = true;
    } else if (!strcmp(s, "-h") || !strcmp(s, "--help")) {
      help = true;
    } else if (!strcmp(s, "--session")) {
      if (i + 1 >= argc) return fail(a, "--session needs a name", NULL);
      if (!session_ok(argv[i + 1])) return fail(a, "not a session name (1 to 32 of A-Z a-z 0-9 _ -)", argv[i + 1]);
      strcpy(a->session, argv[++i]);
    } else if (!strcmp(s, "--timeout") || !strcmp(s, "--rows")) {
      bool timeout = s[2] == 't';
      if (i + 1 >= argc) return fail(a, "that option needs a number", s);
      uint32_t v;
      if (!number(argv[i + 1], timeout ? 3600000u : 1000000u, &v)) return fail(a, "not a number in range", argv[i + 1]);
      i++;
      if (timeout) { a->timeout_ms = v; given |= O_TIMEOUT; }
      else { a->rows = v; given |= O_ROWS; }
    } else {
      unsigned bit = 0;
      for (size_t k = 0; k < sizeof option_names / sizeof option_names[0]; k++)
        if (!strcmp(s, option_names[k].name) || (!strcmp(s, "--escapes") && option_names[k].bit == O_ESC)) bit = option_names[k].bit;
      if (!bit) return fail(a, "unknown option", s);
      given |= bit;
      if (bit == O_JSON) a->json = true;
      if (bit == O_SCROLL) a->scrollback = true;
      if (bit == O_NOTRIM) a->no_trim = true;
      if (bit == O_ENTER) a->enter = true;
      if (bit == O_ESC) a->escapes = true;
    }
  }
  if (!npos) {
    if (help) { a->cmd = CMD_HELP; return true; }
    return fail(a, "no command; try: berthctl help", NULL);
  }
  CtlCmd c = CMD_COUNT;
  for (int i = 0; i < CMD_COUNT; i++)
    if (!strcmp(pos[0], commands[i].name)) c = (CtlCmd)i;
  if (c == CMD_COUNT) return fail(a, "no such command; try: berthctl help", pos[0]);
  a->cmd = c;
  if (help) { /* "send --help" is help for send */
    a->help_for = c;
    a->cmd = CMD_HELP;
    return true;
  }
  const Command *k = &commands[c];
  for (size_t b = 0; b < sizeof option_names / sizeof option_names[0]; b++)
    if ((given & option_names[b].bit) && !(k->opts & option_names[b].bit)) {
      snprintf(a->error, sizeof a->error, "%s does not take %s", k->name, option_names[b].name);
      return false;
    }
  int args = npos - 1;
  if (args < k->min_args || args > k->max_args) {
    snprintf(a->error, sizeof a->error, "usage: berthctl %s", k->usage);
    return false;
  }
  if (c == CMD_SKILL && args == 1 && strcmp(pos[1], "show")) return fail(a, "only: skill show", pos[1]);
  if (c == CMD_SKILL) return true;
  if (c == CMD_HELP) {
    if (args == 1) {
      a->help_for = CMD_COUNT;
      for (int i = 0; i < CMD_COUNT; i++)
        if (!strcmp(pos[1], commands[i].name)) a->help_for = (CtlCmd)i;
      if (a->help_for == CMD_COUNT) return fail(a, "no such command", pos[1]);
    }
    return true;
  }
  if (k->min_args >= 1) {
    uint32_t id;
    if (!number(pos[1], 999999999u, &id) || !id) return fail(a, "not a pane id", pos[1]);
    a->pane = id;
  }
  if (c == CMD_SEND) {
    size_t n = 0;
    if (a->escapes) {
      if (!ctl_unescape(pos[2], a->text, CTL_TEXT_MAX - 1, &n)) return fail(a, "bad escape, or too long", pos[2]);
    } else {
      n = strlen(pos[2]);
      if (n > CTL_TEXT_MAX - 1) return fail(a, "too long", NULL);
      memcpy(a->text, pos[2], n);
    }
    if (a->enter) a->text[n++] = '\r';
    if (!n) return fail(a, "nothing to send; use --enter to press Enter", NULL);
    a->text_len = n;
  }
  return true;
}

/* ------------------------------------------------------------------ requests */
bool ctl_request(const CtlArgs *a, const uint8_t *input, size_t input_len, WireMsg *m, const uint8_t **data,
                 size_t *len) {
  *m = (WireMsg){ .tag = CTL_TAG, .id = a->pane };
  *data = NULL;
  *len = 0;
  switch (a->cmd) {
    case CMD_LS: m->type = MSG_CTL_LIST; return true;
    case CMD_CAPTURE:
      m->type = MSG_CTL_CAPTURE;
      m->kind = CTLCAP_TEXT;
      m->flags = (uint8_t)((a->no_trim ? 0 : CTLCAPF_TRIM) | (a->scrollback ? CTLCAPF_SCROLLBACK : 0));
      m->arg = a->rows;
      return true;
    case CMD_SEND:
      m->type = MSG_CTL_SEND;
      *data = a->text;
      *len = a->text_len;
      return a->text_len >= 1 && a->text_len <= WIRE_CTL_SEND_MAX;
    case CMD_PASTE:
      m->type = MSG_CTL_PASTE;
      *data = input;
      *len = input_len;
      return input && input_len >= 1 && input_len <= WIRE_CTL_SEND_MAX;
    case CMD_WAIT: m->type = MSG_CTL_WAIT; m->arg = a->timeout_ms; return true;
    case CMD_KILL: m->type = MSG_CTL_KILL; return true;
    case CMD_EVENTS: m->type = MSG_CTL_WATCH; m->arg = (1u << CTLEV_COUNT) - 1; return true;
    default: return false;
  }
}

/* ------------------------------------------------------------------ answers */
const char *ctl_status_text(uint32_t s) {
  switch (s) {
    case CTL_OK: return "ok";
    case CTL_NO_PANE: return "no such pane";
    case CTL_TOO_BIG: return "too big: ask for fewer rows with --rows";
    case CTL_BUSY: return "busy: another capture is still on its way";
    case CTL_REFUSED: return "refused";
    case CTL_LIMIT: return "a limit was reached (too many waits, or out of memory)";
    case CTL_BAD: return "the host cannot do that";
    case CTL_UNSUPPORTED: return "this host does not support that yet";
    default: return "unknown answer";
  }
}

static int status_exit(uint32_t s) {
  switch (s) {
    case CTL_OK: return CTL_EXIT_OK;
    case CTL_REFUSED: return CTL_EXIT_REFUSED;
    case CTL_UNSUPPORTED: return CTL_EXIT_UNSUPPORTED;
    default: return CTL_EXIT_FAILED;
  }
}

int ctl_welcome_exit(uint32_t status) {
  switch (status) {
    case WELCOME_OK: return CTL_EXIT_OK;
    case WELCOME_REFUSED: case WELCOME_FULL: case WELCOME_WRONG_VERSION: return CTL_EXIT_REFUSED;
    default: return CTL_EXIT_FAILED;
  }
}

size_t ctl_json_string(const char *s, size_t n, char *out, size_t cap) {
  size_t o = 0;
  if (cap < 3) return 0;
  out[o++] = '"';
  for (size_t i = 0; i < n; i++) {
    uint8_t b = (uint8_t)s[i];
    char esc[8];
    size_t k = 0;
    if (b == '"' || b == '\\') { esc[0] = '\\'; esc[1] = (char)b; k = 2; }
    else if (b == '\n') { esc[0] = '\\'; esc[1] = 'n'; k = 2; }
    else if (b == '\r') { esc[0] = '\\'; esc[1] = 'r'; k = 2; }
    else if (b == '\t') { esc[0] = '\\'; esc[1] = 't'; k = 2; }
    else if (b < 0x20 || b == 0x7F) { k = (size_t)snprintf(esc, sizeof esc, "\\u%04x", b); }
    else if (b == 0xC2 && i + 1 < n && (uint8_t)s[i + 1] >= 0x80 && (uint8_t)s[i + 1] <= 0x9F) {
      /* a C1 control: some terminals act on it */
      k = (size_t)snprintf(esc, sizeof esc, "\\u%04x", (uint8_t)s[++i]);
    } else { esc[0] = (char)b; k = 1; }
    if (o + k + 2 > cap) return 0;
    memcpy(out + o, esc, k);
    o += k;
  }
  out[o++] = '"';
  out[o] = 0;
  return o;
}

/* For a person's eyes: a title may hold anything a program printed, and a terminal acts on controls. */
static size_t plain(const char *s, char *out, size_t cap) {
  size_t o = 0;
  for (size_t i = 0; s[i] && o + 1 < cap; i++) {
    uint8_t b = (uint8_t)s[i];
    if (b < 0x20 || b == 0x7F) out[o++] = '?';
    else if (b == 0xC2 && (uint8_t)s[i + 1] >= 0x80 && (uint8_t)s[i + 1] <= 0x9F) { out[o++] = '?'; i++; }
    else out[o++] = (char)b;
  }
  out[o] = 0;
  return o;
}

static const char *const state_names[] = { "none", "idle", "done", "working", "error", "blocked" };
static const char *const event_names[CTLEV_COUNT] = { "added", "removed", "exited", "title", "status" };

void ctl_run_start(CtlRun *r, const CtlArgs *a) { *r = (CtlRun){ .a = a }; }

static CtlStep finish(CtlRun *r, int code) {
  r->exit_code = code;
  return CTL_DONE;
}

static CtlStep refused(CtlRun *r, uint32_t status, const CtlSink *out) {
  if (status != CTL_OK) {
    say(out, 2, "berthctl: ");
    say(out, 2, ctl_status_text(status));
    say(out, 2, "\n");
  }
  return finish(r, status_exit(status));
}

static CtlStep list(CtlRun *r, const WireMsg *m, const CtlSink *out) {
  static CtlPane panes[MAX_PANES];
  size_t n = 0;
  if (!wire_ctl_panes(m->data, m->len, panes, MAX_PANES, &n)) {
    say(out, 2, "berthctl: the host sent a list that makes no sense\n");
    return finish(r, CTL_EXIT_FAILED);
  }
  char line[8192];
  if (r->a->json) {
    int k = snprintf(line, sizeof line, "{\"host\":\"%016llx\",\"revision\":%llu,\"panes\":[", (unsigned long long)m->host,
                     (unsigned long long)m->revision);
    out->write(out->ctx, 1, line, (size_t)k);
    for (size_t i = 0; i < n; i++) {
      char title[WIRE_CTL_TITLE_MAX * 6 + 4];
      if (!ctl_json_string(panes[i].title, strlen(panes[i].title), title, sizeof title)) strcpy(title, "\"\"");
      k = snprintf(line, sizeof line,
                   "%s{\"id\":%u,\"cols\":%u,\"rows\":%u,\"exited\":%s,\"exit_code\":%u,\"busy\":%s,\"status\":\"%s\","
                   "\"title\":%s}",
                   i ? "," : "", panes[i].id, panes[i].cols, panes[i].rows, panes[i].exited ? "true" : "false",
                   panes[i].exit_code, panes[i].busy ? "true" : "false", state_names[panes[i].status], title);
      out->write(out->ctx, 1, line, (size_t)k);
    }
    say(out, 1, "]}\n");
    return finish(r, CTL_EXIT_OK);
  }
  for (size_t i = 0; i < n; i++) {
    char title[WIRE_CTL_TITLE_MAX + 1], state[40];
    plain(panes[i].title, title, sizeof title);
    if (panes[i].exited) snprintf(state, sizeof state, "exited %u", panes[i].exit_code);
    else snprintf(state, sizeof state, "%s", panes[i].busy ? "busy" : "running");
    int k = snprintf(line, sizeof line, "%-5u %4ux%-4u %-10s %-8s %s\n", panes[i].id, panes[i].cols, panes[i].rows, state,
                     state_names[panes[i].status], title);
    out->write(out->ctx, 1, line, (size_t)k);
  }
  return finish(r, CTL_EXIT_OK);
}

static void event_line(const WireMsg *m, bool json, const CtlSink *out) {
  char line[160];
  const char *kind = m->kind < CTLEV_COUNT ? event_names[m->kind] : "unknown";
  int k;
  if (json)
    k = snprintf(line, sizeof line, "{\"revision\":%llu,\"kind\":\"%s\",\"pane\":%u,\"value\":%u}\n",
                 (unsigned long long)m->revision, kind, m->id, m->value);
  else if (m->kind == CTLEV_EXITED)
    k = snprintf(line, sizeof line, "%llu %s pane %u code %u\n", (unsigned long long)m->revision, kind, m->id, m->value);
  else
    k = snprintf(line, sizeof line, "%llu %s pane %u\n", (unsigned long long)m->revision, kind, m->id);
  out->write(out->ctx, 1, line, (size_t)k);
}

CtlStep ctl_reply(CtlRun *r, const WireMsg *m, const CtlSink *out) {
  const CtlArgs *a = r->a;
  if (m->type == MSG_CTL_EVENT) {
    if (a->cmd == CMD_EVENTS && r->watching) event_line(m, a->json, out);
    return CTL_MORE;
  }
  if (!wire_is_control(m->type) || m->tag != CTL_TAG) return CTL_MORE; /* not an answer to us */
  if (m->type == MSG_CTL_RESULT) {
    if (a->cmd == CMD_EVENTS && m->kind == CTL_OK) {
      r->watching = true;
      return CTL_MORE;
    }
    return refused(r, m->kind, out);
  }
  switch (a->cmd) {
    case CMD_LS: return m->type == MSG_CTL_LISTED ? list(r, m, out) : CTL_MORE;
    case CMD_CAPTURE:
      if (m->type == MSG_CTL_DATA) {
        out->write(out->ctx, 1, (const char *)m->data, m->len);
        r->captured += m->len;
        return CTL_MORE;
      }
      if (m->type == MSG_CTL_DATA_END) {
        if (m->arg != r->captured) {
          say(out, 2, "berthctl: the capture came out the wrong length\n");
          return finish(r, CTL_EXIT_FAILED);
        }
        return finish(r, CTL_EXIT_OK);
      }
      return CTL_MORE;
    case CMD_WAIT:
      if (m->type != MSG_CTL_WAITED) return CTL_MORE;
      {
        char line[64];
        int code = m->kind == CTLWAIT_EXITED ? (int)m->value : m->kind == CTLWAIT_TIMEOUT ? CTL_EXIT_TIMEOUT : CTL_EXIT_GONE;
        int k;
        if (m->kind == CTLWAIT_EXITED)
          k = snprintf(line, sizeof line, a->json ? "{\"outcome\":\"exited\",\"code\":%u}\n" : "exited %u\n", m->value);
        else
          k = snprintf(line, sizeof line, a->json ? "{\"outcome\":\"%s\"}\n" : "%s\n", m->kind == CTLWAIT_TIMEOUT ? "timeout" : "gone");
        out->write(out->ctx, 1, line, (size_t)k);
        return finish(r, code);
      }
    default: return CTL_MORE;
  }
}

int ctl_lost(CtlRun *r, const CtlSink *out) {
  /* an events stream ends this way when the host goes: that is its end, not an error */
  if (r->a->cmd == CMD_EVENTS && r->watching) return r->exit_code = CTL_EXIT_OK;
  say(out, 2, "berthctl: the connection to Berth ended before it answered\n");
  return r->exit_code = CTL_EXIT_FAILED;
}

void ctl_guide(const CtlSink *out) {
  say(out, 1,
      "# Driving Berth\n\n"
      "Berth is a terminal. Every pane's program runs in a session host that keeps running when the window\n"
      "is closed. `berthctl` lets another program, such as an agent running in one pane, see and drive the\n"
      "others. It talks to a host that lets it in; the setting `control = off` closes that door.\n\n"
      "## Finding your way\n\n"
      "- Every program started in a pane has `" ENV_PANE "` (its own pane number) and `" ENV_SESSION "` (its\n"
      "  session) in its environment. `berthctl --session %" ENV_SESSION "% capture %" ENV_PANE "%` reads your\n"
      "  own pane (in bash: `$" ENV_PANE "`). `" ENV_HOST "` names the host process.\n"
      "- `berthctl ls` lists the panes of the one running session; with several, add `--session NAME`.\n"
      "- Pane numbers are never reused while the host runs, but a new host (after `berth --kill`, signing out or\n"
      "  a restart) starts again at 1. To remember a pane, keep the pair `$" ENV_HOST "` and `$" ENV_PANE "`; `ls --json`\n"
      "  has the same `host` (16 hex digits), so you can tell your pane from a new pane with the same number.\n\n"
      "## Commands\n\n");
  for (int i = 0; i < CMD_COUNT; i++) {
    if (i == CMD_HELP) continue;
    say(out, 1, "- `berthctl ");
    say(out, 1, commands[i].usage);
    say(out, 1, "`: ");
    say(out, 1, commands[i].help);
    say(out, 1, "\n");
  }
  say(out, 1,
      "\n## Patterns\n\n"
      "- Run something and read the result: `send ID \"cmd\" --enter`, pause, then `capture ID --rows 40`.\n"
      "  `wait` is for the pane's program to end, not for a command typed into its shell.\n"
      "- Follow changes without polling: run `ls --json` once (it has a revision), then `events`; every event\n"
      "  carries a revision one higher than the last. A gap means you missed something: run `ls` again.\n"
      "- `capture` is a snapshot of text, trimmed. It does not include colors. A pane with more rows than a\n"
      "  capture may read answers \"too big\": try `--rows`.\n"
      "- `send` types the text as if you typed it, so a program that reads keys gets the keys. `paste` is a\n"
      "  paste: a shell with bracketed paste will not run it until Enter.\n"
      "- What you type goes to the pane next to what the person types, between messages and never in the middle\n"
      "  of one. Do not type into a pane that is not yours without being asked to.\n\n"
      "## Exit codes\n\n"
      "0 done. 1 the host said no (no such pane, busy, too big, a limit). 2 usage. 3 no Berth is running.\n"
      "4 control is off, full or too old. 5 the host cannot do that yet. `wait` ends with the program's own exit\n"
      "code, 124 for a timeout, 125 if the pane went away; its first line says which.\n");
}

int ctl_local(const CtlArgs *a, const CtlSink *out) {
  if (a->cmd == CMD_SKILL) {
    ctl_guide(out);
    return CTL_EXIT_OK;
  }
  if (a->cmd == CMD_HELP) {
    ctl_help(a->help_for, out);
    return CTL_EXIT_OK;
  }
  if (a->cmd == CMD_VERSION) {
    char line[96];
    int k = snprintf(line, sizeof line, "berthctl control protocol %08x to %08x\n", WIRE_CTL_PROTOCOL_MIN, WIRE_CTL_PROTOCOL_MAX);
    out->write(out->ctx, 1, line, (size_t)k);
    return CTL_EXIT_OK;
  }
  return CTL_EXIT_USAGE;
}
