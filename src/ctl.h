/* ctl.h - berthctl, the command line for driving a running Berth, without the pipe.
 *
 * Pure: it turns arguments into one request, and a host's replies into text and an exit
 * code. ctl_main.c is the other half: the console, the pipe and the session lookup.
 * One table of commands drives the parser, `help`, and every usage message, so they cannot
 * disagree; a test fails if a command lacks its text.
 *
 * Thread: one at a time.  Locks: none.  Owns: nothing; the arguments are borrowed.
 *
 * Exit codes (CTL_EXIT_*): 0 done; 1 the host said no (no such pane, busy, too big, limit)
 * or the pane was gone; 2 usage; 3 no Berth is running; 4 the host refuses control (it is
 * off, full, or too old); 5 the host does not do that yet. `wait` ends with the program's own
 * exit code when it exits, 124 on timeout and 125 when the pane went away: the first line it
 * prints says which, for the case where a program exits with 124. */
#ifndef BERTH_CTL_H
#define BERTH_CTL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "wire.h"

enum {
  CTL_EXIT_OK = 0,
  CTL_EXIT_FAILED = 1,
  CTL_EXIT_USAGE = 2,
  CTL_EXIT_NO_HOST = 3,
  CTL_EXIT_REFUSED = 4,
  CTL_EXIT_UNSUPPORTED = 5,
  CTL_EXIT_TIMEOUT = 124,
  CTL_EXIT_GONE = 125
};

typedef enum { CMD_LS, CMD_CAPTURE, CMD_SEND, CMD_PASTE, CMD_WAIT, CMD_KILL, CMD_EVENTS, CMD_SKILL, CMD_VERSION, CMD_HELP, CMD_COUNT } CtlCmd;

#define CTL_SESSION_MAX 32
#define CTL_TEXT_MAX 65536 /* what `send` takes on the command line, after escapes */

typedef struct {
  CtlCmd cmd;
  char session[CTL_SESSION_MAX + 1]; /* "" : look for one */
  uint32_t pane;
  bool json, scrollback, no_trim, enter, escapes;
  uint32_t timeout_ms, rows;
  uint8_t text[CTL_TEXT_MAX]; /* send: the bytes, escapes done, then Enter if asked */
  size_t text_len;
  CtlCmd help_for; /* help: which command, or CMD_COUNT for the list */
  char error[200]; /* when parsing fails: what is wrong */
} CtlArgs;

/* argv excludes the program name; strings are UTF-8. False: *a has `error`, and exit 2. */
bool ctl_parse(int argc, const char *const *argv, CtlArgs *a);

/* A destination for what is printed: fd 1 is the output, fd 2 the errors. */
typedef struct {
  void *ctx;
  void (*write)(void *ctx, int fd, const char *s, size_t n);
} CtlSink;

/* The help text: of one command, or (CMD_COUNT) of all. Also what a usage error shows. */
void ctl_help(CtlCmd c, const CtlSink *out);
const char *ctl_name(CtlCmd c);

/* help and version, which need no host: prints, and returns the exit code. */
int ctl_local(const CtlArgs *a, const CtlSink *out);

/* The guide for a program or an agent that is to drive Berth, as markdown, made from the same table
 * as the parser and `help` so that it cannot say what they do not. */
void ctl_guide(const CtlSink *out);

/* Is the command one that needs a host? (`help`, `skill` and `version` do not.) */
bool ctl_needs_host(CtlCmd c);
/* Does the command read the standard input (paste)? Its bytes go to ctl_request. */
bool ctl_reads_input(CtlCmd c);

/* The request for the command: false if there is none (help, version). `input` is what
 * paste reads. The tag is always CTL_TAG. data points into a or input. */
#define CTL_TAG 1u
bool ctl_request(const CtlArgs *a, const uint8_t *input, size_t input_len, WireMsg *m, const uint8_t **data,
                 size_t *len);

/* What is happening to one request. */
typedef struct {
  const CtlArgs *a;
  bool watching;       /* events: the watch was accepted */
  size_t captured;     /* capture: bytes written so far */
  int exit_code;
} CtlRun;

void ctl_run_start(CtlRun *r, const CtlArgs *a);
typedef enum { CTL_MORE, CTL_DONE } CtlStep;
/* One message from the host. Prints what it has to say; after CTL_DONE r->exit_code is the answer. */
CtlStep ctl_reply(CtlRun *r, const WireMsg *m, const CtlSink *out);
/* The connection ended before the answer: exit code and message. */
int ctl_lost(CtlRun *r, const CtlSink *out);

/* Whether a host said yes to the hello, and the exit code for what it said. */
int ctl_welcome_exit(uint32_t status);
const char *ctl_status_text(uint32_t status); /* CTL_* result */

/* Doing the escapes of `send -e`: \n \r \t \e \\ and \xHH. False on a bad escape. */
bool ctl_unescape(const char *in, uint8_t *out, size_t cap, size_t *len);
/* A string as a JSON string, quotes included, into out. Returns the length, or 0 if it does not fit. */
size_t ctl_json_string(const char *s, size_t n, char *out, size_t cap);

#endif
