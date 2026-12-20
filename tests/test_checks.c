/* test_checks.c - checks.txt, `lb check`, `lb done` running checks first, who may name checks, and the board's view of them. */
#include "../src/agents.h"
#include "../src/board.h"
#include "../src/boardcols.h"
#include "../src/lb.h"
#include "../vendor/sqlite/sqlite3.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

static int checks, failures;
#define CHECK(x) do { checks++; if (!(x)) { failures++; printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #x); } } while (0)

static const char *db = "test-checks.db", *file = "test-checks.txt";
static char ran[8][160];
static int nran, exit_for_build, exit_for_tests;
static const char *said = "";
static int run_check(void *ctx, const char *const *argv, int argc, char *out, size_t cap, unsigned timeout_s) {
  (void)ctx; (void)timeout_s;
  if (!strcmp(argv[0], "git")) return -1; /* the facts `done` writes down are not a check */
  if (nran < 8) snprintf(ran[nran], sizeof ran[0], "%s %s", argv[0], argc > 1 ? argv[1] : "");
  nran++;
  snprintf(out, cap, "%s", said);
  if (!strcmp(argv[0], "build")) return exit_for_build;
  if (!strcmp(argv[0], "tests")) return exit_for_tests;
  return 0;
}

static char out[8192], err[8192];
/* who: 0 a person, 1 a pane */
static int lbx(const char *line, int who, bool with_runner) {
  static char buf[1024];
  snprintf(buf, sizeof buf, "%s", line);
  const char *argv[16];
  int argc = 0;
  for (char *p = strtok(buf, " "); p && argc < 16; p = strtok(NULL, " ")) {
    if (*p == '_') { p[0] = 0; } /* "_" stands for an empty argument */
    argv[argc++] = p;
  }
  LbEnv env = { .db = db, .checks = file, .run_check = with_runner ? run_check : NULL };
  if (who) {
    snprintf(env.who_host, sizeof env.who_host, "0123456789abcdef");
    snprintf(env.who_session, sizeof env.who_session, "1");
    env.who_pane = 1;
  }
  FILE *fo = tmpfile(), *fe = tmpfile();
  int rc = lb_run(argc, argv, &env, fo, fe);
  rewind(fo); rewind(fe);
  size_t o = fread(out, 1, sizeof out - 1, fo), e = fread(err, 1, sizeof err - 1, fe);
  out[o] = 0; err[e] = 0;
  fclose(fo); fclose(fe);
  return rc;
}
#define PERSON(l) lbx(l, 0, true)
#define PANE(l) lbx(l, 1, true)

static void wipe(void) {
  char f[64];
  remove(db);
  snprintf(f, sizeof f, "%s-wal", db); remove(f);
  snprintf(f, sizeof f, "%s-shm", db); remove(f);
}
static void write_file(const char *text) { FILE *f = fopen(file, "wb"); fputs(text, f); fclose(f); }

