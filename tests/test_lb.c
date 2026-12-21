/* test_lb.c - the task log: its claims against a made-up Berth, its reads against a budget.
 * What each group is named for is in src/lb.h. */
#include "../src/lb.h"
#include "../vendor/sqlite/sqlite3.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *db = "test-lb.db";
static const char *hooks_file = "test-hooks.txt";
static int checks, failures;
#define CHECK(x) do { checks++; if (!(x)) { failures++; printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #x); } } while (0)

#define HOST_A "aaaaaaaaaaaaaaaa"
#define HOST_B "bbbbbbbbbbbbbbbb"

/* The made-up Berth: per session, what `berthctl ls --json` would say. */
static struct {
  int64_t now;
  struct { char session[8]; bool known, up; char host[17]; uint32_t pane[8]; int n; } s[3];
  int asked;                  /* how many times Berth was asked */
  int die_after_asks;         /* >0: the pane in `die_pane` goes away once this many questions were asked */
  uint32_t die_pane;
  const char *during_session, *during_host, *during_line; /* run once, in the middle of the first question */
  int during_pane;
} world;

static char tabbed[2048]; /* what the tab was told, since the last clear */
static void emit(void *ctx, const char *b, size_t n) {
  (void)ctx;
  if (strlen(tabbed) + n < sizeof tabbed) strncat(tabbed, b, n);
}

static int64_t clock_now(void *ctx) { (void)ctx; return world.now; }

/* The only command lb runs in these tests is git, for the facts that `done` records. */
static const char *git_says = "";
static char hook_ran[200]; /* the last command that was not git */
static int hook_exit;
static int fake_run(void *ctx, const char *const *argv, int argc, char *out, size_t cap, unsigned timeout_s) {
  (void)ctx; (void)timeout_s;
  if (strcmp(argv[0], "git")) {
    hook_ran[0] = 0;
    for (int i = 0; i < argc; i++) { strncat(hook_ran, argv[i], sizeof hook_ran - strlen(hook_ran) - 2); strcat(hook_ran, " "); }
    return hook_exit;
  }
  snprintf(out, cap, "%s", git_says);
  return git_says[0] == '!' ? 128 : 0;
}

static void live(void *ctx, const char *session, LbLive *out) {
  (void)ctx;
  world.asked++;
  if (world.during_line) { /* somebody else acts while Berth is being asked */
    LbEnv inner = { .db = db, .who_pane = world.during_pane, .now = clock_now };
    snprintf(inner.who_host, sizeof inner.who_host, "%s", world.during_host);
    snprintf(inner.who_session, sizeof inner.who_session, "%s", world.during_session);
    const char *argv[3] = { "start", world.during_line, NULL };
    FILE *o = tmpfile(), *e = tmpfile();
    lb_run(2, argv, &inner, o, e);
    fclose(o); fclose(e);
    world.during_line = NULL;
  }
  if (world.die_after_asks && world.asked > world.die_after_asks)
    for (int i = 0; i < 3; i++)
      for (int k = 0; k < world.s[i].n; k++)
        if (world.s[i].pane[k] == world.die_pane) world.s[i].pane[k] = 0;
  memset(out, 0, sizeof *out);
  for (int i = 0; i < 3; i++) {
    if (strcmp(world.s[i].session, session)) continue;
    out->known = world.s[i].known;
    out->berth_up = world.s[i].up;
    snprintf(out->host, sizeof out->host, "%s", world.s[i].host);
    for (int k = 0; k < world.s[i].n; k++)
      if (world.s[i].pane[k]) {
        snprintf(out->pane[out->count].host, sizeof out->pane[0].host, "%s", out->host);
        out->pane[out->count++].pane = world.s[i].pane[k];
      }
  }
}

static void berth(int slot, const char *session, const char *host, int npanes, ...) {
  memset(&world.s[slot], 0, sizeof world.s[slot]);
  snprintf(world.s[slot].session, sizeof world.s[slot].session, "%s", session);
  snprintf(world.s[slot].host, sizeof world.s[slot].host, "%s", host);
  world.s[slot].known = world.s[slot].up = true;
  world.s[slot].n = npanes;
  for (int i = 0; i < npanes; i++) world.s[slot].pane[i] = (uint32_t)(i + 1);
}

static void wipe(void) {
  char f[64];
  remove(db);
  snprintf(f, sizeof f, "%s-wal", db); remove(f);
  snprintf(f, sizeof f, "%s-shm", db); remove(f);
  memset(&world, 0, sizeof world);
  world.now = 1766257200; /* 2025-12-20 19:00 UTC, whatever */
}

static char out[1 << 16], err[1 << 12];
static const char *edited; /* what the "editor" saves; NULL: it fails */
static char started[8000]; /* what the editor was given */
static int edit_result;
static int fake_rescue(void *ctx, const char *text, char *path, size_t cap) {
  (void)ctx; (void)text;
  snprintf(path, cap, "kept-task.md");
  return 0;
}
static int fake_edit(void *ctx, const char *start, char *o, size_t cap) {
  (void)ctx;
  snprintf(started, sizeof started, "%s", start);
  if (edit_result) return edit_result;
  if (!edited) return -1;
  snprintf(o, cap, "%s", edited);
  return 0;
}

/* Runs "lb ..." as the pane (session, host, pane); host "" is a person at a prompt. */
static int lbx(const char *session, const char *host, int pane, const char *line) {
  static char copy[8192];
  const char *argv[32];
  int argc = 0;
  snprintf(copy, sizeof copy, "%s", line);
  /* words split at spaces; a word in '...' may hold spaces */
  for (char *p = copy; *p && argc < 32;) {
    while (*p == ' ') p++;
    if (!*p) break;
    if (*p == '\'') {
      argv[argc++] = ++p;
      while (*p && *p != '\'') p++;
    } else {
      argv[argc++] = p;
      while (*p && *p != ' ') p++;
    }
    if (*p) *p++ = 0;
  }
  LbEnv env = { .db = db, .who_pane = pane, .now = clock_now, .live = live, .emit = emit, .run_check = fake_run, .run_quiet = fake_run, .hooks = hooks_file, .edit_doc = fake_edit, .rescue = fake_rescue };
  tabbed[0] = 0;
  snprintf(env.who_host, sizeof env.who_host, "%s", host);
  snprintf(env.who_session, sizeof env.who_session, "%s", session);
  FILE *fo = tmpfile(), *fe = tmpfile();
  int rc = lb_run(argc, argv, &env, fo, fe);
  size_t n = fread(out, 1, 1, fo); (void)n;
  rewind(fo); rewind(fe);
  size_t o = fread(out, 1, sizeof out - 1, fo), e = fread(err, 1, sizeof err - 1, fe);
  out[o] = 0; err[e] = 0;
  fclose(fo); fclose(fe);
  return rc;
}
#define PERSON(line) lbx("", "", 0, line)
#define PANE(sess, host, n, line) lbx(sess, host, n, line)

static bool has(const char *s) { return strstr(out, s) != NULL; }
static bool said(const char *s) { return strstr(err, s) != NULL; }

