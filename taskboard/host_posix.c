/* host_posix.c - a generic host for the task log core: `lb` on Linux and macOS, with no Berth.
 *
 * It gives lb.c what Berth gives it on Windows (lb_main.c): the log's place, who is asking, a way to
 * run a check, git or gh. It gives no liveness (live is NULL, so no claim is ever judged dead: unknown
 * is not dead) and no status bytes, no agent launch, no editor. Those are a host's to add.
 *
 * Thread: main only.  Locks: none.  Owns: the files and processes it opens, closed before it returns. */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "../src/lb.h"

static void env_text(const char *name, char *out, size_t cap) {
  const char *v = getenv(name);
  snprintf(out, cap, "%s", v ? v : "");
}

/* LB_DB, else $XDG_DATA_HOME/taskboard/logbook.db, else ~/.local/share/taskboard/logbook.db */
static bool default_db(char *out, size_t cap) {
  char dir[900], base[800];
  env_text("XDG_DATA_HOME", base, sizeof base);
  if (base[0]) snprintf(dir, sizeof dir, "%s/taskboard", base);
  else {
    env_text("HOME", base, sizeof base);
    if (!base[0]) return false;
    snprintf(dir, sizeof dir, "%s/.local/share/taskboard", base);
  }
  char step[900];
  snprintf(step, sizeof step, "%s", dir);
  for (char *p = step + 1; *p; p++)
    if (*p == '/') { *p = 0; (void)mkdir(step, 0700); *p = '/'; }
  (void)mkdir(step, 0700);
  return snprintf(out, cap, "%s/logbook.db", dir) < (int)cap;
}

/* Runs argv (PATH searched) and gives its exit code; <0 if it could not start. Waits for the program, not for
 * whatever it left running: a check that starts a server and exits is done when the check exits. Past the
 * limit its whole process group is killed and a note says so (exit 255, as on Windows). A program that
 * crashes gives 128+signal and a note. Output is cut to cap, the rest read and dropped.
 * merge: stderr joins stdout. Not merge: stdout only, but when the program fails (or prints only on stderr)
 * the answer is its stderr, which is what the caller shows the person. */
static void note(char *out, size_t cap, const char *text) {
  size_t n = strlen(out);
  if (n + 1 < cap) snprintf(out + n, cap - n, "%s%s", n && out[n - 1] != '\n' ? "\n" : "", text);
}

static void pump(int fd, char *buf, size_t cap, size_t *n) {
  char tmp[2048];
  ssize_t got;
  while ((got = read(fd, tmp, sizeof tmp)) > 0) {
    size_t room = cap - 1 - *n, take = (size_t)got < room ? (size_t)got : room;
    memcpy(buf + *n, tmp, take);
    *n += take;
  }
}

static int run_captured(const char *const *argv, int argc, char *out, size_t cap, unsigned limit_s, bool merge) {
  if (argc < 1 || argc > 60 || cap == 0) return -1;
  char *args[64];
  for (int i = 0; i < argc; i++) args[i] = (char *)argv[i];
  args[argc] = NULL;
  out[0] = 0;
  int po[2], pe[2], px[2];
  if (pipe(po) != 0) return -1;
  if (pipe(pe) != 0) { close(po[0]); close(po[1]); return -1; }
  if (pipe(px) != 0) { close(po[0]); close(po[1]); close(pe[0]); close(pe[1]); return -1; }
  (void)fcntl(px[1], F_SETFD, FD_CLOEXEC);
  fflush(NULL);
  pid_t pid = fork();
  if (pid < 0) { close(po[0]); close(po[1]); close(pe[0]); close(pe[1]); close(px[0]); close(px[1]); return -1; }
  if (pid == 0) {
    (void)setpgid(0, 0);
    int null = open("/dev/null", O_RDONLY);
    if (null >= 0) { dup2(null, 0); if (null > 2) close(null); }
    dup2(po[1], 1);
    dup2(merge ? po[1] : pe[1], 2);
    close(po[0]); close(po[1]); close(pe[0]); close(pe[1]); close(px[0]);
    execvp(args[0], args);
    int e = errno;
    (void)!write(px[1], &e, sizeof e);
    _exit(127);
  }
  close(po[1]); close(pe[1]); close(px[1]);
  (void)fcntl(po[0], F_SETFL, O_NONBLOCK);
  (void)fcntl(pe[0], F_SETFL, O_NONBLOCK);
  char err[1024];
  size_t n = 0, ne = 0;
  time_t end = time(NULL) + (time_t)(limit_s ? limit_s : 60);
  int status = 0;
  bool timed_out = false, exited = false;
  for (;;) {
    struct pollfd pf[2] = { { po[0], POLLIN, 0 }, { pe[0], POLLIN, 0 } };
    int r = poll(pf, 2, 50);
    if (r < 0 && errno != EINTR) break;
    pump(po[0], out, cap, &n);
    if (!merge) pump(pe[0], err, sizeof err, &ne);
    else { char sink[256]; while (read(pe[0], sink, sizeof sink) > 0) {} }
    pid_t w = waitpid(pid, &status, WNOHANG);
    if (w == pid) { exited = true; break; }
    if (w < 0 && errno != EINTR) break;
    if (time(NULL) >= end) { timed_out = true; break; }
  }
  if (!exited) {
    kill(-pid, SIGKILL);
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
  }
  pump(po[0], out, cap, &n); /* what was written just before it exited */
  if (!merge) pump(pe[0], err, sizeof err, &ne);
  out[n] = 0;
  err[ne] = 0;
  close(po[0]); close(pe[0]);
  int failed_exec = 0;
  if (read(px[0], &failed_exec, sizeof failed_exec) == (ssize_t)sizeof failed_exec) { close(px[0]); return -1; }
  close(px[0]);
  int code;
  if (timed_out) { note(out, cap, "[no end in time: stopped]"); return 255; }
  if (WIFEXITED(status)) code = WEXITSTATUS(status);
  else { code = WIFSIGNALED(status) ? 128 + WTERMSIG(status) : 255; note(out, cap, "[the program crashed]"); }
  if (!merge && (code != 0 || (n == 0 && ne > 0))) { /* the reason, not the output */
    snprintf(out, cap, "%s", err);
    if (code == 0) code = 1;
  }
  return code;
}

