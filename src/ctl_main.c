/* ctl_main.c - berthctl.exe: the console and the pipe around ctl.c.
 *
 * A separate program from berth.exe on purpose: berth.exe is a window program, so a shell does not
 * wait for it and a script never sees its exit code, and the exit code is what `wait` is for.
 *
 * Thread: the main thread, with the link's own threads behind it.  Locks: none.
 * Owns: the one link to the host, and the standard input it reads for paste. */
#include "link.h" /* first: windows.h before intrin.h */
#include "ctl.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SESSIONS 8           /* numbered sessions, one per window (client.c) */
#define HELLO_MS 5000        /* how long a host may take to answer the hello */
#define ANSWER_MS 60000      /* how long a command may wait for any message, except wait and events */

/* ------------------------------------------------------------------ output */
static void out_write(void *ctx, int fd, const char *s, size_t n) {
  (void)ctx;
  HANDLE h = GetStdHandle(fd == 1 ? STD_OUTPUT_HANDLE : STD_ERROR_HANDLE);
  if (!h || h == INVALID_HANDLE_VALUE) return;
  while (n) {
    DWORD wrote = 0, chunk = n > 65536 ? 65536 : (DWORD)n;
    if (!WriteFile(h, s, chunk, &wrote, NULL) || !wrote) return; /* a closed pipe: nobody is reading */
    s += wrote;
    n -= wrote;
  }
}

static const CtlSink sink = { NULL, out_write };

static int fail(int code, const char *text) {
  out_write(NULL, 2, "berthctl: ", 10);
  out_write(NULL, 2, text, strlen(text));
  out_write(NULL, 2, "\n", 1);
  return code;
}

/* ------------------------------------------------------------------ arguments and input */
static bool utf8_args(int argc, wchar_t **argv, char **out) {
  for (int i = 0; i < argc; i++) {
    int n = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, argv[i], -1, NULL, 0, NULL, NULL);
    out[i] = n > 0 ? malloc((size_t)n) : NULL;
    if (!out[i] || WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, argv[i], -1, out[i], n, NULL, NULL) <= 0) return false;
  }
  return true;
}

/* All of the standard input, up to one byte more than a paste may be. */
static uint8_t *read_input(size_t *len) {
  HANDLE in = GetStdHandle(STD_INPUT_HANDLE);
  size_t cap = 65536, n = 0;
  uint8_t *buf = malloc(cap);
  *len = 0;
  if (!buf || !in || in == INVALID_HANDLE_VALUE) return buf;
  for (;;) {
    if (n == cap) {
      if (cap > WIRE_CTL_SEND_MAX) break; /* more than can be sent: the caller says so */
      uint8_t *bigger = realloc(buf, cap *= 2);
      if (!bigger) break;
      buf = bigger;
    }
    DWORD got = 0;
    if (!ReadFile(in, buf + n, (DWORD)(cap - n), &got, NULL) || !got) break;
    n += got;
  }
  *len = n;
  return buf;
}

/* ------------------------------------------------------------------ finding a host */
typedef struct {
  Link *link;
  wchar_t session[33];
  uint32_t welcome; /* the host's answer, or UINT32_MAX for none */
} Host;

static Host connect_session(const wchar_t *session) {
  Host h = { NULL, L"", UINT32_MAX };
  wchar_t name[256];
  wcsncpy_s(h.session, 33, session, _TRUNCATE);
  if (!link_pipe_name(session, name, 256)) return h;
  HANDLE pipe = link_connect(name);
  if (pipe == INVALID_HANDLE_VALUE) return h;
  Link *l = link_new(pipe);
  if (!l) return h;
  WireMsg hello = { .type = MSG_HELLO, .protocol = WIRE_CTL_PROTOCOL_MAX, .value = HELLO_CONTROL };
  uint8_t type = 0, *buf = NULL;
  size_t cap = 0;
  uint32_t len = 0;
  WireMsg w;
  if (link_send(l, &hello, NULL, 0) && link_recv(l, &type, &buf, &cap, &len, WIRE_MAX_PAYLOAD_FIXED, HELLO_MS) &&
      type == MSG_WELCOME && wire_parse(type, buf, len, &w))
    h.welcome = w.value;
  free(buf);
  if (h.welcome == WELCOME_OK) h.link = l;
  else link_free(l);
  return h;
}