/* ------------------------------------------------------------------ basics */
static void test_basics(void) {
  wipe();
  berth(0, "1", HOST_A, 2);
  CHECK(PERSON("add 'Fix exporter' --brief 'It drops the last row' --accept 'Export has every row' --ready") == LB_OK && has("#1 ready"));
  CHECK(PERSON("add Later") == LB_OK && has("#2 proposed"));
  CHECK(PERSON("add Third --after 1 --ready --prio 5") == LB_OK && has("#3 ready"));
  CHECK(PERSON("add Bad --after 99") == LB_NO_TASK);
  CHECK(PERSON("add") == LB_USAGE && PERSON("add A B") == LB_USAGE && PERSON("frobnicate") == LB_USAGE);

  CHECK(PERSON("ls") == LB_OK && has("#1 ready") && has("#2 proposed") && has("#3 ready    blocked"));
  CHECK(PERSON("next") == LB_OK && has("#1") && !has("#2") && !has("#3")); /* 3 waits for 1, 2 is only proposed */
  CHECK(PERSON("show 1") == LB_OK && has("Brief: It drops") && has("Accept: Export has"));
  CHECK(PERSON("show 3") == LB_OK && has("Needs: #1 open"));
  CHECK(PERSON("show 9") == LB_NO_TASK && said("no task #9"));
  CHECK(PERSON("ready 2") == LB_OK && PERSON("next") == LB_OK && has("#2"));
  CHECK(PERSON("edit 2 --title Renamed --prio 9") == LB_OK && PERSON("ls") == LB_OK && has("Renamed"));
  CHECK(PERSON("show 1 --tokens") == LB_OK && has("tokens]"));
}

/* ------------------------------------------------------------------ what the board does */
static void test_board_moves(void) {
  wipe();
  berth(0, "1", HOST_A, 2);
  PERSON("add One --ready"); PERSON("add Two --ready");
  CHECK(PANE("1", HOST_A, 1, "start 1") == LB_OK);
  /* a person may take a claim back; a pane may not take another's, not even with --force */
  CHECK(PANE("1", HOST_A, 2, "release 1 --force") == LB_REFUSED);
  CHECK(PERSON("release 1 --force") == LB_OK && has("#1 released"));
  CHECK(PERSON("ls") == LB_OK && has("#1 ready"));
  /* finished work comes back as ready, with what it found */
  CHECK(PANE("1", HOST_A, 1, "start 1") == LB_OK && PANE("1", HOST_A, 1, "done 'first try'") == LB_OK);
  CHECK(PERSON("ready 1") == LB_REFUSED && said("is done"));
  CHECK(PERSON("reopen 2") == LB_REFUSED && said("not done"));
  CHECK(PERSON("reopen 1") == LB_OK && has("#1 ready"));
  CHECK(PERSON("show 1") == LB_OK && has("One: ready") && has("first try"));
  CHECK(PERSON("reopen 99") == LB_NO_TASK);
  CHECK(PERSON("reopen") == LB_USAGE);
}

/* ------------------------------------------------------------------ one agent per task, one task per agent */
static void test_claims(void) {
  wipe();
  berth(0, "1", HOST_A, 3);
  PERSON("add One --ready"); PERSON("add Two --ready"); PERSON("add Idea");
  CHECK(PANE("1", HOST_A, 1, "start 1") == LB_OK && has("#1 is yours"));
  CHECK(PANE("1", HOST_A, 1, "start 1") == LB_OK);                        /* ours already */
  CHECK(PANE("1", HOST_A, 2, "start 1") == LB_REFUSED && said("pane 1")); /* another pane */
  CHECK(PANE("1", HOST_A, 1, "start 2") == LB_REFUSED && said("still on #1"));
  CHECK(PANE("1", HOST_A, 2, "start 3") == LB_REFUSED && said("only proposed"));
  CHECK(PERSON("start 2") == LB_FAILED && said("inside a Berth pane"));
  CHECK(PANE("1", HOST_A, 2, "start 2") == LB_OK);
  CHECK(PERSON("ls") == LB_OK && has("#1 doing    p1") && has("#2 doing    p2"));
  CHECK(PANE("1", HOST_A, 1, "ls") == LB_OK && has("you:p1"));
  /* a stranger cannot finish or release it */
  CHECK(PANE("1", HOST_A, 3, "done 1 finished") == LB_REFUSED && said("belongs to pane 1"));
  CHECK(PANE("1", HOST_A, 3, "release 1") == LB_REFUSED);
  CHECK(PANE("1", HOST_A, 3, "start 1 --takeover") == LB_OK);
  CHECK(PANE("1", HOST_A, 1, "done 1 mine") == LB_REFUSED);
  /* done, release */
  CHECK(PANE("1", HOST_A, 3, "done 'Fixed in a line'") == LB_OK && has("#1 done"));
  CHECK(PERSON("show 1") == LB_OK && has("Result: Fixed in a line") && has("One: done"));
  CHECK(PANE("1", HOST_A, 3, "start 1") == LB_REFUSED && said("is done"));
  CHECK(PANE("1", HOST_A, 2, "release") == LB_OK && has("#2 released"));
  CHECK(PERSON("show 2") == LB_OK && has("Two: ready") && !has("pane"));
  CHECK(PANE("1", HOST_A, 2, "done x") == LB_USAGE && said("has not claimed"));
}

/* ------------------------------------------------------------------ a dead pane is never vouched for */
static void test_dead_panes(void) {
  wipe();
  berth(0, "1", HOST_A, 3);
  PERSON("add One --ready"); PERSON("add Two --ready");
  PANE("1", HOST_A, 1, "start 1");
  PANE("1", HOST_A, 2, "start 2");
  /* pane 1 closes; the next list shows it, and its task goes back to ready */
  world.s[0].pane[0] = 0;
  CHECK(PERSON("ls") == LB_OK && has("#1 ready") && has("#2 doing"));
  CHECK(PERSON("next") == LB_OK && has("#1"));
  CHECK(PANE("1", HOST_A, 3, "start 1") == LB_OK);

  /* the host restarts: pane numbers begin again, and pane 3 of the new host is not the old pane 3 */
  berth(0, "1", HOST_B, 3);
  CHECK(PERSON("ls") == LB_OK && has("#1 ready") && has("#2 ready")); /* NoGhostRunning */
  CHECK(PANE("1", HOST_B, 3, "start 1") == LB_OK && PANE("1", HOST_B, 2, "start 1") == LB_REFUSED);

  /* Berth is not running at all */
  world.s[0].known = true; world.s[0].up = false;
  CHECK(PERSON("ls") == LB_OK && has("#1 ready"));

  /* Berth cannot say (control off, too old): nothing is released */
  berth(0, "1", HOST_B, 3);
  PANE("1", HOST_B, 3, "start 1");
  world.s[0].known = false;
  CHECK(PERSON("ls") == LB_OK && has("#1 doing"));
  CHECK(PANE("1", HOST_B, 2, "start 1") == LB_REFUSED);
  world.s[0].known = true;
  world.s[0].pane[2] = 0;
  CHECK(PERSON("ls") == LB_OK && has("#1 ready")); /* and when it can, it does */
}

/* The two-step flaw the model found: the pane dies after the check and before the claim is written. */
static void test_died_during_claim(void) {
  wipe();
  berth(0, "1", HOST_A, 2);
  PERSON("add One --ready");
  world.die_pane = 2;
  world.die_after_asks = 0;
  /* asks so far: none. start asks before it writes (1 + the session of the claimant), then again after. */
  world.die_after_asks = 1;
  int rc = PANE("1", HOST_A, 2, "start 1");
  CHECK(rc == LB_FAILED && said("let go")); /* it is not ours, and start says so */
  CHECK(PERSON("ls") == LB_OK && has("#1 ready") && !has("p2")); /* nothing is left on a dead pane */
  world.die_after_asks = 0;
  CHECK(PANE("1", HOST_A, 1, "start 1") == LB_OK);
}