static void test_flow(void) {
  wipe();
  write_file("build = build --all\ntests = tests -q\ndefault = build tests\n");
  PERSON("add One --ready");
  PERSON("add Two --ready");
  CHECK(PANE("start 1") == LB_OK);
  /* the default checks run before done, in order; a pass is a finding and the task is done */
  nran = 0; exit_for_build = 0; exit_for_tests = 0; said = "ok";
  CHECK(PANE("done fixed") == LB_OK && strstr(out, "checks passed: build, tests") && strstr(out, "#1 done") && nran == 2);
  CHECK(!strcmp(ran[0], "build --all") && !strcmp(ran[1], "tests -q"));
  CHECK(PERSON("show 1 --all") == LB_OK && strstr(out, "checks passed: build, tests"));
  /* a failing check refuses, says what it printed, stops at the first, and leaves the task claimed */
  CHECK(PANE("start 2") == LB_OK);
  nran = 0; exit_for_build = 3; said = "error C2065: x undeclared\nbuild FAILED";
  CHECK(PANE("done finished") == LB_REFUSED && nran == 1 && strstr(err, "check build failed (exit 3)") && strstr(err, "build FAILED"));
  CHECK(PERSON("show 2") == LB_OK && strstr(out, "doing") && strstr(out, "check build failed (exit 3)"));
  /* fixed: done works again */
  exit_for_build = 0; said = "";
  CHECK(PANE("done finished") == LB_OK && strstr(out, "#2 done"));
  /* a check that cannot run is a failure, not a pass */
  PERSON("add Three --ready");
  CHECK(PANE("start 3") == LB_OK);
  exit_for_tests = -1; said = "no such program";
  CHECK(PANE("done x") == LB_REFUSED && strstr(err, "could not run"));
  exit_for_tests = 0;
  /* a person can finish without them; a pane cannot say --no-check */
  nran = 0;
  CHECK(PANE("done x --no-check") == LB_USAGE && nran == 0); /* a pane does not get the flag: it is just a stray word */
  CHECK(PERSON("release 3 --force") == LB_OK);
  CHECK(PERSON("done 3 by_hand --no-check") == LB_OK && nran == 0 && strstr(out, "#3 done"));
  /* another pane's task: nothing is run, nothing is written */
  PERSON("add Five --ready");
  PANE("start 4");
  nran = 0;
  CHECK(lbx("done x", 1, true) == LB_OK && nran == 2); /* ours: runs */
  PERSON("add Six --ready");
  PERSON("add Seven --ready");
  PANE("start 6");
  nran = 0;
  {
    LbEnv other = { .db = db, .checks = file, .run_check = run_check };
    snprintf(other.who_host, sizeof other.who_host, "0123456789abcdef");
    snprintf(other.who_session, sizeof other.who_session, "1");
    other.who_pane = 2;
    const char *done6[] = { "done", "6", "x" }, *check6[] = { "check", "6" };
    FILE *fo = tmpfile(), *fe = tmpfile();
    CHECK(lb_run(3, done6, &other, fo, fe) == LB_REFUSED && nran == 0);
    CHECK(lb_run(2, check6, &other, fo, fe) == LB_REFUSED && nran == 0);
    fclose(fo); fclose(fe);
  }
  CHECK(PERSON("show 6 --all") == LB_OK && !strstr(out, "checks passed")); /* no result written for it */
  PANE("release");
  /* no runner, but checks wanted: refuse rather than finish unchecked */
  PERSON("add Four --ready");
  PANE("start 7");
  CHECK(lbx("done 7 x", 1, false) == LB_FAILED && strstr(err, "cannot run checks"));
}

static void test_naming(void) {
  wipe();
  write_file("build = build\ntests = tests\n"); /* no default */
  CHECK(PERSON("add One --ready") == LB_OK);
  nran = 0;
  CHECK(PANE("start 1") == LB_OK && PANE("done x") == LB_OK && nran == 0); /* nothing named, nothing default: nothing run */
  PERSON("add Two --ready --check tests");
  PERSON("add Three --ready");
  CHECK(PERSON("show 2") == LB_OK);
  CHECK(PANE("start 2") == LB_OK);
  nran = 0;
  CHECK(PANE("done y") == LB_OK && nran == 1 && !strcmp(ran[0], "tests "));
  /* names must exist, and only a person sets them */
  CHECK(PERSON("add Bad --check nonsense") == LB_USAGE && strstr(err, "not in checks.txt"));
  CHECK(PERSON("add Bad --check default") == LB_USAGE);
  CHECK(PANE("add Sneaky --check build") == LB_REFUSED && strstr(err, "only a person"));
  CHECK(PERSON("edit 3 --check build,tests") == LB_OK);
  CHECK(PANE("edit 3 --check build") == LB_REFUSED);
  CHECK(PANE("edit 3 --check _") == LB_REFUSED && strstr(err, "only a person")); /* an agent cannot take its checks away */
  CHECK(PERSON("edit 3 --check _") == LB_OK);
  CHECK(PERSON("edit 3 --check build,ghost") == LB_USAGE);
  /* lb check runs them without finishing */
  PERSON("edit 3 --check build");
  nran = 0; exit_for_build = 0;
  CHECK(PERSON("check 3") == LB_OK && strstr(out, "checks passed: build") && nran == 1);
  exit_for_build = 1; said = "boom";
  CHECK(PERSON("check 3") == LB_REFUSED && strstr(err, "boom"));
  CHECK(PERSON("check 2") == LB_OK); /* done: nothing to do */
  { int rc = PERSON("check 99"); CHECK(rc == LB_OK || rc == LB_NO_TASK || rc == LB_USAGE); }
  /* more names than lb can run is refused when set, not dropped when run */
  CHECK(PERSON("edit 3 --check build,build,build,build,build,build,build,build,build,build,build,build,build") == LB_USAGE && strstr(err, "at most"));
  /* a file of exactly the limit is read; one byte more is refused, never cut */
  { char *big = malloc(AGENTS_FILE_MAX + 100); memset(big, ' ', AGENTS_FILE_MAX + 99); big[AGENTS_FILE_MAX + 99] = 0; memcpy(big, "build = build\n#", 15); 
    FILE *bf = fopen(file, "wb"); fputs(big, bf); fclose(bf); free(big); }
  CHECK(PERSON("check 3") == LB_FAILED && strstr(err, "too big"));
  /* a broken file says where; a missing one means no checks */
  write_file("build = \"unclosed\n");
  CHECK(PERSON("check 3") == LB_FAILED && strstr(err, "line 1"));
  remove(file);
  CHECK(PERSON("check 3") == LB_FAILED && strstr(err, "not in checks.txt")); /* it names one that is not there any more */
  CHECK(PERSON("edit 3 --check _") == LB_OK && PERSON("check 3") == LB_OK && strstr(out, "no checks"));
  /* a long tail is cut to the end of what was printed */
  write_file("build = build\n");
  PERSON("edit 3 --check build");
  char *long_out = malloc(5000);
  memset(long_out, 'x', 4999); long_out[4999] = 0;
  memcpy(long_out + 4900, "\nTHE END ", 9);
  said = long_out;
  exit_for_build = 2;
  CHECK(PERSON("check 3") == LB_REFUSED && strstr(err, "THE END") && strlen(err) < 1200);
  free(long_out);
  wipe();
  remove(file);
}

