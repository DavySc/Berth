/* lb.h - `lb`, the task log agents and people share: tasks, claims tied to Berth panes, dated
 * findings, compact reads. design/tasks.md says why; this file says what is promised.
 *
 * Pure but for SQLite: no Windows, no process, no clock, no Berth. Everything the outside
 * world decides comes in through LbEnv, so tests run it with a made-up clock and a made-up list
 * of live panes.
 *
 * Rules the code keeps (checked in tests/test_lb.c, and modelled in design/BerthClaims.tla):
 *   - a task has at most one claim, and a pane claims at most one task
 *   - a claim names (session, host, pane), never a pane number alone: the next host starts at 1 again
 *   - every command that reads or writes while a claim exists first asks which panes live, and
 *     releases the claims of the dead ones (and puts their task back to `ready`); a claim is
 *     checked again after it was written, so a pane that died during the claim leaves nothing
 *   - if Berth cannot say (control off, refused), nothing is released: unknown is not dead
 *   - start, done, release and `status` tell the tab what the pane is on (OSC 7501, task number and title in the
 *     message), so the tab row shows it with no help from Berth's code; touch/status are the hooks' heartbeat
 *   - findings are appended and never changed; a checkpoint hides the older ones from the
 *     short read, not from `show --all`
 *
 * Thread: one at a time.  Locks: SQLite's own, with a wait.  Owns: nothing it is given. */
#ifndef BERTH_LB_H
#define BERTH_LB_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#define LB_MAX_LIVE 64
#define LB_SESSION_LEN 32 /* a session name, as BERTH_SESSION has it */
#define LB_HOST_LEN 16 /* hex digits, as BERTH_HOST and `berthctl ls --json` print them */

typedef struct {
  char host[LB_HOST_LEN + 1];
  uint32_t pane;
} LbPane;

/* What Berth says about the panes that are running. */
typedef struct {
  bool known;    /* false: Berth could not be asked, so nothing is learned from the rest */
  bool berth_up; /* known and false: no Berth is running, so no pane is alive */
  char host[LB_HOST_LEN + 1];
  LbPane pane[LB_MAX_LIVE];
  size_t count;
} LbLive;

/* The ways `lb` ends. */
enum { LB_OK = 0, LB_REFUSED = 1, LB_USAGE = 2, LB_NO_TASK = 3, LB_FAILED = 4 };

typedef struct {
  const char *db;                                   /* the file; created if it is not there */
  char who_host[LB_HOST_LEN + 1];                   /* BERTH_HOST, "" outside a pane */
  char who_session[LB_SESSION_LEN + 1];             /* BERTH_SESSION: each Berth window has a host of its own */
  int who_pane;                                     /* BERTH_PANE, 0 outside a pane */
  int64_t (*now)(void *ctx);                        /* seconds since 1970; NULL: the system's clock */
  void (*live)(void *ctx, const char *session, LbLive *out); /* the panes of that session; NULL: unknown */
  void (*emit)(void *ctx, const char *bytes, size_t n); /* terminal bytes for this pane (OSC 7501); NULL: none */
  const char *hooks;                                /* hooks.txt: moment = command; NULL or missing: none */
  const char *checks;                               /* checks.txt: name = command; NULL or missing: none */
  int (*run_check)(void *ctx, const char *const *argv, int argc, char *out, size_t cap, unsigned timeout_s); /* runs one check here, output (both streams, cut to cap) in out, its exit code; <0: could not run */
  int (*run_quiet)(void *ctx, const char *const *argv, int argc, char *out, size_t cap, unsigned timeout_s); /* like run_check, for the program lb itself runs (git, hooks): stdout only, and nothing on stderr if it is missing; NULL: run_check is used */
  const char *agents;                               /* the agents file; NULL or missing: claude only */
  int (*fetch)(void *ctx, const char *const *argv, int argc, char *out, size_t cap); /* runs gh or az, gives what it printed (cut to cap); its exit code, <0 if it could not start; NULL: `lb import` cannot */
  int (*prepare)(void *ctx, const char *const *argv, int argc); /* before the claim: can this be started? <0: no, and it said why; NULL: skip */
  int (*launch)(void *ctx, const char *const *argv, int argc); /* runs the agent here, waits, gives its exit code; NULL: `lb run` cannot */
  int (*edit_doc)(void *ctx, const char *start, char *out, size_t cap); /* a person edits the text in their editor, waits, gives what is saved; <0: it did not finish; NULL: `--open` cannot */
  int (*rescue)(void *ctx, const char *text, char *path_out, size_t cap); /* keeps a rejected --open text in a file, gives its path; <0: could not; NULL: only stderr has it */
  void *ctx;
} LbEnv;

/* Runs one command (argv without the program name). Output to out, complaints to err. */
int lb_run(int argc, const char *const *argv, const LbEnv *env, FILE *out, FILE *err);

/* `berthctl ls --json` in, the live panes out. False: it is not that. */
bool lb_live_parse(const char *json, LbLive *out);

/* The text for an agent's CLAUDE.md. */
const char *lb_skill_text(void);

#endif