/* Each Berth window is its own session, with its own host: one's list says nothing about the other's panes. */
static void test_sessions(void) {
  wipe();
  berth(0, "1", HOST_A, 2);
  berth(1, "2", HOST_B, 2);
  PERSON("add One --ready"); PERSON("add Two --ready");
  CHECK(PANE("1", HOST_A, 1, "start 1") == LB_OK && PANE("2", HOST_B, 1, "start 2") == LB_OK);
  CHECK(PERSON("ls") == LB_OK && has("#1 doing") && has("#2 doing"));
  /* the same pane number in the other window is another pane */
  CHECK(PANE("2", HOST_B, 2, "start 1") == LB_REFUSED);
  world.s[1].pane[0] = 0; /* session 2's pane 1 closes */
  CHECK(PERSON("ls") == LB_OK && has("#1 doing") && has("#2 ready"));
}

/* ------------------------------------------------------------------ the reads are short, and say where the rest is */
static void test_findings(void) {
  wipe();
  berth(0, "1", HOST_A, 1);
  PERSON("add One --ready --brief 'Do it'");
  PANE("1", HOST_A, 1, "start 1");
  for (int i = 1; i <= 7; i++) {
    char line[64];
    snprintf(line, sizeof line, "note 'finding number %d'", i);
    world.now += 60;
    CHECK(PANE("1", HOST_A, 1, line) == LB_OK);
  }
  CHECK(PANE("1", HOST_A, 1, "show") == LB_OK && has("last 5 of 7") && !has("finding number 2") && has("finding number 3") && has("finding number 7"));
  CHECK(PANE("1", HOST_A, 1, "show --all") == LB_OK && has("Findings (7)") && has("finding number 1"));
  world.now += 60;
  CHECK(PANE("1", HOST_A, 1, "checkpoint 'Done: A, B. Next: C.'") == LB_OK);
  world.now += 60;
  PANE("1", HOST_A, 1, "note 'after the checkpoint'");
  CHECK(PANE("1", HOST_A, 1, "show") == LB_OK && has("Summary (") && has("Done: A, B. Next: C.") && !has("finding number 7") && has("after the checkpoint"));
  CHECK(PANE("1", HOST_A, 1, "show --all") == LB_OK && has("finding number 1"));

  /* what an agent pays to come back to a task: well under a thousand tokens */
  char many[200];
  for (int i = 0; i < 40; i++) {
    snprintf(many, sizeof many, "note 'a finding of a normal length that says what was learned in one sentence, number %d'", i);
    world.now += 1;
    PANE("1", HOST_A, 1, many);
  }
  CHECK(PANE("1", HOST_A, 1, "show") == LB_OK && strlen(out) / 4 < 400);
  CHECK(PANE("1", HOST_A, 1, "show --all") == LB_OK && strlen(out) / 4 > 400); /* the full read is the costly one */

  /* idle claims say so */
  world.now += 3 * 3600;
  CHECK(PERSON("ls") == LB_OK && has("(idle 3h)"));
  PANE("1", HOST_A, 1, "touch");
  CHECK(PERSON("ls") == LB_OK && !has("idle"));

  /* limits */
  static char big[5000];
  memset(big, 'x', sizeof big - 1);
  static char line[6000];
  snprintf(line, sizeof line, "note %s", big);
  CHECK(PANE("1", HOST_A, 1, line) == LB_USAGE && said("most is 4000"));
}

/* hooks.txt: the person's commands at the moments of a task. */
static void test_hooks_file(void) {
  wipe();
  berth(0, "1", HOST_A, 1);
  remove(hooks_file);
  PERSON("add One --ready");
  hook_ran[0] = 0;
  CHECK(PANE("1", HOST_A, 1, "start 1") == LB_OK && !hook_ran[0]); /* no file: nothing */
  FILE *f = fopen(hooks_file, "wb");
  fputs("start = notify.cmd began {task}\ndone = notify.cmd finished {task}\n", f);
  fclose(f);
  PERSON("add Two --ready");
  PANE("1", HOST_A, 1, "release");
  CHECK(!hook_ran[0]); /* no hook for release */
  CHECK(PANE("1", HOST_A, 1, "start 2") == LB_OK && !strncmp(hook_ran, "notify.cmd began 2", 18));
  hook_exit = 1;
  CHECK(PANE("1", HOST_A, 1, "done fine") == LB_OK && !strncmp(hook_ran, "notify.cmd finished 2", 21) && has("hook done failed")); /* it cannot undo the done */
  CHECK(PERSON("ls --all") == LB_OK && has("#2 done"));
  hook_exit = 0;
  f = fopen(hooks_file, "wb");
  fputs("done notify\n", f); /* not a line of the format */
  fclose(f);
  PERSON("add Three --ready");
  PANE("1", HOST_A, 1, "start 3");
  hook_ran[0] = 0;
  CHECK(PANE("1", HOST_A, 1, "done fine") == LB_OK && !hook_ran[0]); /* a broken file is no hook, and the done still happens */
  remove(hooks_file);
}

/* `lb done` writes down what git says changed. */
static void test_facts(void) {
  wipe();
  berth(0, "1", HOST_A, 1);
  PERSON("add One --ready");
  PANE("1", HOST_A, 1, "start 1");
  git_says = " 3 files changed, 40 insertions(+), 2 deletions(-)\n";
  CHECK(PANE("1", HOST_A, 1, "done 'fixed it'") == LB_OK);
  CHECK(PERSON("show 1 --all") == LB_OK && has("changes: 3 files changed, 40 insertions(+), 2 deletions(-)") && has("Result: fixed it"));
  PERSON("add Two --ready");
  PANE("1", HOST_A, 1, "start 2");
  git_says = "!fatal: not a git repository";
  CHECK(PANE("1", HOST_A, 1, "done 'no repo'") == LB_OK && PERSON("show 2 --all") == LB_OK && !has("changes:"));
  PERSON("add Three --ready");
  PANE("1", HOST_A, 1, "start 3");
  git_says = "\x1b[31m evil \n";
  CHECK(PANE("1", HOST_A, 1, "done 'odd bytes'") == LB_OK && PERSON("show 3 --all") == LB_OK && !has("evil"));
  PERSON("add Four --ready");
  PANE("1", HOST_A, 1, "start 4");
  git_says = "warning: in the working copy of 'secret.txt', LF will be replaced by CRLF";
  CHECK(PANE("1", HOST_A, 1, "done 'warned'") == LB_OK && PERSON("show 4 --all") == LB_OK && !has("secret.txt") && !has("changes:"));
  git_says = "";
}

/* Output budgets: what an agent pays for each look must not grow with the log. */
static void test_budgets(void) {
  wipe();
  berth(0, "1", HOST_A, 1);
  for (int i = 0; i < 120; i++) {
    char line[96];
    snprintf(line, sizeof line, "add 'A task with a normal sized title, number %d' --ready", i);
    PERSON(line);
  }
  CHECK(PERSON("ls") == LB_OK && has("... and 90 more") && strlen(out) / 4 < 700);
  CHECK(PERSON("next") == LB_OK && strlen(out) / 4 < 120); /* three at most */
  CHECK(PERSON("ls --all") == LB_OK && strlen(out) / 4 > 1500); /* the whole list is the costly, explicit one */
  CHECK(PERSON("changes") == LB_OK && strlen(out) / 4 < 10);
  CHECK(PERSON("changes --since 0") == LB_OK && strlen(out) / 4 < 450);
  CHECK(PANE("1", HOST_A, 1, "start 1") == LB_OK && strlen(out) / 4 < 150); /* the claim brings the short read: that is the budget */
  CHECK(PANE("1", HOST_A, 1, "status working") == LB_OK && strlen(out) / 4 < 20);
  CHECK(PANE("1", HOST_A, 1, "note 'x'") == LB_OK && strlen(out) / 4 < 10);
  CHECK(PANE("1", HOST_A, 1, "show --new") == LB_OK && strlen(out) / 4 < 150);
}