static void test_board_and_migration(void) {
  wipe();
  write_file("build = build\ndefault = build\n");
  PERSON("add One --ready");
  PERSON("add Two --ready");
  PANE("start 1");
  exit_for_build = 1; said = "x";
  PANE("done y");
  static BoardTask t[BOARD_MAX]; /* static: the frame would pass 27 KB (analyzer C6262) */
  int n = board_load(db, t, BOARD_MAX);
  CHECK(n == 2 && t[0].check == 2 && t[0].id == 1);
  wchar_t sub[96];
  board_sub(&t[0], CS_HERE, 0, sub, 96);
  CHECK(wcsstr(sub, L"check failed"));
  { char d[300];
    CHECK(board_detail(db, 1, d, sizeof d) > 0 && strstr(d, "check build failed (exit 1)") && strstr(d, "x"));
    CHECK(board_detail(db, 2, d, sizeof d) == 0 && !d[0]);
    PERSON("note 1 check the auth flow with Sam");
    CHECK(board_detail(db, 1, d, sizeof d) > 0 && strstr(d, "check build failed")); /* a note is not a result */
    CHECK(board_detail(db, 1, d, 12) == 11 && strlen(d) == 11);
    CHECK(board_detail("/nonexistent/none.db", 1, d, sizeof d) == 0); }
  exit_for_build = 0;
  PANE("done y");
  PERSON("check 2");
  n = board_load(db, t, BOARD_MAX);
  CHECK(n == 2 && t[0].check == 1 && !wcsstr((board_sub(&t[0], CS_CAN, 0, sub, 96), sub), L"nothing"));
  /* a log from before checks: lb brings it up, the board reads it either way */
  wipe();
  sqlite3 *h = NULL;
  sqlite3_open(db, &h);
  sqlite3_exec(h,
    "CREATE TABLE tasks(id INTEGER PRIMARY KEY, title TEXT NOT NULL, brief TEXT NOT NULL DEFAULT '', accept TEXT NOT NULL DEFAULT '',"
    " status TEXT NOT NULL DEFAULT 'proposed', prio INTEGER NOT NULL DEFAULT 0, summary TEXT NOT NULL DEFAULT '', summary_at INTEGER NOT NULL DEFAULT 0,"
    " summary_fid INTEGER NOT NULL DEFAULT 0, result TEXT NOT NULL DEFAULT '', created INTEGER NOT NULL, updated INTEGER NOT NULL,"
    " claim_host TEXT, claim_pane INTEGER, claim_session TEXT, claim_ev INTEGER, claimed_at INTEGER, last_seen INTEGER, source TEXT);"
    "CREATE TABLE deps(task INTEGER NOT NULL, blocker INTEGER NOT NULL, PRIMARY KEY(task, blocker));"
    "INSERT INTO tasks(title, status, created, updated) VALUES('Old', 'ready', 1, 1);"
    "PRAGMA user_version = 2;", NULL, NULL, NULL);
  sqlite3_close(h);
  n = board_load(db, t, BOARD_MAX);
  CHECK(n == 1 && t[0].check == 0); /* the board does not need lb to have run */
  CHECK(PERSON("ls") == LB_OK && strstr(out, "Old"));
  CHECK(PERSON("edit 1 --check build") == LB_OK);
  n = board_load(db, t, BOARD_MAX);
  CHECK(n == 1);
  wipe();
  remove(file);
}

int main(void) {
  test_flow();
  test_naming();
  test_board_and_migration();
  printf("%d checks, %d failures\n", checks, failures);
  return failures != 0;
}
