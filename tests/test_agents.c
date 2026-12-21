/* test_agents.c - the agents file, and `lb run` with a launcher that only writes down what it was asked. */
#include "../src/agents.h"
#include "../src/lb.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int checks, failures;
#define CHECK(x) do { checks++; if (!(x)) { failures++; printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #x); } } while (0)

static void test_parse(void) {
  static Agents a; /* static: the frame would pass 32 KB (analyzer C6262) */
  static char store[AGENT_ARGS][AGENT_EXPANDED];
  char err[160];
  const char *argv[AGENT_ARGS];
  agents_defaults(&a);
  CHECK(a.n == 1 && agents_find(&a, "")->n == 2 && !strcmp(agents_find(&a, NULL)->name, "claude"));
  const char *file =
    "# my agents\r\n"
    "\r\n"
    "codex = codex {prompt}\r\n"
    "zcode = \"C:\\Program Files\\Z\\zcode.exe\" --task {task} {prompt}\n"
    "wsl-claude = wsl.exe -e claude {prompt}\n"
    "default = codex\n";
  CHECK(agents_parse(file, &a, err, sizeof err) == 0);
  CHECK(a.n == 4 && !strcmp(agents_find(&a, "")->name, "codex"));
  const Agent *z = agents_find(&a, "zcode");
  CHECK(z && z->n == 4 && !strcmp(z->arg[0], "C:\\Program Files\\Z\\zcode.exe"));
  int n = agents_expand(z, 42, store, argv);
  CHECK(n == 4 && !strcmp(argv[2], "42") && strstr(argv[3], "#42") && strstr(argv[3], "lb show"));
  CHECK(!agents_find(&a, "nope"));
  /* the prompt carries no text of a task and nothing a shell would act on */
  char p[AGENT_EXPANDED];
  agents_prompt(7, p, sizeof p);
  CHECK(!strpbrk(p, "&|<>^%\"'`$;()"));
  /* redefining replaces */
  CHECK(agents_parse("claude = claude --model x {prompt}\n", &a, err, sizeof err) == 0 && a.n == 4 && agents_find(&a, "claude")->n == 4);
  /* Notepad's mark, a name that cannot be mistaken for an option, a word that does not fit */
  agents_defaults(&a);
  CHECK(agents_parse("\xEF\xBB\xBF# mine\nbom = x {prompt}\n", &a, err, sizeof err) == 0 && agents_find(&a, "bom"));
  agents_defaults(&a);
  CHECK(agents_parse("--tokens = x\n", &a, err, sizeof err) == 1);
  agents_defaults(&a);
  CHECK(agents_parse("long = x {prompt}{prompt}{prompt}{prompt}\n", &a, err, sizeof err) == 0 && agents_expand(agents_find(&a, "long"), 1, store, argv) == -1);
  /* mistakes say which line */
  agents_defaults(&a);
  CHECK(agents_parse("ok = a\nbroken line\n", &a, err, sizeof err) == 2 && strstr(err, "expected"));
  agents_defaults(&a);
  CHECK(agents_parse("Bad = x\n", &a, err, sizeof err) == 1);
  agents_defaults(&a);
  CHECK(agents_parse("x = \"unclosed\n", &a, err, sizeof err) == 1 && strstr(err, "quote"));
  agents_defaults(&a);
  CHECK(agents_parse("x =\n", &a, err, sizeof err) == 1);
  agents_defaults(&a);
  CHECK(agents_parse("default = ghost\n", &a, err, sizeof err) != 0 && strstr(err, "ghost"));
  agents_defaults(&a);
  CHECK(agents_parse("a1 = x\na2 = x\na3 = x\na4 = x\na5 = x\na6 = x\na7 = x\na8 = x\na9 = x\nb1 = x\nb2 = x\nb3 = x\n", &a, err, sizeof err) == 12);
}