static int run_check_here(void *ctx, const char *const *argv, int argc, char *out, size_t cap, unsigned timeout_s) {
  (void)ctx;
  return run_captured(argv, argc, out, cap, timeout_s, true);
}
static int run_quiet_here(void *ctx, const char *const *argv, int argc, char *out, size_t cap, unsigned timeout_s) {
  (void)ctx;
  return run_captured(argv, argc, out, cap, timeout_s, false);
}
static int fetch_remote(void *ctx, const char *const *argv, int argc, char *out, size_t cap) {
  (void)ctx;
  (void)setenv("GH_PROMPT_DISABLED", "1", 1); /* gh must never ask a question nobody sees */
  (void)setenv("NO_COLOR", "1", 1);
  return run_captured(argv, argc, out, cap, 60, false);
}

/* beside the log, unless the person named another file; a pane of a host never may (an agent must not point lb at a file of its own) */
static void file_beside(const char *db, const char *override, const char *name, char *out, size_t cap) {
  out[0] = 0;
  if (override && override[0]) { snprintf(out, cap, "%s", override); return; }
  const char *cut = strrchr(db, '/');
  if (!cut) return;
  int k = snprintf(out, cap, "%.*s%s", (int)(cut + 1 - db), db, name);
  if (k < 0 || (size_t)k >= cap) out[0] = 0;
}

int main(int argc, char **argv) {
  if (argc > 64) argc = 64;
  char db[1024];
  env_text("LB_DB", db, sizeof db);
  if (!db[0] && !default_db(db, sizeof db)) {
    fprintf(stderr, "lb: no place for the task log: set LB_DB or HOME\n");
    return LB_FAILED;
  }
  LbEnv env = { .db = db, .run_check = run_check_here, .run_quiet = run_quiet_here, .fetch = fetch_remote };
  env_text("BERTH_HOST", env.who_host, sizeof env.who_host);
  env_text("BERTH_SESSION", env.who_session, sizeof env.who_session);
  char pane[16];
  env_text("BERTH_PANE", pane, sizeof pane);
  env.who_pane = atoi(pane);
  if (strlen(env.who_host) != LB_HOST_LEN) env.who_host[0] = 0;
  bool in_pane = getenv("BERTH_HOST") || getenv("BERTH_PANE"); /* present, whatever its value */
  char agents[1100], checks[1100], hooks[1100], o1[1100] = "", o2[1100] = "", o3[1100] = "";
  if (!in_pane) { env_text("LB_AGENTS", o1, sizeof o1); env_text("LB_CHECKS", o2, sizeof o2); env_text("LB_HOOKS", o3, sizeof o3); }
  file_beside(db, o1, "agents.txt", agents, sizeof agents);
  file_beside(db, o2, "checks.txt", checks, sizeof checks);
  file_beside(db, o3, "hooks.txt", hooks, sizeof hooks);
  env.agents = agents[0] ? agents : NULL;
  env.checks = checks[0] ? checks : NULL;
  env.hooks = hooks[0] ? hooks : NULL;
  return lb_run(argc - 1, (const char *const *)argv + 1, &env, stdout, stderr);
}