/* Returns an exit code if no single host could be had, else 0 with *out set. */
static int find_host(const char *session_utf8, Host *out) {
  Host found[SESSIONS];
  int n = 0, refused = 0, answered = 0;
  wchar_t one[33];
  if (session_utf8[0]) {
    MultiByteToWideChar(CP_UTF8, 0, session_utf8, -1, one, 33);
    found[n] = connect_session(one);
    answered = found[n].welcome != UINT32_MAX;
    if (found[n].link) n++;
    else if (found[n].welcome != UINT32_MAX) refused = ctl_welcome_exit(found[n].welcome);
  } else {
    for (int i = 0; i < SESSIONS; i++) {
      _snwprintf_s(one, 33, _TRUNCATE, L"%d", i + 1);
      Host h = connect_session(one);
      if (h.welcome != UINT32_MAX) answered = 1;
      if (h.link) found[n++] = h;
      else if (h.welcome != UINT32_MAX) refused = ctl_welcome_exit(h.welcome);
    }
  }
  if (n == 1) {
    *out = found[0];
    return 0;
  }
  if (n > 1) {
    char text[200] = "several Berth sessions are running (";
    for (int i = 0; i < n; i++) {
      char one8[40];
      WideCharToMultiByte(CP_UTF8, 0, found[i].session, -1, one8, sizeof one8, NULL, NULL);
      strncat_s(text, sizeof text, i ? " " : "", _TRUNCATE);
      strncat_s(text, sizeof text, one8, _TRUNCATE);
      link_free(found[i].link);
    }
    strncat_s(text, sizeof text, "): pick one with --session", _TRUNCATE);
    return fail(CTL_EXIT_USAGE, text);
  }
  if (refused) return fail(refused, "Berth did not accept control: it is off, full, or older than berthctl (restart it)");
  return fail(CTL_EXIT_NO_HOST, answered ? "Berth did not answer" : "no Berth is running");
}

/* ------------------------------------------------------------------ main */
int wmain(int argc, wchar_t **argv) {
  /* Titles and pane text are UTF-8; a console shows them so only if told. */
  DWORD mode;
  if (GetConsoleMode(GetStdHandle(STD_OUTPUT_HANDLE), &mode)) SetConsoleOutputCP(CP_UTF8);

  int n = argc > 1 ? argc - 1 : 0;
  char **args = calloc((size_t)n + 1, sizeof *args);
  if (!args || !utf8_args(n, argv + 1, args)) return fail(CTL_EXIT_USAGE, "an argument is not valid text");
  static CtlArgs a;
  if (!ctl_parse(n, (const char *const *)args, &a)) {
    fail(CTL_EXIT_USAGE, a.error);
    return CTL_EXIT_USAGE;
  }
  if (!ctl_needs_host(a.cmd)) return ctl_local(&a, &sink);

  size_t input_len = 0;
  uint8_t *input = ctl_reads_input(a.cmd) ? read_input(&input_len) : NULL;
  WireMsg request;
  const uint8_t *data;
  size_t len;
  if (!ctl_request(&a, input, input_len, &request, &data, &len))
    return fail(CTL_EXIT_USAGE, ctl_reads_input(a.cmd) ? "nothing to paste on the standard input, or more than 2 MiB" : "no request");

  Host host;
  int code = find_host(a.session, &host);
  if (code) return code;
  if (!link_send(host.link, &request, data, len)) return fail(CTL_EXIT_FAILED, "could not send");

  CtlRun run;
  ctl_run_start(&run, &a);
  uint8_t type = 0, *buf = NULL;
  size_t cap = 0;
  uint32_t flen = 0;
  bool patient = a.cmd == CMD_WAIT || a.cmd == CMD_EVENTS;
  int exit_code = 0;
  bool done = false; /* not exit_code < 0: a program's exit code may be negative */
  while (!done) {
    WireMsg m;
    if (!link_recv(host.link, &type, &buf, &cap, &flen, WIRE_CTL_CHUNK + 64, patient ? INFINITE : ANSWER_MS) ||
        !wire_parse(type, buf, flen, &m)) {
      exit_code = ctl_lost(&run, &sink);
      break;
    }
    if (ctl_reply(&run, &m, &sink) == CTL_DONE) {
      exit_code = run.exit_code;
      done = true;
    }
  }
  free(buf);
  link_break(host.link);
  link_free(host.link);
  return exit_code;
}