/* ------------------------------------------------------------------ lb run */
static const char *db = "test-agents.db";
static char launched[AGENT_ARGS][AGENT_EXPANDED];
static int nlaunched = -1, launch_code;
static int refuse_prepare(void *ctx, const char *const *argv, int argc) { (void)ctx; (void)argv; (void)argc; return -1; }
static int launch(void *ctx, const char *const *argv, int argc) {
  (void)ctx;
  nlaunched = argc;
  for (int i = 0; i < argc; i++) snprintf(launched[i], AGENT_EXPANDED, "%s", argv[i]);
  return launch_code;
}
static char out[4096], err[4096];
static int lbx(const char *agents, const char *line, bool pane, int (*l)(void *, const char *const *, int)) {
  static char buf[512];
  snprintf(buf, sizeof buf, "%s", line);
  const char *argv[16];
  int argc = 0;
  for (char *p = strtok(buf, " "); p && argc < 16; p = strtok(NULL, " ")) argv[argc++] = p;
  LbEnv env = { .db = db, .agents = agents, .launch = l };
  if (pane) {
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

static void wipe(void) {
  char f[64];
  remove(db);
  snprintf(f, sizeof f, "%s-wal", db); remove(f);
  snprintf(f, sizeof f, "%s-shm", db); remove(f);
}

static void test_run(void) {
  wipe();
  remove("test-agents.txt");
  lbx(NULL, "add One --ready", false, NULL);
  lbx(NULL, "add Two --ready", false, NULL);
  /* no agents file: claude. The claim is made before the agent starts. */
  nlaunched = -1;
  CHECK(lbx("test-agents.txt", "run 1", true, launch) == LB_OK && strstr(out, "#1 is yours") && strstr(out, "starting claude on #1"));
  CHECK(nlaunched == 2 && !strcmp(launched[0], "claude") && strstr(launched[1], "#1"));
  /* the agent's exit code is lb's */
  lbx("test-agents.txt", "release", true, NULL);
  FILE *f = fopen("test-agents.txt", "wb");
  fputs("codex = codex --task {task} {prompt}\ndefault = codex\n", f);
  fclose(f);
  launch_code = 7;
  CHECK(lbx("test-agents.txt", "run 1", true, launch) == 7 && nlaunched == 4 && !strcmp(launched[0], "codex") && !strcmp(launched[2], "1"));
  launch_code = 0;
  CHECK(lbx("test-agents.txt", "agents", true, NULL) == LB_OK && strstr(out, "codex (default) =") && strstr(out, "claude ="));
  /* refusals start nothing */
  nlaunched = -1;
  CHECK(lbx("test-agents.txt", "run 2", true, launch) == LB_REFUSED && nlaunched == -1); /* this pane is still on #1 */
  CHECK(lbx("test-agents.txt", "run 99", true, launch) == LB_NO_TASK && nlaunched == -1);
  CHECK(lbx("test-agents.txt", "run 2 --agent ghost", true, launch) == LB_USAGE && strstr(err, "ghost") && nlaunched == -1);
  CHECK(lbx("test-agents.txt", "run", true, launch) == LB_USAGE);
  CHECK(lbx("test-agents.txt", "run 2", false, launch) == LB_FAILED && nlaunched == -1); /* not in a pane */
  lbx("test-agents.txt", "release", true, NULL);
  /* a task that names its agent starts that one; --agent still wins; a name that is not in the file says so */
  lbx(NULL, "edit 2 --agent claude", false, NULL);
  nlaunched = -1;
  CHECK(lbx("test-agents.txt", "run 2", true, launch) == LB_OK && nlaunched > 0 && !strcmp(launched[0], "claude"));
  lbx("test-agents.txt", "release", true, NULL);
  lbx(NULL, "edit 2 --agent ghost", false, NULL);
  nlaunched = -1;
  CHECK(lbx("test-agents.txt", "run 2", true, launch) == LB_OK && nlaunched > 0); /* a name no longer in the file: the default */
  lbx("test-agents.txt", "release", true, NULL);
  CHECK(lbx("test-agents.txt", "run 2 --agent ghost", true, launch) == LB_USAGE && strstr(err, "ghost")); /* but asked for by name: an error */
  lbx(NULL, "edit 2 --agent claude", false, NULL);
  lbx("test-agents.txt", "release", true, NULL);
  CHECK(lbx("test-agents.txt", "run 2 --agent claude", true, NULL) == LB_FAILED && strstr(err, "cannot start")); /* no launcher */
  /* an agent that cannot be started (not on the PATH) claims nothing */
  LbEnv e2 = { .db = db, .agents = "test-agents.txt", .launch = launch, .prepare = refuse_prepare };
  snprintf(e2.who_host, sizeof e2.who_host, "0123456789abcdef");
  snprintf(e2.who_session, sizeof e2.who_session, "1");
  e2.who_pane = 1;
  const char *runv[] = { "run", "2" };
  nlaunched = -1;
  FILE *fo = tmpfile(), *fe = tmpfile();
  CHECK(lb_run(2, runv, &e2, fo, fe) == LB_FAILED && nlaunched == -1);
  fclose(fo); fclose(fe);
  CHECK(lbx("test-agents.txt", "ls", false, NULL) == LB_OK && strstr(out, "#2 ready"));
  /* a title that starts with a dash */
  CHECK(lbx(NULL, "add --title -1_off-by-one", false, NULL) == LB_OK && strstr(out, "ready") == NULL && strstr(out, "proposed"));
  /* a broken file says where */
  f = fopen("test-agents.txt", "wb");
  fputs("fine = x\nnonsense\n", f);
  fclose(f);
  CHECK(lbx("test-agents.txt", "run 2", true, launch) == LB_FAILED && strstr(err, "line 2") && nlaunched == -1);
  remove("test-agents.txt");
  wipe();
}

int main(void) {
  test_parse();
  test_run();
  printf("%d checks, %d failures\n", checks, failures);
  return failures != 0;
}