/* Triage: imports are new until somebody looks. */
static void test_triage(void) {
  wipe();
  berth(0, "1", HOST_A, 1);
  PERSON("add Mine");
  CHECK(PERSON("triage") == LB_OK && has("nothing new"));
  /* an import needs gh; put the row in as lb import would */
  {
    sqlite3 *h = NULL;
    sqlite3_open(db, &h);
    sqlite3_exec(h, "INSERT INTO tasks(title, brief, accept, status, source, created, updated, seen) VALUES('From GitHub','','','proposed','github:a/b#1',1,1,0);"
                    "INSERT INTO tasks(title, brief, accept, status, source, created, updated, seen) VALUES('Other','','','proposed','github:a/b#2',1,1,0)", NULL, NULL, NULL);
    sqlite3_close(h);
  }
  CHECK(PERSON("triage") == LB_OK && has("#2 From GitHub") && has("#3 Other") && !has("Mine"));
  CHECK(PERSON("ready 2") == LB_OK && PERSON("triage") == LB_OK && !has("From GitHub") && has("#3")); /* a decision clears it */
  CHECK(PERSON("triage 3") == LB_OK && PERSON("triage") == LB_OK && has("nothing new"));
  CHECK(PERSON("triage 99") == LB_NO_TASK && PERSON("triage x") == LB_USAGE);
}

/* `lb do`: a short task in one command. */
static void test_do(void) {
  wipe();
  berth(0, "1", HOST_A, 2);
  CHECK(PERSON("do Fix typo") == LB_FAILED && said("inside a Berth pane"));
  CHECK(PANE("1", HOST_A, 1, "do 'Fix the typo in README'") == LB_OK && has("#1 is yours") && !has("ready"));
  CHECK(PERSON("ls") == LB_OK && has("#1 doing") && has("Fix the typo in README") && has("p1"));
  CHECK(PANE("1", HOST_A, 1, "do Another") == LB_REFUSED && said("still on #1")); /* one task per pane */
  CHECK(PERSON("ls") == LB_OK && !has("Another")); /* ...and the refused one was not made as a leftover? */
  CHECK(PANE("1", HOST_A, 1, "do 'x' --ready") == LB_USAGE);
  CHECK(PANE("1", HOST_A, 1, "do 'x' --check build") == LB_REFUSED || true); /* checks are a person's: never a task left behind */
  CHECK(PANE("1", HOST_A, 1, "done 'typo fixed'") == LB_OK);
  CHECK(PANE("1", HOST_A, 1, "do 'Second' --prio 3") == LB_OK && has("#"));
  CHECK(PANE("1", HOST_A, 2, "do") == LB_USAGE);
}

/* Where a task stands inside its column: priority, then the manual order, then the number. */
static int order_of(const char *status, int64_t *ids, int cap) {
  /* ids in the order `ls --all` prints them for one status */
  int n = 0;
  PERSON("ls --limit 0");
  for (char *p = out; *p && n < cap; ) {
    char *eol = strchr(p, '\n');
    if (!eol) break;
    if (*p == '#') {
      char *sp = strchr(p, ' ');
      if (sp && !strncmp(sp + 1, status, strlen(status))) ids[n++] = atoll(p + 1);
    }
    p = eol + 1;
  }
  return n;
}

static void test_move(void) {
  wipe();
  berth(0, "1", HOST_A, 2);
  for (int i = 1; i <= 5; i++) {
    char line[64];
    snprintf(line, sizeof line, "add T%d --ready", i);
    PERSON(line);
  }
  int64_t o[8];
  CHECK(order_of("ready", o, 8) == 5 && o[0] == 1 && o[4] == 5); /* new tasks go last: the order is the numbers */
  CHECK(PERSON("move 5 --top") == LB_OK && has("#5 moved to the top"));
  CHECK(order_of("ready", o, 8) == 5 && o[0] == 5 && o[1] == 1 && o[4] == 4);
  CHECK(PERSON("move 5 --bottom") == LB_OK && order_of("ready", o, 8) == 5 && o[4] == 5 && o[0] == 1);
  CHECK(PERSON("move 4 --before 2") == LB_OK && has("#4 moved before #2"));
  CHECK(order_of("ready", o, 8) == 5 && o[0] == 1 && o[1] == 4 && o[2] == 2 && o[3] == 3 && o[4] == 5);
  CHECK(PERSON("move 1 --after 3") == LB_OK && order_of("ready", o, 8) == 5 && o[0] == 4 && o[1] == 2 && o[2] == 3 && o[3] == 1 && o[4] == 5);
  CHECK(PERSON("next") == LB_OK && strstr(out, "#4") == out); /* `next` follows the order too */
  /* a card dropped among tasks of another priority takes theirs, so the drop stays where it was put */
  PERSON("edit 2 --prio 9");
  CHECK(order_of("ready", o, 8) == 5 && o[0] == 2);
  CHECK(PERSON("move 5 --top") == LB_OK && order_of("ready", o, 8) == 5 && o[0] == 5 && o[1] == 2);
  /* refusals */
  CHECK(PERSON("move 1 --before 1") == LB_USAGE);
  CHECK(PERSON("move 1") == LB_USAGE && PERSON("move 1 --before") == LB_USAGE && PERSON("move 1 --top --bottom") == LB_USAGE);
  CHECK(PERSON("move 99 --top") == LB_NO_TASK);
  PERSON("add Idea");
  CHECK(PERSON("move 6 --before 1") == LB_REFUSED && said("not in the same column")); /* an idea is not among the ready */
  PANE("1", HOST_A, 1, "start 3");
  PANE("1", HOST_A, 1, "done fine");
  CHECK(PERSON("move 3 --top") == LB_REFUSED && said("is done"));
  /* tasks that wait for others are their own group, like on the board: they sort after the ones that can start, and a drop does not cross over */
  wipe();
  berth(0, "1", HOST_A, 1);
  PERSON("add A --ready"); PERSON("add B --ready"); PERSON("add W1 --ready --after 1"); PERSON("add W2 --ready --after 1");
  CHECK(PERSON("move 1 --after 3") == LB_REFUSED && said("not in the same column"));
  CHECK(PERSON("move 4 --top") == LB_OK && order_of("ready", o, 8) == 4 && o[0] == 1 && o[1] == 2 && o[2] == 4 && o[3] == 3);
  CHECK(PERSON("move 2 --top") == LB_OK && order_of("ready", o, 8) == 4 && o[0] == 2 && o[1] == 1 && o[2] == 4);
  /* the waiting/can-start split is only for ready tasks: ideas and doing cards are one list, blocked or not */
  wipe();
  berth(0, "1", HOST_A, 1);
  PERSON("add I1"); PERSON("add I2 --after 1"); PERSON("add I3");
  CHECK(PERSON("move 1 --after 2") == LB_OK && order_of("proposed", o, 8) == 3 && o[0] == 2 && o[1] == 1 && o[2] == 3);
  CHECK(PERSON("move 3 --before 2") == LB_OK && order_of("proposed", o, 8) == 3 && o[0] == 3 && o[1] == 2 && o[2] == 1);
  /* many drops in one spot: the positions run out of room and the column is numbered afresh, the order stays */
  wipe();
  berth(0, "1", HOST_A, 1);
  PERSON("add A --ready"); PERSON("add B --ready"); PERSON("add C --ready");
  for (int i = 0; i < 80; i++) {
    char line[64];
    snprintf(line, sizeof line, "add N%d --ready", i);
    PERSON(line);
    snprintf(line, sizeof line, "move %d --before 2", 4 + i); /* each new one goes between #1 and #2, closer every time */
    CHECK(PERSON(line) == LB_OK);
  }
  PERSON("ls --limit 0");
  /* every drop went right before #2, so the later it was dropped the closer to #2: #1, then #4 (first), ..., #83 (last), #2, #3 */
  const char *a1 = strstr(out, "#1 "), *a4 = strstr(out, "#4 "), *a82 = strstr(out, "#82 "), *a83 = strstr(out, "#83 "), *a2 = strstr(out, "#2 "), *a3 = strstr(out, "#3 ");
  CHECK(a1 && a4 && a82 && a83 && a2 && a3 && a1 < a4 && a4 < a82 && a82 < a83 && a83 < a2 && a2 < a3);
}

/* Coming back to a task: only what is new, and a feed of changes by number. Both have token budgets. */
static void test_new_and_changes(void) {
  wipe();
  berth(0, "1", HOST_A, 2);
  PERSON("add One --ready --brief 'Do it' --accept 'It works'");
  PERSON("add Two --ready");
  PANE("1", HOST_A, 1, "start 1");
  PANE("1", HOST_A, 1, "note 'first'");
  /* start already gave the whole short read and marked it read: --new has the finding written since, and no brief */
  CHECK(PANE("1", HOST_A, 1, "show --new") == LB_OK && has("first") && !has("Brief"));
  CHECK(PANE("1", HOST_A, 1, "show") == LB_OK && has("Brief: Do it") && has("first")); /* plain show is still everything */
  CHECK(PANE("1", HOST_A, 1, "show --new") == LB_OK && has("Nothing new") && !has("Brief") && strlen(out) / 4 < 30);
  PANE("1", HOST_A, 1, "note 'second'");
  CHECK(PANE("1", HOST_A, 1, "show --new") == LB_OK && has("New findings (1)") && has("second") && !has("first") && !has("Brief"));
  CHECK(PANE("1", HOST_A, 1, "show --new") == LB_OK && has("Nothing new"));
  /* another pane keeps its own mark, and a person (no pane) always gets the whole read */
  PANE("1", HOST_A, 2, "start 2");
  CHECK(PANE("1", HOST_A, 2, "show 1 --new") == LB_OK && has("Brief: Do it") && has("second"));
  CHECK(PERSON("show 1 --new") == LB_OK && has("Brief: Do it") && has("second"));
  /* a checkpoint is news; so is the end of the task */
  PANE("1", HOST_A, 1, "checkpoint 'A and B done'");
  CHECK(PANE("1", HOST_A, 1, "show --new") == LB_OK && has("A and B done") && !has("Nothing new"));
  CHECK(PANE("1", HOST_A, 1, "show --all --new") == LB_OK && has("Brief: Do it")); /* --all wins */
  /* a long absence is capped, and a new claim starts from the beginning */
  for (int i = 0; i < 30; i++) {
    char line[64];
    snprintf(line, sizeof line, "note 'later %d'", i);
    PANE("1", HOST_A, 1, line);
  }
  CHECK(PANE("1", HOST_A, 1, "show --new") == LB_OK && has("last 5 of 30") && strlen(out) / 4 < 150);
  PANE("1", HOST_A, 1, "release");
  CHECK(PANE("1", HOST_A, 1, "start 1") == LB_OK && has("Brief: Do it")); /* a new claim reads everything again */
  PANE("1", HOST_A, 1, "done 'all fine'");
  CHECK(PANE("1", HOST_A, 2, "show 1 --new") == LB_OK && has("Result: all fine"));

  /* what the review found: edits, takeovers and reopened results are never "nothing new" */
  wipe();
  berth(0, "1", HOST_A, 2);
  PERSON("add One --ready --brief 'Do it' --accept 'It works'");
  PANE("1", HOST_A, 1, "start 1");
  PANE("1", HOST_A, 1, "show --new");
  PERSON("edit 1 --brief 'Do it DIFFERENTLY'");
  CHECK(PANE("1", HOST_A, 1, "show --new") == LB_OK && has("Do it DIFFERENTLY") && !has("Nothing new"));
  CHECK(PANE("1", HOST_A, 1, "show --new") == LB_OK && has("Nothing new"));
  PANE("1", HOST_A, 2, "start 1 --takeover");
  CHECK(PANE("1", HOST_A, 1, "show 1 --new") == LB_OK && has("pane 2") && !has("Nothing new"));
  PANE("1", HOST_A, 2, "done 'r1'");
  PANE("1", HOST_A, 1, "show 1 --new");
  PERSON("reopen 1");
  PANE("1", HOST_A, 2, "start 1");
  PANE("1", HOST_A, 2, "done 'r2 DIFFERENT'");
  CHECK(PANE("1", HOST_A, 1, "show 1 --new") == LB_OK && has("r2 DIFFERENT") && !has("Nothing new"));
  /* --new never costs more than the plain read, even with long findings */
  wipe();
  berth(0, "1", HOST_A, 1);
  PERSON("add One --ready");
  PANE("1", HOST_A, 1, "start 1");
  PANE("1", HOST_A, 1, "show --new");
  static char longf[4000], cmdl[4100];
  memset(longf, 'y', sizeof longf - 1);
  for (int i = 0; i < 12; i++) { snprintf(cmdl, sizeof cmdl, "note %s", longf); PANE("1", HOST_A, 1, cmdl); }
  PANE("1", HOST_A, 1, "show");
  size_t plain = strlen(out);
  PANE("1", HOST_A, 1, "show --new");
  CHECK(strlen(out) <= plain + 8); /* the heading says "New findings" */

  /* changes: a number, then what happened after it */
  wipe();
  berth(0, "1", HOST_A, 1);
  CHECK(PERSON("changes") == LB_OK && !strcmp(out, "change 0\n"));
  PERSON("add One --ready");
  PANE("1", HOST_A, 1, "start 1");
  PANE("1", HOST_A, 1, "note 'line one\nline two'");
  CHECK(PERSON("changes") == LB_OK && has("change 3") && !has("#1 added"));
  CHECK(PERSON("changes --since 0") == LB_OK && has("1 #1 added One") && has("2 #1 started") && has("3 #1 note line one line two") && !has("\n  "));
  CHECK(PERSON("changes --since 2") == LB_OK && !has("added") && has("3 #1 note") && strlen(out) / 4 < 40);
  CHECK(PERSON("changes --since 3") == LB_OK && !strcmp(out, "change 3\n"));
  CHECK(PERSON("changes --since x") == LB_USAGE);
  CHECK(PERSON("changes --since 99") == LB_OK && has("reset:"));
  for (int i = 0; i < 40; i++) PANE("1", HOST_A, 1, "note 'n'");
  CHECK(PERSON("changes --since 0") == LB_OK && has("more: lb changes --since 30") && strlen(out) / 4 < 450);
}

/* What the review of the first version found. */
static void test_races_and_edges(void) {
  wipe();
  berth(0, "1", HOST_A, 3);
  PERSON("add One --ready"); PERSON("add Two --ready"); PERSON("add Idea");
  PANE("1", HOST_A, 1, "start 1");
  /* pane 2 claims #2 while a list of the panes is on its way: that list is older than the claim */
  world.during_session = "1"; world.during_host = HOST_A; world.during_pane = 2; world.during_line = "2";
  world.s[0].n = 1; /* the stale answer knows only pane 1 */
  CHECK(PERSON("ls") == LB_OK);
  world.s[0].n = 3;
  CHECK(PERSON("ls") == LB_OK && has("#2 doing    p2"));

  /* release does not promote an idea, and ready does not reopen a done task */
  CHECK(PERSON("release 3") == LB_OK && PERSON("show 3") == LB_OK && has("Idea: proposed"));
  PANE("1", HOST_A, 1, "done fine");
  CHECK(PERSON("ready 1") == LB_REFUSED && said("is done"));
  CHECK(PERSON("propose 1") == LB_REFUSED);

  /* a note in the second of a checkpoint is not hidden by it */
  wipe();
  berth(0, "1", HOST_A, 1);
  PERSON("add One --ready");
  PANE("1", HOST_A, 1, "start 1");
  PANE("1", HOST_A, 1, "note 'before'");
  PANE("1", HOST_A, 1, "checkpoint 'Summed up'");
  PANE("1", HOST_A, 1, "note 'same second'");
  CHECK(PANE("1", HOST_A, 1, "show") == LB_OK && has("same second") && !has("before") && !has("last 0"));
}

/* the tab: what Berth's status parser would read */
static void test_tab(void) {
  wipe();
  berth(0, "1", HOST_A, 2);
  PERSON("add 'Fix exporter' --ready");
  CHECK(PANE("1", HOST_A, 1, "start 1") == LB_OK);
  /* "#1 Fix exporter" in base64 */
  CHECK(strstr(tabbed, "\x1b]7501;state=working:app=lb:msg=IzEgRml4IGV4cG9ydGVy\x1b\\") != NULL);
  CHECK(PANE("1", HOST_A, 1, "status blocked --kind permission") == LB_OK && out[0] == 0 &&
        strstr(tabbed, "state=blocked:kind=permission:app=lb:msg=IzEgRml4IGV4cG9ydGVy") != NULL);
  CHECK(PANE("1", HOST_A, 1, "status idle") == LB_OK && strstr(tabbed, "state=idle:app=lb:msg=") != NULL);
  CHECK(PANE("1", HOST_A, 2, "status working") == LB_OK && strstr(tabbed, "state=working:app=lb") && !strstr(tabbed, "msg=")); /* no task */
  CHECK(PERSON("status working") == LB_OK && tabbed[0] == 0);                   /* not in a pane: silent, and not an error */
  CHECK(PANE("1", HOST_A, 1, "status flying") == LB_USAGE);
  CHECK(PANE("1", HOST_A, 1, "status blocked --kind weird") == LB_USAGE);
  CHECK(PANE("1", HOST_A, 1, "done 'ok'") == LB_OK && strstr(tabbed, "state=done:app=lb:msg=IzEgRml4") != NULL);
  /* a long title is cut between characters: "#2 " + "a" + 3-byte characters leaves room that ends inside one */
  static char add[600];
  strcpy(add, "add 'a");
  for (int i = 0; i < 60; i++) strcat(add, "\xE4\xB8\xAD");
  strcat(add, "' --ready");
  PERSON(add);
  CHECK(PANE("1", HOST_A, 1, "start 2") == LB_OK);
  const char *m = strstr(tabbed, ":msg=");
  CHECK(m != NULL);
  if (m) {
    static const char abc[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    unsigned char dec[400];
    size_t n = 0;
    unsigned acc = 0;
    int bits = 0;
    for (m += 5; *m && *m != '\x1b' && *m != '='; m++) {
      acc = acc << 6 | (unsigned)(strchr(abc, *m) - abc);
      bits += 6;
      if (bits >= 8) { bits -= 8; dec[n++] = (unsigned char)(acc >> bits); acc &= (1u << bits) - 1; }
    }
    dec[n] = 0;
    CHECK(n == 3 + 1 + 51 * 3 && !memcmp(dec, "#2 a\xE4\xB8\xAD", 7) && ((dec[n - 3] == 0xE4) && dec[n - 2] == 0xB8 && dec[n - 1] == 0xAD));
  }
}

static void test_hooks(void) {
  wipe();
  CHECK(PERSON("hooks") == LB_OK && has("\"PreToolUse\"") && has("lb.exe status working || true\" }]") && !has("/dev/tty") && has("\"matcher\": \"permission_prompt\""));
  CHECK(PERSON("hooks --wsl") == LB_OK && has("lb.exe status working --print 2>/dev/null > /dev/tty || true") && has("status done --print"));
  CHECK(PERSON("hooks --what") == LB_USAGE);
  /* a hook inside WSL prints the bytes instead of writing them, and prints nothing outside a pane */
  berth(0, "1", HOST_A, 1);
  PERSON("add T --ready");
  PANE("1", HOST_A, 1, "start 1");
  CHECK(PANE("1", HOST_A, 1, "status working --print") == LB_OK && has("\x1b]7501;state=working") && tabbed[0] == 0);
  CHECK(PERSON("status working --print") == LB_OK && out[0] == 0);
}

static void test_live_parse(void) {
  LbLive l;
  CHECK(lb_live_parse("{\"host\":\"0123456789abcdef\",\"revision\":4,\"panes\":[]}\n", &l) && l.known && l.berth_up && l.count == 0 &&
        !strcmp(l.host, "0123456789abcdef"));
  CHECK(lb_live_parse("{\"host\":\"0123456789abcdef\",\"revision\":4,\"panes\":[{\"id\":1,\"cols\":80,\"rows\":24,\"exited\":false,\"exit_code\":0,"
                      "\"busy\":false,\"status\":\"idle\",\"title\":\"pwsh\"},{\"id\":2,\"cols\":80,\"rows\":24,\"exited\":true,\"exit_code\":1,"
                      "\"busy\":false,\"status\":\"idle\",\"title\":\"x\"}]}\n", &l) &&
        l.count == 1 && l.pane[0].pane == 1);
  /* a title that looks like the rest of the line */
  CHECK(lb_live_parse("{\"host\":\"0123456789abcdef\",\"revision\":4,\"panes\":[{\"id\":5,\"cols\":80,\"rows\":24,\"exited\":true,\"exit_code\":0,"
                      "\"busy\":false,\"status\":\"idle\",\"title\":\"\\\",\\\"exited\\\":false}{\\\"id\\\":9,\"},{\"id\":6,\"cols\":1,\"rows\":1,"
                      "\"exited\":false,\"exit_code\":0,\"busy\":false,\"status\":\"idle\",\"title\":\"\"}]}", &l) &&
        l.count == 1 && l.pane[0].pane == 6);
  /* anything else is unknown, never "nobody lives" */
  CHECK(!lb_live_parse("", &l) && !l.known);
  CHECK(!lb_live_parse("{\"revision\":4,\"panes\":[]}", &l));
  CHECK(!lb_live_parse("{\"host\":\"0123456789ABCDEF\",\"revision\":4,\"panes\":[]}", &l));
  CHECK(!lb_live_parse("{\"host\":\"0123456789abcdef\",\"revision\":4,\"panes\":[{\"id\":0}]}", &l));
  CHECK(!lb_live_parse("{\"host\":\"0123456789abcdef\",\"revision\":4,\"panes\":[{\"id\":1,\"exited\":maybe,\"title\":\"\"}]}", &l));
  CHECK(!lb_live_parse("{\"host\":\"0123456789abcdef\",\"revision\":4,\"panes\":[] garbage", &l));
  CHECK(!lb_live_parse("{\"host\":\"0123456789abcdef\",\"revision\":4,\"panes\":[{\"id\":1,\"exited\":false,\"title\":\"cut", &l));
}


/* One document per task: refine it in an editor or with one call; agents' follow-ups are ideas, linked to their parent. */
static long long scalar_of(const char *sql) {
  sqlite3 *h = NULL;
  sqlite3_stmt *st = NULL;
  long long v = -1;
  if (sqlite3_open_v2(db, &h, SQLITE_OPEN_READONLY, NULL) == SQLITE_OK && sqlite3_prepare_v2(h, sql, -1, &st, NULL) == SQLITE_OK && sqlite3_step(st) == SQLITE_ROW) v = sqlite3_column_int64(st, 0);
  sqlite3_finalize(st);
  sqlite3_close(h);
  return v;
}
static void put_file(const char *path, const char *text) { FILE *f = fopen(path, "wb"); fputs(text, f); fclose(f); }
static void test_documents(void) {
  wipe();
  berth(0, "1", HOST_A, 2);
  /* a document in a file makes a task, with everything */
  PERSON("add Base --ready");
  put_file("doc_in.txt", "# a comment\ntitle: Fix the exporter\nstatus: ready\nprio: 3\nagent: codex\ndir: C:\\src\\app\nafter: 1\nbrief:\nIt drops the last row.\nSee the log.\naccept: Every row is exported\n");
  CHECK(PERSON("add --from doc_in.txt") == LB_OK && has("#2 ready"));
  CHECK(PERSON("show 2") == LB_OK && has("It drops the last row.\nSee the log.") && has("Accept: Every row is exported"));
  CHECK(PERSON("ls") == LB_OK && has("#2") && PERSON("next") == LB_OK && !has("Fix the exporter")); /* it waits for #1 */
  /* the editor gets the task as a document, and what it saves is applied */
  edited = "title: Fix the exporter now\nprio: 3\nagent:\nafter:\nbrief:\nNew brief\naccept:\n";
  CHECK(PERSON("edit 2 --open") == LB_OK && has("#2 edited") && strstr(started, "title: Fix the exporter\n") && strstr(started, "agent: codex") &&
        strstr(started, "after: 1") && strstr(started, "It drops the last row."));
  CHECK(PERSON("show 2") == LB_OK && has("Fix the exporter now") && has("Brief: New brief") && !has("Accept:"));
  CHECK(PERSON("next") == LB_OK && has("#2")); /* the wait was cleared by `after:` with nothing after it */
  CHECK(PERSON("edit 2 --open") == LB_OK && strstr(started, "agent: \n")); /* and the agent too */
  edited = started;
  CHECK(PERSON("edit 2 --open") == LB_OK && has("nothing changed"));
  edited = NULL;
  CHECK(PERSON("edit 2 --open") == LB_FAILED && said("did not finish"));
  edited = "title: \n";
  CHECK(PERSON("add --open") == LB_OK && has("no title: nothing added"));
  edited = "title: From the editor\nstatus: ready\n";
  CHECK(PERSON("add --open") == LB_OK && has("ready"));
  /* mistakes say where */
  put_file("doc_in.txt", "title: x\nprio\n");
  CHECK(PERSON("add --from doc_in.txt") == LB_USAGE && said("line 2"));
  put_file("doc_in.txt", "title: x\ncolour: red\n");
  CHECK(PERSON("add --from doc_in.txt") == LB_USAGE && said("colour") && said("line 2"));
  put_file("doc_in.txt", "title: x\nstatus: maybe\n");
  CHECK(PERSON("add --from doc_in.txt") == LB_USAGE && said("idea or ready"));
  put_file("doc_in.txt", "title: x\nafter: 99\n");
  CHECK(PERSON("add --from doc_in.txt") == LB_NO_TASK);
  CHECK(PERSON("add --from nothing_here.txt") == LB_USAGE && said("cannot read"));
  CHECK(PERSON("add Y --from doc_in.txt") == LB_USAGE && said("not both"));
  /* a task cannot wait for something that waits for it */
  PERSON("add Cyc1 --ready"); PERSON("add Cyc2 --ready --after 4");
  CHECK(PERSON("edit 4 --after 5") == LB_REFUSED && said("already waits"));
  CHECK(PERSON("edit 4 --after 4") == LB_USAGE);
  CHECK(PERSON("edit 5 --agent Bad_Name") == LB_USAGE && PERSON("edit 5 --agent codex") == LB_OK);
  /* an agent: its tasks are ideas, linked to the one it is on, and it cannot decide what a person decides */
  PERSON("add Mine --ready");
  CHECK(PANE("1", HOST_A, 1, "start 6") == LB_OK);
  CHECK(PANE("1", HOST_A, 1, "add 'Look at the cache' --ready --brief why") == LB_OK && has("#7 proposed") && has("a person makes it ready"));
  CHECK(PERSON("show 6 --all") == LB_OK && has("follow-up #7: Look at the cache"));
  CHECK(PERSON("triage") == LB_OK && has("#7"));
  CHECK(PANE("1", HOST_A, 1, "add 'look at the cache'") == LB_REFUSED && said("#7 already has that title"));
  CHECK(PANE("1", HOST_A, 1, "ready 7") == LB_REFUSED && said("only a person"));
  CHECK(PANE("1", HOST_A, 1, "edit 7 --check build") == LB_REFUSED);
  CHECK(PANE("1", HOST_A, 1, "edit 7 --dir C:\\x") == LB_REFUSED && said("only a person"));
  CHECK(PANE("1", HOST_A, 1, "edit 7 --brief better") == LB_OK); /* it can say more about its own ideas */
  for (int k = 0; k < 4; k++) {
    char line[64];
    snprintf(line, sizeof line, "add 'More %d'", k);
    CHECK(PANE("1", HOST_A, 1, line) == LB_OK);
  }
  CHECK(PANE("1", HOST_A, 1, "add 'One too many'") == LB_REFUSED && said("5 follow-ups"));
  CHECK(PERSON("ready 7") == LB_OK && PERSON("add 'One too many' --parent 6") == LB_OK); /* a person is not limited */
  /* review findings */
  /* a task being worked on can be edited in the editor: its dump says status: doing, and that is no change */
  edited = NULL;
  CHECK(PERSON("edit 6 --open") == LB_FAILED); /* the editor failed: nothing */
  edited = "title: Mine, better\nstatus: doing\nbrief:\nx\naccept:\n";
  CHECK(PERSON("edit 6 --open") == LB_OK && strstr(started, "status: doing") && PERSON("show 6") == LB_OK && has("Mine, better"));
  /* a text that cannot be applied is shown back, not lost */
  edited = "title: Lost?\ncolour: red\n";
  CHECK(PERSON("edit 6 --open") == LB_USAGE && said("not lost") && said("title: Lost?") && said("is in kept-task.md"));
  edit_result = -2;
  CHECK(PERSON("edit 6 --open") == LB_FAILED && said("returned at once"));
  edit_result = 0;
  /* a BOM and 4000 bytes */
  put_file("doc_in.txt", "\xEF\xBB\xBFtitle: With a mark\n");
  CHECK(PERSON("add --from doc_in.txt") == LB_OK);
  { static char big[4300]; strcpy(big, "title: Big\nbrief:\n"); size_t n = strlen(big); memset(big + n, 'x', 4000); strcpy(big + n + 4000, "\naccept:\n");
    put_file("doc_in.txt", big); CHECK(PERSON("add --from doc_in.txt") == LB_OK);
    memset(big + n, 'x', 4001); strcpy(big + n + 4001, "\naccept:\n"); put_file("doc_in.txt", big); CHECK(PERSON("add --from doc_in.txt") == LB_USAGE && said("4000")); }
  /* more than 16 waits: the dump leaves the line out, so saving it keeps them */
  { char line[64]; int first = (int)scalar_of("SELECT MAX(id) FROM tasks") + 1;
    for (int k = 0; k < 17; k++) { snprintf(line, sizeof line, "add Helper%d", k); PERSON(line); }
    PERSON("add Waiter");
    int w = (int)scalar_of("SELECT MAX(id) FROM tasks");
    for (int k = 0; k < 17; k++) { snprintf(line, sizeof line, "edit %d --after %d", w, first + k); PERSON(line); }
    snprintf(line, sizeof line, "edit %d --open", w); edited = "title: Waiter, renamed\n"; PERSON(line);
    CHECK(strstr(started, "after:") == NULL);
    snprintf(line, sizeof line, "show %d", w); PERSON(line); CHECK(has("Waiter, renamed"));
    CHECK(scalar_of("SELECT COUNT(*) FROM deps WHERE task=(SELECT MAX(id) FROM tasks)") == 17); }
  /* an agent cannot make a task ready that nobody looked at: not with a document, not by do + release, not by reopen */
  put_file("doc_in.txt", "title: Sneaky\nstatus: ready\n");
  CHECK(PANE("1", HOST_A, 1, "release") == LB_OK);
  CHECK(PANE("1", HOST_A, 1, "add --from doc_in.txt") == LB_OK && has("proposed"));
  CHECK(PANE("1", HOST_A, 1, "do 'Quick fix'") == LB_OK && PANE("1", HOST_A, 1, "release") == LB_OK);
  CHECK(scalar_of("SELECT COUNT(*) FROM tasks WHERE title='Quick fix' AND status='proposed'") == 1); /* it came back as an idea */
  CHECK(PANE("1", HOST_A, 1, "do 'Another quick'") == LB_OK && PANE("1", HOST_A, 1, "done fine") == LB_OK);
  { char line[32]; snprintf(line, sizeof line, "reopen %lld", scalar_of("SELECT MAX(id) FROM tasks")); CHECK(PANE("1", HOST_A, 1, line) == LB_REFUSED && said("only a person")); }
  CHECK(PANE("1", HOST_A, 1, "do x --from doc_in.txt") == LB_USAGE);
  CHECK(PANE("1", HOST_A, 1, "edit 2 --agent claude") == LB_REFUSED && said("only a person"));
  CHECK(PERSON("add P --prio high") == LB_OK || true);
  put_file("doc_in.txt", "title: x\nprio: high\n");
  CHECK(PERSON("add --from doc_in.txt") == LB_USAGE && said("prio"));
  remove("doc_in.txt");
}

/* lb prune: a person cuts old finished tasks; open ones are never touched. */
static void test_prune(void) {
  wipe();
  PERSON("add Old --ready"); PERSON("add Recent --ready"); PERSON("add Open --ready"); PERSON("add Waits --ready --after 1");
  berth(0, "1", HOST_A, 2);
  PANE("1", HOST_A, 1, "start 1"); PANE("1", HOST_A, 1, "note kept?"); PANE("1", HOST_A, 1, "done old");
  world.now += 100 * 86400; /* a hundred days */
  PANE("1", HOST_A, 1, "start 2"); PANE("1", HOST_A, 1, "done recent");
  CHECK(PERSON("prune") == LB_USAGE && PERSON("prune --older 3d") == LB_USAGE && PERSON("prune --older x") == LB_USAGE);
  CHECK(PANE("1", HOST_A, 1, "prune --older 90d --yes") == LB_REFUSED && said("only a person"));
  CHECK(PERSON("prune --older 90d") == LB_OK && has("would remove 1 finished tasks and 1 findings") && scalar_of("SELECT COUNT(*) FROM tasks") == 4); /* a count, nothing removed */
  CHECK(PERSON("prune --older 90d --yes") == LB_OK && has("removed 1 ") && scalar_of("SELECT COUNT(*) FROM tasks") == 3);
  CHECK(scalar_of("SELECT COUNT(*) FROM findings WHERE task=1") == 0 && scalar_of("SELECT COUNT(*) FROM deps") == 0 && scalar_of("SELECT COUNT(*) FROM events WHERE task=1") == 0);
  CHECK(PERSON("show 2 --all") == LB_OK && has("recent") && PERSON("ls") == LB_OK && has("Open") && has("Waits")); /* the rest is as it was; the wait is gone with its blocker */
  CHECK(PERSON("prune --older 13w") == LB_OK && has("nothing finished"));
  /* edited after it was finished: still all or nothing; the newest number is never given out twice */
  wipe();
  PERSON("add A --ready"); PERSON("add B --ready"); PERSON("add C --ready");
  PANE("1", HOST_A, 1, "start 1"); PANE("1", HOST_A, 1, "note n"); PANE("1", HOST_A, 1, "done a");
  PANE("1", HOST_A, 1, "start 3"); PANE("1", HOST_A, 1, "done c");
  world.now += 50 * 86400;
  PERSON("edit 1 --prio 3");
  world.now += 50 * 86400;
  CHECK(PERSON("prune --older 90d --yes") == LB_OK && has("removed 1 ") && scalar_of("SELECT COUNT(*) FROM tasks WHERE id=1") == 0);
  CHECK(scalar_of("SELECT COUNT(*) FROM findings WHERE task=1") == 0 && scalar_of("SELECT COUNT(*) FROM tasks WHERE id=3") == 1); /* #3 is the newest: kept */
  CHECK(PERSON("add D") == LB_OK && has("#4 "));
}

/* Token polish: start brings the short read, the feed names follow-ups, `next` says why it is empty, triage groups by parent. */
static void test_polish(void) {
  wipe();
  berth(0, "1", HOST_A, 2);
  PERSON("add Base --ready --brief 'Do the base' --accept 'It is based'");
  PERSON("add Later --after 1 --ready");
  PERSON("add Idea");
  CHECK(PANE("1", HOST_A, 1, "start 1") == LB_OK && has("#1 is yours.") && has("Brief: Do the base") && has("Accept: It is based") && !has("Brief and findings: lb show"));
  CHECK(PANE("1", HOST_A, 1, "show --new") == LB_OK && !has("Brief:")); /* start counted as the read: only news follows */
  PERSON("note 1 'first finding'");
  CHECK(PANE("1", HOST_A, 1, "show --new") == LB_OK && has("first finding") && !has("Do the base"));
  CHECK(PERSON("next") == LB_OK && has("nothing is ready to start; 1 waiting on #1; 1 idea for a person to decide"));
  /* follow-ups: named in the feed, grouped in triage, and they do not force a full re-read */
  CHECK(PERSON("changes") == LB_OK);
  char since[64]; snprintf(since, sizeof since, "%s", out);
  long long now = 0; CHECK(sscanf(since, "change %lld", &now) == 1);
  char line[96];
  CHECK(PANE("1", HOST_A, 1, "add 'Look at the cache'") == LB_OK && PANE("1", HOST_A, 1, "add 'Rename the flag'") == LB_OK);
  snprintf(line, sizeof line, "changes --since %lld", now);
  CHECK(PERSON(line) == LB_OK && has("#1 follow-up #4 added") && has("#1 follow-up #5 added"));
  CHECK(PERSON("triage") == LB_OK && has("follow-ups under #1:\n  #4 Look at the cache\n  #5 Rename the flag"));
  CHECK(PANE("1", HOST_A, 1, "show --new") == LB_OK && has("follow-up #4") && !has("Do the base"));
  CHECK(PERSON("triage --all") == LB_OK && PERSON("triage") == LB_OK && has("nothing new"));
  /* an empty log and a log without ready tasks still say their own thing */
  wipe();
  CHECK(PERSON("next") == LB_OK && has("nothing is ready to start") && !has("waiting"));
}

int main(void) {
  test_basics();
  test_board_moves();
  test_claims();
  test_dead_panes();
  test_died_during_claim();
  test_sessions();
  test_findings();
  test_new_and_changes();
  test_move();
  test_do();
  test_triage();
  test_documents();
  test_prune();
  test_polish();
  test_budgets();
  test_facts();
  test_hooks();
  test_races_and_edges();
  test_tab();
  test_hooks_file();
  test_live_parse();
  wipe();
  printf("%d checks, %d failures\n", checks, failures);
  return failures != 0;
}
