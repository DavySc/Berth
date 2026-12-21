/* lb.c - the task log: see lb.h. One file: the schema, the claim rules, the reads. */
#include "lb.h"
#include "agents.h"
#include "importer.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "../vendor/sqlite/sqlite3.h"

#define TITLE_MAX 200
#define TEXT_MAX 4000
#define SHOWN_FINDINGS 5
#define LS_ROWS 30 /* `ls`: rows before "N more"; a long list costs tokens every time an agent looks */
#define CHANGES_MAX 30   /* `changes`: lines per answer */
#define IDLE_AFTER_S (30 * 60) /* a claim whose agent has been silent this long is called idle */

/* ------------------------------------------------------------------ a growing output */
typedef struct {
  char *p;
  size_t n, cap;
} Buf;

static void put(Buf *b, const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  int k = vsnprintf(NULL, 0, fmt, ap);
  va_end(ap);
  if (k < 0) return;
  if (b->n + (size_t)k + 1 > b->cap) {
    size_t cap = (b->n + (size_t)k + 1) * 2;
    char *q = realloc(b->p, cap);
    if (!q) return;
    b->p = q;
    b->cap = cap;
  }
  va_start(ap, fmt);
  vsnprintf(b->p + b->n, b->cap - b->n, fmt, ap);
  va_end(ap);
  b->n += (size_t)k;
}

/* ------------------------------------------------------------------ the run */
typedef struct {
  const LbEnv *env;
  sqlite3 *db;
  Buf out;
  FILE *err;
  bool tokens; /* --tokens: say what the answer costs */
  int64_t added; /* the task cmd_add made last */
  bool swept;  /* the live panes were just asked about: a read right after does not ask again */
  bool terse;  /* `lb run` and `lb do`: start says one line, the agent reads the task its own way */
  bool self;   /* `lb do`: the task is the pane's own, claimed at once, so it is not a follow-up */
  bool force;  /* --force: a person, not a pane, gives a claim back (the board's release) */
  bool no_check; /* --no-check: a person finishes a task without its checks */
  char launch_store[AGENT_ARGS][AGENT_EXPANDED];
  const char *launch_argv[AGENT_ARGS];
  int launch_n;  /* lb run: the agent to start once the log is closed */
  bool print;  /* status --print: the tab bytes go to stdout, for a hook in WSL to send to its own tty */
} Run;

static int64_t now_s(const Run *r) { return r->env->now ? r->env->now(r->env->ctx) : (int64_t)time(NULL); }

static int fail(Run *r, int code, const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  vfprintf(r->err, fmt, ap);
  va_end(ap);
  fputc('\n', r->err);
  return code;
}

static bool have_who(const Run *r) { return r->env->who_host[0] && r->env->who_pane > 0; }

/* ------------------------------------------------------------------ SQL helpers */
/* fmt: s text, i integer, d real, n null (takes no argument). Returns the statement, bound, or NULL. */
static sqlite3_stmt *prep(Run *r, const char *sql, const char *fmt, ...) {
  sqlite3_stmt *st = NULL;
  if (sqlite3_prepare_v2(r->db, sql, -1, &st, NULL) != SQLITE_OK) return NULL;
  va_list ap;
  va_start(ap, fmt);
  int at = 1;
  for (; *fmt; fmt++, at++) {
    if (*fmt == 's') {
      const char *s = va_arg(ap, const char *);
      sqlite3_bind_text(st, at, s, -1, SQLITE_TRANSIENT);
    } else if (*fmt == 'i') {
      sqlite3_bind_int64(st, at, va_arg(ap, int64_t));
    } else if (*fmt == 'd') {
      sqlite3_bind_double(st, at, va_arg(ap, double));
    } else {
      sqlite3_bind_null(st, at);
    }
  }
  va_end(ap);
  return st;
}

static bool exec(Run *r, const char *sql, const char *fmt, ...) {
  /* the same binding as prep, spelled out so that the va_list is not passed around */
  sqlite3_stmt *st = NULL;
  if (sqlite3_prepare_v2(r->db, sql, -1, &st, NULL) != SQLITE_OK) return false;
  va_list ap;
  va_start(ap, fmt);
  int at = 1;
  for (; *fmt; fmt++, at++) {
    if (*fmt == 's') sqlite3_bind_text(st, at, va_arg(ap, const char *), -1, SQLITE_TRANSIENT);
    else if (*fmt == 'i') sqlite3_bind_int64(st, at, va_arg(ap, int64_t));
    else if (*fmt == 'd') sqlite3_bind_double(st, at, va_arg(ap, double));
    else sqlite3_bind_null(st, at);
  }
  va_end(ap);
  int rc = sqlite3_step(st);
  sqlite3_finalize(st);
  return rc == SQLITE_DONE || rc == SQLITE_ROW;
}

static int64_t scalar(Run *r, const char *sql, const char *fmt, ...) {
  /* only integers: enough for counts and ids */
  sqlite3_stmt *st = NULL;
  if (sqlite3_prepare_v2(r->db, sql, -1, &st, NULL) != SQLITE_OK) return -1;
  va_list ap;
  va_start(ap, fmt);
  int at = 1;
  for (; *fmt; fmt++, at++) sqlite3_bind_int64(st, at, va_arg(ap, int64_t));
  va_end(ap);
  int64_t v = sqlite3_step(st) == SQLITE_ROW ? sqlite3_column_int64(st, 0) : -1;
  sqlite3_finalize(st);
  return v;
}

static const char schema[] =
    "CREATE TABLE IF NOT EXISTS tasks("
    " id INTEGER PRIMARY KEY, title TEXT NOT NULL, brief TEXT NOT NULL DEFAULT '', accept TEXT NOT NULL DEFAULT '',"
    " status TEXT NOT NULL DEFAULT 'proposed' CHECK(status IN('proposed','ready','doing','done')),"
    " prio INTEGER NOT NULL DEFAULT 0, summary TEXT NOT NULL DEFAULT '', summary_at INTEGER NOT NULL DEFAULT 0, summary_fid INTEGER NOT NULL DEFAULT 0,"
    " result TEXT NOT NULL DEFAULT '', created INTEGER NOT NULL, updated INTEGER NOT NULL,"
    " claim_host TEXT, claim_pane INTEGER, claim_session TEXT, claim_ev INTEGER, claimed_at INTEGER, last_seen INTEGER,"
    " CHECK((claim_host IS NULL) = (claim_pane IS NULL)));"
    "CREATE UNIQUE INDEX IF NOT EXISTS one_task_per_pane ON tasks(claim_host, claim_pane) WHERE claim_host IS NOT NULL;"
    "CREATE TABLE IF NOT EXISTS deps(task INTEGER NOT NULL, blocker INTEGER NOT NULL, PRIMARY KEY(task, blocker));"
    "CREATE TABLE IF NOT EXISTS findings(id INTEGER PRIMARY KEY, task INTEGER NOT NULL, at INTEGER NOT NULL, text TEXT NOT NULL);"
    "CREATE INDEX IF NOT EXISTS findings_by_task ON findings(task, id);"
    "CREATE TABLE IF NOT EXISTS events(id INTEGER PRIMARY KEY, at INTEGER NOT NULL, task INTEGER, kind TEXT NOT NULL, detail TEXT NOT NULL DEFAULT '');"
    /* what a pane has already read of a task, for `lb show N --new`. A new table needs no version bump: older programs never look at it */
    "CREATE TABLE IF NOT EXISTS reads(host TEXT NOT NULL, pane INTEGER NOT NULL, task INTEGER NOT NULL, fid INTEGER NOT NULL, sumfid INTEGER NOT NULL,"
    " status TEXT NOT NULL, ev INTEGER NOT NULL DEFAULT 0, PRIMARY KEY(host, pane, task));";

/* Version 2: where a task came from, so the same issue is one card. The board only reads columns it knows, so an
 * older berth.exe keeps working on a newer log. */
static bool has_column(Run *r, const char *name) {
  sqlite3_stmt *st = prep(r, "SELECT COUNT(*) FROM pragma_table_info('tasks') WHERE name=?", "s", name);
  bool has = st && sqlite3_step(st) == SQLITE_ROW && sqlite3_column_int(st, 0) > 0;
  sqlite3_finalize(st);
  return has;
}

static bool migrate(Run *r) {
  if (scalar(r, "PRAGMA user_version", "") >= 6) return true;
  if (sqlite3_exec(r->db, "BEGIN IMMEDIATE", NULL, NULL, NULL) != SQLITE_OK) return false;
  bool ok = true;
  int64_t v = scalar(r, "PRAGMA user_version", "");
  if (ok && v < 2) { /* where a task came from */
    ok = has_column(r, "source") || sqlite3_exec(r->db, "ALTER TABLE tasks ADD COLUMN source TEXT", NULL, NULL, NULL) == SQLITE_OK;
    ok = ok && sqlite3_exec(r->db, "CREATE UNIQUE INDEX IF NOT EXISTS one_task_per_source ON tasks(source) WHERE source IS NOT NULL", NULL, NULL, NULL) == SQLITE_OK;
  }
  if (ok && v < 3) { /* checks, and how the last run went: 0 not run, 1 passed, 2 failed */
    ok = (has_column(r, "checks") || sqlite3_exec(r->db, "ALTER TABLE tasks ADD COLUMN checks TEXT NOT NULL DEFAULT ''", NULL, NULL, NULL) == SQLITE_OK) &&
         (has_column(r, "check_state") || sqlite3_exec(r->db, "ALTER TABLE tasks ADD COLUMN check_state INTEGER NOT NULL DEFAULT 0", NULL, NULL, NULL) == SQLITE_OK) &&
         (has_column(r, "check_at") || sqlite3_exec(r->db, "ALTER TABLE tasks ADD COLUMN check_at INTEGER NOT NULL DEFAULT 0", NULL, NULL, NULL) == SQLITE_OK);
  }
  if (ok && v < 4) { /* a manual order inside a column: pos, a real number so that a card can go between two others. New tasks go last. */
    ok = has_column(r, "pos") || sqlite3_exec(r->db, "ALTER TABLE tasks ADD COLUMN pos REAL NOT NULL DEFAULT 0", NULL, NULL, NULL) == SQLITE_OK;
    ok = ok && sqlite3_exec(r->db, "UPDATE tasks SET pos = id * 1024.0 WHERE pos = 0", NULL, NULL, NULL) == SQLITE_OK;
    ok = ok && sqlite3_exec(r->db, "CREATE TRIGGER IF NOT EXISTS pos_on_insert AFTER INSERT ON tasks BEGIN"
                            " UPDATE tasks SET pos = (SELECT COALESCE(MAX(pos), 0) + 1024 FROM tasks WHERE id <> NEW.id) WHERE id = NEW.id; END", NULL, NULL, NULL) == SQLITE_OK;
  }
  if (ok && v < 5) /* triage: an imported task nobody has looked at yet is unseen (0); every older task counts as seen */
    ok = has_column(r, "seen") || sqlite3_exec(r->db, "ALTER TABLE tasks ADD COLUMN seen INTEGER NOT NULL DEFAULT 1", NULL, NULL, NULL) == SQLITE_OK;
  if (ok && v < 6) { /* which agent and which folder a task starts with, and the task a follow-up came from */
    ok = (has_column(r, "agent") || sqlite3_exec(r->db, "ALTER TABLE tasks ADD COLUMN agent TEXT NOT NULL DEFAULT ''", NULL, NULL, NULL) == SQLITE_OK) &&
         (has_column(r, "dir") || sqlite3_exec(r->db, "ALTER TABLE tasks ADD COLUMN dir TEXT NOT NULL DEFAULT ''", NULL, NULL, NULL) == SQLITE_OK) &&
         (has_column(r, "parent") || sqlite3_exec(r->db, "ALTER TABLE tasks ADD COLUMN parent INTEGER NOT NULL DEFAULT 0", NULL, NULL, NULL) == SQLITE_OK) &&
         (has_column(r, "unvetted") || sqlite3_exec(r->db, "ALTER TABLE tasks ADD COLUMN unvetted INTEGER NOT NULL DEFAULT 0", NULL, NULL, NULL) == SQLITE_OK);
  }
  ok = ok && sqlite3_exec(r->db, "PRAGMA user_version = 6", NULL, NULL, NULL) == SQLITE_OK;
  sqlite3_exec(r->db, ok ? "COMMIT" : "ROLLBACK", NULL, NULL, NULL);
  return ok;
}

static bool open_db(Run *r) {
  if (sqlite3_open(r->env->db, &r->db) != SQLITE_OK) return false;
  sqlite3_busy_timeout(r->db, 5000);
  sqlite3_exec(r->db, "PRAGMA journal_mode = WAL; PRAGMA synchronous = NORMAL;", NULL, NULL, NULL);
  return sqlite3_exec(r->db, schema, NULL, NULL, NULL) == SQLITE_OK && migrate(r);
}

static void event(Run *r, int64_t task, const char *kind, const char *detail) {
  exec(r, "INSERT INTO events(at, task, kind, detail) VALUES(?,?,?,?)", "iiss", now_s(r), task, kind, detail ? detail : "");
}

static void tell_tab(Run *r, const char *state, const char *kind, int64_t task);

static bool begin(Run *r) { return sqlite3_exec(r->db, "BEGIN IMMEDIATE", NULL, NULL, NULL) == SQLITE_OK; }
static void end_txn(Run *r, bool commit) { sqlite3_exec(r->db, commit ? "COMMIT" : "ROLLBACK", NULL, NULL, NULL); }
static int busy(Run *r) { return fail(r, LB_FAILED, "the task log is busy or cannot be written: %s", sqlite3_errmsg(r->db)); }

/* ------------------------------------------------------------------ liveness */
/* Every Berth window has a session of its own, and a host for it: a claim is checked against
 * its own session's panes, and only that. */
#define MAX_SESSIONS 8
typedef struct {
  char session[LB_SESSION_LEN + 1];
  LbLive live;
} SessionLive;
typedef struct {
  SessionLive s[MAX_SESSIONS];
  int n;
  int64_t ev; /* the newest event before Berth was asked: a claim made after it is not judged by this answer */
} LiveSet;

static void ask_one(Run *r, LiveSet *set, const char *session) {
  for (int i = 0; i < set->n; i++)
    if (!strcmp(set->s[i].session, session)) return;
  if (set->n == MAX_SESSIONS) return; /* the rest stay unknown, so they keep their claims */
  SessionLive *sl = &set->s[set->n++];
  snprintf(sl->session, sizeof sl->session, "%s", session);
  memset(&sl->live, 0, sizeof sl->live);
  if (r->env->live) r->env->live(r->env->ctx, session, &sl->live);
}

/* Asks Berth about every session that holds a claim, plus `extra` if given. */
static void gather(Run *r, LiveSet *set, const char *extra) {
  set->n = 0;
  set->ev = scalar(r, "SELECT COALESCE(MAX(id), 0) FROM events", "");
  sqlite3_stmt *st = prep(r, "SELECT DISTINCT COALESCE(claim_session,'') FROM tasks WHERE claim_host IS NOT NULL", "");
  while (st && sqlite3_step(st) == SQLITE_ROW) ask_one(r, set, (const char *)sqlite3_column_text(st, 0));
  sqlite3_finalize(st);
  if (extra) ask_one(r, set, extra);
}

/* Is this claim's pane running now? Unknown counts as running: only a sure death releases. */
static bool alive(const LiveSet *set, const char *session, const char *host, int64_t pane) {
  for (int i = 0; i < set->n; i++) {
    if (strcmp(set->s[i].session, session)) continue;
    const LbLive *l = &set->s[i].live;
    if (!l->known) return true;
    if (!l->berth_up || strcmp(l->host, host) != 0) return false;
    for (size_t k = 0; k < l->count; k++)
      if (l->pane[k].pane == (uint32_t)pane) return true;
    return false;
  }
  return true;
}

/* In a transaction: release every claim whose pane is surely gone. */
static void reconcile(Run *r, const LiveSet *set) {
  sqlite3_stmt *st = prep(r, "SELECT id, claim_host, claim_pane, COALESCE(claim_session,'') FROM tasks WHERE claim_host IS NOT NULL AND claim_ev <= ?", "i", set->ev);
  if (!st) return;
  int64_t dead[256];
  size_t nd = 0;
  while (sqlite3_step(st) == SQLITE_ROW && nd < sizeof dead / sizeof dead[0])
    if (!alive(set, (const char *)sqlite3_column_text(st, 3), (const char *)sqlite3_column_text(st, 1), sqlite3_column_int64(st, 2)))
      dead[nd++] = sqlite3_column_int64(st, 0);
  sqlite3_finalize(st);
  for (size_t i = 0; i < nd; i++) {
    exec(r, "UPDATE tasks SET claim_host=NULL, claim_pane=NULL, claim_session=NULL, claimed_at=NULL, last_seen=NULL,"
            " status=CASE WHEN status='doing' THEN (CASE WHEN unvetted THEN 'proposed' ELSE 'ready' END) ELSE status END, updated=? WHERE id=?", "ii", now_s(r), dead[i]);
    event(r, dead[i], "released", "its pane is gone");
  }
}

/* Before a read or a write: if anything is claimed, ask Berth and clean up. */
static void sweep(Run *r) {
  if (scalar(r, "SELECT COUNT(*) FROM tasks WHERE claim_host IS NOT NULL", "") <= 0) return;
  LiveSet set;
  gather(r, &set, NULL);
  if (!begin(r)) return; /* busy: the next command sweeps */
  reconcile(r, &set);
  end_txn(r, true);
}

/* ------------------------------------------------------------------ small things */
static char *copy_of(const char *s) {
  size_t n = strlen(s) + 1;
  char *p = malloc(n);
  if (p) memcpy(p, s, n);
  return p;
}

static bool parse_id(const char *s, int64_t *id) {
  if (*s == '#') s++;
  if (!*s || strlen(s) > 9) return false;
  int64_t v = 0;
  for (; *s; s++) {
    if (!isdigit((unsigned char)*s)) return false;
    v = v * 10 + (*s - '0');
  }
  *id = v;
  return v > 0;
}

static bool parse_id0(const char *s, int64_t *v) { /* like parse_id, but 0 is allowed: "from the start" */
  if (!strcmp(s, "0")) { *v = 0; return true; }
  return parse_id(s, v);
}

/* One integer from a query that takes a text and, if `fmt` says so, an integer after it (scalar() binds only integers). */
static int64_t scalar_text(Run *r, const char *sql, const char *fmt, const char *text, int64_t n) {
  sqlite3_stmt *st = prep(r, sql, fmt, text, n);
  int64_t v = st && sqlite3_step(st) == SQLITE_ROW ? sqlite3_column_int64(st, 0) : -1;
  sqlite3_finalize(st);
  return v;
}

static const char *clip(const char *s, size_t max, char *tmp, size_t cap) {
  if (strlen(s) <= max) return s;
  snprintf(tmp, cap, "%.*s...", (int)max, s);
  return tmp;
}

static void stamp(int64_t t, char *out, size_t cap) {
  time_t tt = (time_t)t;
  struct tm *g = gmtime(&tt);
  if (!g || !strftime(out, cap, "%m-%d %H:%M", g)) snprintf(out, cap, "?");
}

static void idle_text(int64_t secs, char *out, size_t cap) {
  if (secs < 3600) snprintf(out, cap, "%lldm", (long long)(secs / 60));
  else if (secs < 86400) snprintf(out, cap, "%lldh", (long long)(secs / 3600));
  else snprintf(out, cap, "%lldd", (long long)(secs / 86400));
}

/* Does the text fit? */
static bool fits(Run *r, const char *what, const char *s, size_t max) {
  if (strlen(s) <= max) return true;
  fprintf(r->err, "%s is %zu bytes; the most is %zu. Say it shorter.\n", what, strlen(s), max);
  return false;
}

/* The task a command names, or else the one this pane has claimed. 0: none, and err said so. */
static int64_t task_arg(Run *r, int *i, int argc, const char *const *argv) {
  int64_t id = 0;
  if (*i < argc && parse_id(argv[*i], &id)) {
    (*i)++;
    if (scalar(r, "SELECT id FROM tasks WHERE id=?", "i", id) != id) {
      fprintf(r->err, "no task #%lld\n", (long long)id);
      return 0;
    }
    return id;
  }
  if (!have_who(r)) {
    fprintf(r->err, "say which task (a number), or run this in a Berth pane that has claimed one\n");
    return 0;
  }
  sqlite3_stmt *st = prep(r, "SELECT id FROM tasks WHERE claim_host=? AND claim_pane=?", "si", r->env->who_host, (int64_t)r->env->who_pane);
  id = st && sqlite3_step(st) == SQLITE_ROW ? sqlite3_column_int64(st, 0) : 0;
  sqlite3_finalize(st);
  if (!id) fprintf(r->err, "this pane has not claimed a task: `lb start N` first, or name the task\n");
  return id;
}

static bool mine(const Run *r, sqlite3_stmt *st, int host_col) {
  const char *h = (const char *)sqlite3_column_text(st, host_col);
  return have_who(r) && h && !strcmp(h, r->env->who_host) && sqlite3_column_int64(st, host_col + 1) == r->env->who_pane;
}

/* ------------------------------------------------------------------ commands */
/* ------------------------------------------------------------------ checks */
/* A check is a command from checks.txt, a file only a person writes: `name = program arguments`, and
 * `default = name name` for what every task without checks of its own must pass. A task names checks, never
 * commands, so nothing from an issue, or an agent, can make lb run something. `lb done` runs them first. */
#define CHECK_TAIL 700
#define CHECK_TIMEOUT_S (30 * 60)

static bool person_here(const Run *r) { return !r->env->who_pane && !r->env->who_host[0] && !r->env->who_session[0]; }

static int load_set(Run *r, const char *path, Agents *out) {
  memset(out, 0, sizeof *out);
  if (!path) return LB_OK;
  FILE *f = fopen(path, "rb");
  if (!f) return LB_OK;
  static char text[AGENTS_FILE_MAX + 2]; /* one more than the most, to see that there is more */
  size_t n = fread(text, 1, sizeof text - 1, f);
  fclose(f);
  text[n] = 0;
  char why[160];
  int line = n > AGENTS_FILE_MAX ? 1 : agents_parse_set(text, out, why, sizeof why);
  if (n > AGENTS_FILE_MAX) snprintf(why, sizeof why, "the file is too big");
  if (line) return fail(r, LB_FAILED, "%s, line %d: %s", path, line, why);
  return LB_OK;
}

/* What lb runs for itself (git, hooks): the quiet runner if there is one. */
static int run_internal(Run *r, const char *const *argv, int argc, char *out, size_t cap, unsigned timeout_s) {
  if (r->env->run_quiet) return r->env->run_quiet(r->env->ctx, argv, argc, out, cap, timeout_s);
  return r->env->run_check ? r->env->run_check(r->env->ctx, argv, argc, out, cap, timeout_s) : -1;
}

static int load_checks(Run *r, Agents *out) { return load_set(r, r->env->checks, out); }

/* hooks.txt, the person's own file like checks.txt: `done = notify.cmd {task}`. The names are the moments (start, done, release);
 * the command is run once the change is in the log, and what it does or says cannot change what happened. A hook that fails is
 * reported in a line, nothing more. */
static void fire_hook(Run *r, const char *moment, int64_t id) {
  if (!r->env->hooks || (!r->env->run_quiet && !r->env->run_check)) return;
  static Agents set;
  if (load_set(r, r->env->hooks, &set) != LB_OK) return; /* the error line is already in r->err */
  const Agent *h = agents_find(&set, moment);
  if (!h) return;
  static char store[AGENT_ARGS][AGENT_EXPANDED];
  const char *argv[AGENT_ARGS];
  int argc = agents_expand(h, id, store, argv);
  if (argc < 0) {
    put(&r->out, "hook %s: a word is too long\n", moment);
    return;
  }
  char said[200];
  said[0] = 0;
  int code = run_internal(r, argv, argc, said, sizeof said - 1, 15);
  if (code != 0) put(&r->out, "hook %s failed (%s)\n", moment, code < 0 ? "could not start" : "exit code not 0");
}

/* "build,tests": every name must be in checks.txt. Only a person sets them. */
static bool valid_checks(Run *r, const char *list, int *rc) {
  if (!person_here(r)) { *rc = fail(r, LB_REFUSED, "only a person sets a task's checks: run it outside a Berth pane, or edit checks.txt"); return false; }
  static Agents set; /* static: too big for the stack frame (analyzer C6262) */
  if ((*rc = load_checks(r, &set)) != LB_OK) return false;
  char buf[TEXT_MAX + 1];
  snprintf(buf, sizeof buf, "%s", list);
  int count = 1;
  for (const char *c = list; *c; c++) count += *c == ',';
  if (count > AGENT_ARGS) { *rc = fail(r, LB_USAGE, "a task can name %d checks at most", AGENT_ARGS); return false; }
  for (char *p = buf; *list; ) {
    char *comma = strchr(p, ',');
    if (comma) *comma = 0;
    if (!*p || !strcmp(p, "default") || !agents_find(&set, p)) {
      *rc = fail(r, LB_USAGE, "check \"%s\" is not in checks.txt%s", p, r->env->checks ? "" : " (there is none)");
      return false;
    }
    if (!comma) break;
    p = comma + 1;
  }
  *rc = LB_OK;
  return true;
}

/* The tail of what a check printed, whole lines where it can. */
static const char *tail_of(const char *s, char *tmp, size_t cap) {
  size_t n = strlen(s);
  while (n && (s[n - 1] == '\n' || s[n - 1] == '\r' || s[n - 1] == ' ')) n--;
  size_t from = n > CHECK_TAIL ? n - CHECK_TAIL : 0;
  while (from < n && ((unsigned char)s[from] & 0xC0) == 0x80) from++;
  if (from) {
    const char *nl = memchr(s + from, '\n', n - from);
    if (nl && (size_t)(nl - s) + 1 < n) from = (size_t)(nl - s) + 1;
  }
  snprintf(tmp, cap, "%s%.*s", from ? "..." : "", (int)(n - from), s + from);
  return tmp;
}

/* Runs the checks of task id. *ran false: there are none. LB_REFUSED: one failed, and what it said is in err and in the findings. */
static int run_checks(Run *r, int64_t id, bool *ran, bool *done_out) {
  *ran = false;
  *done_out = false;
  sqlite3_stmt *st = prep(r, "SELECT checks, status, claim_host, claim_pane FROM tasks WHERE id=?", "i", id);
  char own[TEXT_MAX + 1] = "";
  bool done = false, exists = false, theirs = false;
  int64_t other_pane = 0;
  if (st && sqlite3_step(st) == SQLITE_ROW) {
    exists = true;
    snprintf(own, sizeof own, "%s", (const char *)sqlite3_column_text(st, 0));
    done = !strcmp((const char *)sqlite3_column_text(st, 1), "done");
    theirs = sqlite3_column_type(st, 2) != SQLITE_NULL && !mine(r, st, 2) && !person_here(r);
    other_pane = sqlite3_column_int64(st, 3);
  }
  sqlite3_finalize(st);
  if (!exists) return LB_OK; /* the command that follows says so */
  if (done) { *done_out = true; return LB_OK; }
  if (theirs) /* before anything runs: its pane's folder is the one that counts, and its result is not ours to write */
    return fail(r, LB_REFUSED, "#%lld belongs to pane %lld, not to this one. If it is stuck: lb start %lld --takeover", (long long)id, (long long)other_pane, (long long)id);
  static Agents set; /* static: too big for the stack frame (analyzer C6262) */
  int rc = load_checks(r, &set);
  if (rc) return rc;
  const char *names[AGENT_ARGS];
  char list[TEXT_MAX + 1];
  int n = 0;
  if (own[0]) {
    snprintf(list, sizeof list, "%s", own);
    for (char *p = list; p && n < AGENT_ARGS; ) {
      names[n++] = p;
      p = strchr(p, ',');
      if (p) *p++ = 0;
    }
  } else {
    const Agent *def = agents_find(&set, "default");
    for (int i = 0; def && i < def->n; i++) names[n++] = def->arg[i];
  }
  if (own[0]) { /* more than fit would be dropped without a word, and the task finished unchecked */
    int count = 1;
    for (const char *c = own; *c; c++) count += *c == ',';
    if (count > n) return fail(r, LB_FAILED, "#%lld names %d checks; the most is %d", (long long)id, count, AGENT_ARGS);
  }
  if (!n) {
    exec(r, "UPDATE tasks SET check_state=0 WHERE id=?", "i", id); /* an old result is not about what is asked now */
    return LB_OK;
  }
  if (!r->env->run_check) return fail(r, LB_FAILED, "this lb cannot run checks");
  *ran = true;
  static char output[100000];
  char passed[AGENT_ARGS * (AGENT_NAME + 2) + 1] = "";
  for (int i = 0; i < n; i++) {
    const Agent *c = strcmp(names[i], "default") ? agents_find(&set, names[i]) : NULL;
    if (!c) return fail(r, LB_FAILED, "check \"%s\" is not in checks.txt", names[i]);
    static char store[AGENT_ARGS][AGENT_EXPANDED];
    const char *argv[AGENT_ARGS];
    int argc = agents_expand(c, id, store, argv);
    if (argc < 0) return fail(r, LB_FAILED, "check %s: a word is too long", names[i]);
    output[0] = 0;
    int code = r->env->run_check(r->env->ctx, argv, argc, output, sizeof output, CHECK_TIMEOUT_S);
    char tmp[CHECK_TAIL + 8];
    const char *tail = tail_of(output, tmp, sizeof tmp);
    if (code != 0) {
      char text[CHECK_TAIL + 120];
      if (code < 0) snprintf(text, sizeof text, "check %s could not run: %s", names[i], tail);
      else snprintf(text, sizeof text, "check %s failed (exit %d): %s", names[i], code, tail);
      exec(r, "INSERT INTO findings(task, at, text) VALUES(?,?,?)", "iis", id, now_s(r), text);
      exec(r, "UPDATE tasks SET check_state=2, check_at=? WHERE id=?", "ii", now_s(r), id);
      return fail(r, LB_REFUSED, "%s\nIt is not done: fix it and run again. The same text is in the findings.", text);
    }
    size_t used = strlen(passed);
    snprintf(passed + used, sizeof passed - used, "%s%s", used ? ", " : "", names[i]);
  }
  char text[300];
  snprintf(text, sizeof text, "checks passed: %s", passed);
  exec(r, "INSERT INTO findings(task, at, text) VALUES(?,?,?)", "iis", id, now_s(r), text);
  exec(r, "UPDATE tasks SET check_state=1, check_at=? WHERE id=?", "ii", now_s(r), id);
  put(&r->out, "%s\n", text);
  return LB_OK;
}

static int cmd_check(Run *r, int argc, const char *const *argv) {
  int i = 0;
  sweep(r);
  int64_t id = task_arg(r, &i, argc, argv);
  if (!id) return LB_USAGE;
  if (i < argc) return fail(r, LB_USAGE, "usage: lb check [N]");
  bool ran, was_done;
  int rc = run_checks(r, id, &ran, &was_done);
  if (rc == LB_OK && was_done) put(&r->out, "#%lld is done\n", (long long)id);
  else if (rc == LB_OK && !ran) put(&r->out, "#%lld has no checks: name some with lb edit N --check build,tests, or put `default = build` in checks.txt\n", (long long)id);
  return rc;
}

/* ------------------------------------------------------------------ the task document */
/* One task is one text document, the same for a person in an editor and an agent writing it in one call:
 *   title: Fix the exporter      status: idea|ready   prio: 0   agent: codex   dir: C:\src\app
 *   checks: build, tests         after: 3, 4          brief: (text until accept:)   accept: (text)
 * A key that is not there stays as it is; a key with nothing after it clears the field. `lb add`, `lb edit` and their flags all
 * end here, so there is one set of rules. */
#define DOC_MAX 20000
#define DIR_MAX 259
#define FOLLOWUPS_MAX 5 /* what an agent may add to one task: more than that is a sign it is running away */
typedef struct {
  char title[TITLE_MAX + 1], agent[AGENT_NAME], dir[DIR_MAX + 1], checks[201];
  char brief[TEXT_MAX + 2], accept[TEXT_MAX + 2]; /* one more than allowed: a section ends in a newline until it is trimmed */
  bool has_title, has_brief, has_accept, has_agent, has_dir, has_checks, has_prio, has_status, has_after;
  bool ready, after_replace;
  int64_t prio, parent, after[16];
  int nafter;
} TaskDoc;

static bool valid_agent_name(const char *s) {
  size_t n = strlen(s);
  if (!n || n >= AGENT_NAME || !((s[0] >= 'a' && s[0] <= 'z') || (s[0] >= '0' && s[0] <= '9'))) return false;
  for (size_t i = 0; i < n; i++)
    if (!((s[i] >= 'a' && s[i] <= 'z') || (s[i] >= '0' && s[i] <= '9') || s[i] == '-' || s[i] == '_')) return false;
  return true;
}

static bool set_text(Run *r, char *dst, size_t max, const char *what, const char *s) {
  if (!fits(r, what, s, max)) return false;
  snprintf(dst, max + 1, "%s", s);
  return true;
}

static bool add_after(Run *r, TaskDoc *d, const char *s) { /* "3, 4" or "#3 #4" */
  d->nafter = 0;
  for (const char *p = s; *p; ) {
    while (*p == ' ' || *p == ',' || *p == '#' || *p == '\t') p++;
    if (!*p) break;
    char *end;
    long long v = strtoll(p, &end, 10);
    if (end == p || v <= 0 || d->nafter == 16) {
      fprintf(r->err, "after: task numbers (at most 16), like \"3, 4\"\n");
      return false;
    }
    d->after[d->nafter++] = v;
    p = end;
  }
  return true;
}

static bool set_field(Run *r, TaskDoc *d, const char *key, const char *val) {
  if (!strcmp(key, "title")) return (d->has_title = true), set_text(r, d->title, TITLE_MAX, "the title", val);
  if (!strcmp(key, "prio")) {
    char *end;
    long v = strtol(val, &end, 10);
    if (!*val || *end) { fprintf(r->err, "prio: a number, like 0 or 5\n"); return false; }
    d->has_prio = true;
    d->prio = v;
    return true;
  }
  if (!strcmp(key, "agent")) {
    d->has_agent = true;
    if (*val && !valid_agent_name(val)) { fprintf(r->err, "agent \"%s\": lower case letters, digits, - and _ (a name from agents.txt)\n", val); return false; }
    snprintf(d->agent, sizeof d->agent, "%s", val);
    return true;
  }
  if (!strcmp(key, "dir")) {
    d->has_dir = true;
    for (const char *c = val; *c; c++)
      if ((unsigned char)*c < 32) { fprintf(r->err, "dir: no control characters\n"); return false; }
    return set_text(r, d->dir, DIR_MAX, "the folder", val);
  }
  if (!strcmp(key, "checks")) return (d->has_checks = true), set_text(r, d->checks, 200, "the checks", val);
  if (!strcmp(key, "after")) { d->has_after = d->after_replace = true; return add_after(r, d, val); }
  if (!strcmp(key, "status")) {
    d->has_status = true;
    if (!strcmp(val, "ready")) d->ready = true;
    else if (!strcmp(val, "idea") || !strcmp(val, "proposed")) d->ready = false;
    else if (!strcmp(val, "doing") || !strcmp(val, "done")) d->has_status = false; /* what the dump says of a task that is being worked on: no change */
    else { fprintf(r->err, "status: idea or ready\n"); return false; }
    return true;
  }
  fprintf(r->err, "\"%s\" is not a field of a task (title, status, prio, agent, dir, checks, after, brief, accept)\n", key);
  return false;
}

/* Text in, fields out. Lines before `brief:` and `accept:` are `key: value`; # lines up there are comments. */
static bool parse_doc(Run *r, const char *text, TaskDoc *d) {
  char *sect = NULL;
  size_t used = 0, cap = 0;
  int line = 0;
  if (!memcmp(text, "\xEF\xBB\xBF", 3)) text += 3; /* Notepad's and PowerShell's UTF-8 mark */
  if (!memcmp(text, "\xFF\xFE", 2) || !memcmp(text, "\xFE\xFF", 2)) { fprintf(r->err, "the document is UTF-16: save it as UTF-8\n"); return false; }
  for (const char *p = text; *p; ) {
    const char *e = strchr(p, '\n');
    size_t n = e ? (size_t)(e - p) : strlen(p);
    size_t m = n;
    if (m && p[m - 1] == '\r') m--;
    line++;
    char buf[TEXT_MAX + 200];
    if (m >= sizeof buf) { fprintf(r->err, "line %d is too long\n", line); return false; }
    memcpy(buf, p, m);
    buf[m] = 0;
    p = e ? e + 1 : p + n;
    char *colon = strchr(buf, ':');
    bool head = colon && colon > buf && !strchr(" \t", buf[0]);
    char key[24] = "";
    if (head && (size_t)(colon - buf) < sizeof key) { memcpy(key, buf, (size_t)(colon - buf)); key[colon - buf] = 0; }
    else head = false;
    bool is_brief = head && !strcmp(key, "brief"), is_accept = head && !strcmp(key, "accept");
    if (is_brief || is_accept) {
      sect = is_brief ? d->brief : d->accept;
      (is_brief ? &d->has_brief : &d->has_accept)[0] = true;
      sect[0] = 0;
      used = 0;
      cap = TEXT_MAX + 1;
      char *rest = colon + 1;
      while (*rest == ' ') rest++;
      if (!*rest) continue;
      memmove(buf, rest, strlen(rest) + 1); /* text on the key's own line */
    } else if (sect) {
      /* a line of the section */
    } else {
      if (!buf[0] || buf[0] == '#') continue;
      if (!head) { fprintf(r->err, "line %d: what is \"%s\"? write key: value\n", line, buf); return false; }
      char *val = colon + 1;
      while (*val == ' ' || *val == '\t') val++;
      size_t vl = strlen(val);
      while (vl && (val[vl - 1] == ' ' || val[vl - 1] == '\t')) val[--vl] = 0;
      if (!set_field(r, d, key, val)) { fprintf(r->err, "(line %d)\n", line); return false; }
      continue;
    }
    size_t l = strlen(buf);
    if (used + l + 1 > cap) { fprintf(r->err, "the text is more than %d bytes; say it shorter\n", TEXT_MAX); return false; }
    memcpy(sect + used, buf, l);
    used += l;
    sect[used++] = '\n';
    sect[used] = 0;
  }
  for (int k = 0; k < 2; k++) { /* blank lines around a section are the layout, not the text */
    char *s = k ? d->accept : d->brief;
    size_t n = strlen(s);
    while (n && (s[n - 1] == '\n' || s[n - 1] == ' ')) s[--n] = 0;
    size_t lead = 0;
    while (s[lead] == '\n') lead++;
    if (lead) memmove(s, s + lead, strlen(s + lead) + 1);
    if (strlen(s) > TEXT_MAX) { fprintf(r->err, "the %s is %zu bytes; the most is %d. Say it shorter.\n", k ? "acceptance criteria" : "brief", strlen(s), TEXT_MAX); return false; }
  }
  return true;
}

/* The document of a task, as an editor shows it; id 0: an empty one with the hints. */
static bool dump_doc(Run *r, int64_t id, char *out, size_t cap) {
  char after[16 * 21 + 1] = "";
  bool after_ok = true;
  if (id) {
    sqlite3_stmt *st = prep(r, "SELECT title, status, prio, agent, dir, checks, brief, accept FROM tasks WHERE id=?", "i", id);
    if (!st || sqlite3_step(st) != SQLITE_ROW) { sqlite3_finalize(st); return false; }
    sqlite3_stmt *ds = prep(r, "SELECT blocker FROM deps WHERE task=? ORDER BY blocker", "i", id);
    size_t an = 0;
    int nd = 0;
    while (ds && sqlite3_step(ds) == SQLITE_ROW) {
      if (++nd > 16) { after_ok = false; break; } /* more than a document can hold: leave the line out, so saving it keeps them */
      an += (size_t)snprintf(after + an, sizeof after - an, "%s%lld", an ? ", " : "", (long long)sqlite3_column_int64(ds, 0));
    }
    sqlite3_finalize(ds);
    const char *status = (const char *)sqlite3_column_text(st, 1);
    snprintf(out, cap, "# Edit, save and close. Leave a field empty to clear it. status: idea or ready.\n"
                       "title: %s\nstatus: %s\nprio: %lld\nagent: %s\ndir: %s\nchecks: %s\n%s%s%sbrief:\n%s\naccept:\n%s\n",
             (const char *)sqlite3_column_text(st, 0), !strcmp(status, "proposed") ? "idea" : status, (long long)sqlite3_column_int64(st, 2),
             (const char *)sqlite3_column_text(st, 3), (const char *)sqlite3_column_text(st, 4), (const char *)sqlite3_column_text(st, 5),
             after_ok ? "after: " : "", after_ok ? after : "", after_ok ? "\n" : "",
             (const char *)sqlite3_column_text(st, 6), (const char *)sqlite3_column_text(st, 7));
    sqlite3_finalize(st);
    return true;
  }
  snprintf(out, cap, "# A new task. Save and close to add it; an empty title adds nothing. status: idea or ready.\n"
                     "# agent: a name from agents.txt (empty: the default). dir: where the agent starts. checks: names from checks.txt.\n"
                     "# after: tasks that must be done first, like 3, 4.\n"
                     "title: \nstatus: idea\nprio: 0\nagent: \ndir: \nchecks: \nafter: \nbrief:\n\naccept:\n\n");
  return true;
}

/* Cycles: would id wait, in the end, for itself? */
static bool would_cycle(Run *r, int64_t id, int64_t blocker) {
  return scalar(r, "WITH RECURSIVE up(t) AS (SELECT ? UNION SELECT d.blocker FROM deps d JOIN up ON d.task = up.t) SELECT COUNT(*) FROM up WHERE t = ?", "ii", blocker, id) > 0;
}

/* Makes the task (id 0) or changes it. The rules live here; every way of saying them ends up in this one place. */
static int save_doc_in(Run *r, TaskDoc *d, int64_t id) {
  bool adding = id == 0, person = person_here(r);
  if (adding && !d->title[0]) return fail(r, LB_USAGE, "add: a title is needed");
  if (d->has_title && !d->title[0]) return fail(r, LB_USAGE, "a task needs a title");
  char old_checks[201] = "", old_dir[DIR_MAX + 1] = "", old_status[16] = "proposed";
  bool claimed = false;
  if (!adding) {
    sqlite3_stmt *st = prep(r, "SELECT checks, dir, status, claim_host IS NOT NULL FROM tasks WHERE id=?", "i", id);
    if (!st || sqlite3_step(st) != SQLITE_ROW) { sqlite3_finalize(st); return fail(r, LB_NO_TASK, "no task #%lld", (long long)id); }
    snprintf(old_checks, sizeof old_checks, "%s", (const char *)sqlite3_column_text(st, 0));
    snprintf(old_dir, sizeof old_dir, "%s", (const char *)sqlite3_column_text(st, 1));
    snprintf(old_status, sizeof old_status, "%s", (const char *)sqlite3_column_text(st, 2));
    claimed = sqlite3_column_int(st, 3) != 0;
    sqlite3_finalize(st);
  }
  /* what only a person decides: what is run (checks), where (folder), and that a task is ready to be taken */
  if (d->has_checks && strcmp(d->checks, old_checks)) {
    int crc = LB_OK;
    if (d->checks[0]) { if (!valid_checks(r, d->checks, &crc)) return crc ? crc : LB_USAGE; }
    else if (!person) return fail(r, LB_REFUSED, "only a person changes a task's checks");
  }
  if (!adding && d->has_agent && !person) return fail(r, LB_REFUSED, "only a person changes which agent runs a task");
  if (d->has_dir && strcmp(d->dir, old_dir) && !person) return fail(r, LB_REFUSED, "only a person sets the folder a task starts in");
  bool want_ready = d->has_status && d->ready;
  if (want_ready && !person && !r->self && (adding || strcmp(old_status, "ready"))) {
    if (!adding) return fail(r, LB_REFUSED, "only a person makes a task ready (it stays an idea until you look at it)");
    want_ready = false; /* an agent's new task is an idea */
  }
  if (d->has_status && !adding && !claimed && strcmp(old_status, "done") && (d->ready ? !strcmp(old_status, "ready") : !strcmp(old_status, "proposed"))) d->has_status = false; /* no change */
  for (int k = 0; k < d->nafter; k++) {
    if (d->after[k] == id) return fail(r, LB_USAGE, "#%lld cannot wait for itself", (long long)id);
    if (scalar(r, "SELECT id FROM tasks WHERE id=?", "i", d->after[k]) != d->after[k]) return fail(r, LB_NO_TASK, "--after: no task #%lld", (long long)d->after[k]);
    if (!adding && would_cycle(r, id, d->after[k])) return fail(r, LB_REFUSED, "#%lld already waits for #%lld, so it cannot wait for it", (long long)d->after[k], (long long)id);
  }
  int64_t parent = d->parent;
  if (adding && !person && !r->self) { /* an agent's follow-up: linked to the task it is working on, once, and not too many */
    if (!parent && have_who(r)) parent = scalar_text(r, "SELECT id FROM tasks WHERE claim_host=? AND claim_pane=?", "si", r->env->who_host, (int64_t)r->env->who_pane);
    int64_t same = scalar_text(r, "SELECT id FROM tasks WHERE status<>'done' AND lower(title)=lower(?)", "s", d->title, 0);
    if (same > 0) return fail(r, LB_REFUSED, "#%lld already has that title; add what is new to it with `lb note %lld`", (long long)same, (long long)same);
    if (parent && scalar(r, "SELECT COUNT(*) FROM tasks WHERE parent=?", "i", parent) >= FOLLOWUPS_MAX)
      return fail(r, LB_REFUSED, "#%lld already has %d follow-ups; put the rest in a note on it, a person will sort them", (long long)parent, FOLLOWUPS_MAX);
  }
  if (parent && scalar(r, "SELECT id FROM tasks WHERE id=?", "i", parent) != parent) return fail(r, LB_NO_TASK, "--parent: no task #%lld", (long long)parent);
  int64_t t = now_s(r);
  bool ok = true;
  const char *status = want_ready ? "ready" : "proposed";
  if (adding) {
    ok = exec(r, "INSERT INTO tasks(title, brief, accept, status, prio, created, updated, checks, agent, dir, parent) VALUES(?,?,?,?,?,?,?,?,?,?,?)", "ssssiiisssi",
              d->title, d->brief, d->accept, status, d->prio, t, t, d->checks, d->agent, d->dir, parent);
    id = (int64_t)sqlite3_last_insert_rowid(r->db);
    r->added = id;
    if (ok && !person) ok = exec(r, "UPDATE tasks SET seen=?, unvetted=1 WHERE id=?", "ii", (int64_t)r->self, id); /* nobody has looked at it: the header counts it as new, and a release does not make it ready */
  } else {
    if (ok && d->has_title) ok = exec(r, "UPDATE tasks SET title=? WHERE id=?", "si", d->title, id);
    if (ok && d->has_brief) ok = exec(r, "UPDATE tasks SET brief=? WHERE id=?", "si", d->brief, id);
    if (ok && d->has_accept) ok = exec(r, "UPDATE tasks SET accept=? WHERE id=?", "si", d->accept, id);
    if (ok && d->has_prio) ok = exec(r, "UPDATE tasks SET prio=? WHERE id=?", "ii", d->prio, id);
    if (ok && d->has_agent) ok = exec(r, "UPDATE tasks SET agent=? WHERE id=?", "si", d->agent, id);
    if (ok && d->has_dir) ok = exec(r, "UPDATE tasks SET dir=? WHERE id=?", "si", d->dir, id);
    if (ok && d->has_checks && strcmp(d->checks, old_checks)) ok = exec(r, "UPDATE tasks SET checks=?, check_state=0 WHERE id=?", "si", d->checks, id);
    if (ok && d->has_status && !claimed && strcmp(old_status, "done")) ok = exec(r, "UPDATE tasks SET status=? WHERE id=? AND claim_host IS NULL AND status<>'done'", "si", status, id);
    if (ok) ok = exec(r, "UPDATE tasks SET updated=?, seen=CASE WHEN ? THEN 1 ELSE seen END, unvetted=CASE WHEN ? THEN 0 ELSE unvetted END WHERE id=?", "iiii", t, (int64_t)person, (int64_t)person, id);
    if (ok && d->after_replace) ok = exec(r, "DELETE FROM deps WHERE task=?", "i", id);
  }
  for (int k = 0; ok && k < d->nafter; k++) ok = exec(r, "INSERT OR IGNORE INTO deps(task, blocker) VALUES(?,?)", "ii", id, d->after[k]);
  if (ok && adding && parent) {
    char note[TITLE_MAX + 40];
    snprintf(note, sizeof note, "follow-up #%lld: %s", (long long)id, d->title);
    ok = exec(r, "INSERT INTO findings(task, at, text) VALUES(?,?,?)", "iis", parent, t, note);
    char said[24];
    snprintf(said, sizeof said, "#%lld added", (long long)id);
    if (ok) event(r, parent, "follow-up", said); /* named in the feed: a surface polling `changes` needs no look-up */
  }
  if (ok) event(r, id, adding ? "added" : "edited", adding ? d->title : "");
  if (!ok) return busy(r);
  if (adding) put(&r->out, "#%lld %s%s\n", (long long)id, status, want_ready || !d->ready ? "" : " (a person makes it ready)");
  else put(&r->out, "#%lld edited\n", (long long)id);
  return LB_OK;
}

/* Everything it reads (claimed? title taken? a cycle? how many follow-ups?) is read inside the transaction that writes, so two
 * commands at once cannot both pass a check that one of them breaks. */
static int save_doc(Run *r, TaskDoc *d, int64_t id) {
  if (!begin(r)) return busy(r);
  int rc = save_doc_in(r, d, id);
  end_txn(r, rc == LB_OK);
  return rc;
}

/* The text a --from names: a file, or - for what is piped in. */
static bool read_doc(Run *r, const char *path, char *buf, size_t cap) {
  FILE *f = !strcmp(path, "-") ? stdin : fopen(path, "rb");
  if (!f) { fprintf(r->err, "cannot read %s\n", path); return false; }
  size_t n = fread(buf, 1, cap - 1, f);
  bool big = n == cap - 1 && fgetc(f) != EOF;
  if (f != stdin) fclose(f);
  buf[n] = 0;
  if (big) { fprintf(r->err, "the document is more than %d bytes; say it shorter\n", DOC_MAX); return false; }
  return true;
}

/* The text a person wrote and lb refused: in a file when it can, and in the output either way (the first line says where). */
static void rescue_note(Run *r, const char *text) {
  char path[600] = "";
  if (r->env->rescue && r->env->rescue(r->env->ctx, text, path, sizeof path) == 0)
    fprintf(r->err, "Nothing was saved. Your text is in %s, so it is not lost.\n%s\n", path, text);
  else fprintf(r->err, "Nothing was saved. Your text, so it is not lost:\n%s\n", text);
}

/* lb add TITLE [flags] | lb add --from FILE|- | lb add --open;  lb edit N [flags] | --from FILE|- | --open. */
static int cmd_task(Run *r, int argc, const char *const *argv, bool adding) {
  static TaskDoc d;
  static char text[DOC_MAX + 1];
  memset(&d, 0, sizeof d);
  int64_t id = 0;
  int i = 0;
  if (!adding) {
    if (argc < 2 || !parse_id(argv[0], &id)) return fail(r, LB_USAGE, "usage: lb edit N [--title T] [--brief T] [--accept T] [--prio N] [--check A,B] [--agent X] [--dir D] [--after M] | --from FILE | --open");
    if (scalar(r, "SELECT id FROM tasks WHERE id=?", "i", id) != id) return fail(r, LB_NO_TASK, "no task #%lld", (long long)id);
    i = 1;
  }
  const char *from = NULL;
  bool open_it = false, title_flag = false;
  for (; i < argc; i++) {
    const char *a = argv[i];
    bool more = i + 1 < argc;
    if (!strcmp(a, "--from") && more && !from) from = argv[++i];
    else if (!strcmp(a, "--open")) open_it = true;
    else if (!strcmp(a, "--brief") && more) { d.has_brief = true; if (!set_text(r, d.brief, TEXT_MAX, "the brief", argv[++i])) return LB_USAGE; }
    else if (!strcmp(a, "--accept") && more) { d.has_accept = true; if (!set_text(r, d.accept, TEXT_MAX, "the acceptance criteria", argv[++i])) return LB_USAGE; }
    else if (!strcmp(a, "--check") && more) { if (!set_field(r, &d, "checks", argv[++i])) return LB_USAGE; }
    else if (!strcmp(a, "--agent") && more) { if (!set_field(r, &d, "agent", argv[++i])) return LB_USAGE; }
    else if (!strcmp(a, "--dir") && more) { if (!set_field(r, &d, "dir", argv[++i])) return LB_USAGE; }
    else if (!strcmp(a, "--prio") && more) { d.has_prio = true; d.prio = atoi(argv[++i]); }
    else if (!strcmp(a, "--ready") && adding) { d.has_status = d.ready = true; }
    else if (!strcmp(a, "--parent") && more && adding) {
      if (!parse_id(argv[++i], &d.parent)) return fail(r, LB_USAGE, "--parent takes a task number");
    } else if (!strcmp(a, "--after") && more) {
      int64_t v;
      if (d.nafter == 16 || !parse_id(argv[++i], &v)) return fail(r, LB_USAGE, "--after takes a task number (at most 16)");
      d.after[d.nafter++] = v;
      d.has_after = true; /* flags add; a document replaces the list */
    } else if (!strcmp(a, "--title") && more && !title_flag) { title_flag = true; if (!set_field(r, &d, "title", argv[++i])) return LB_USAGE; }
    else if (adding && !d.has_title && a[0] != '-') { if (!set_field(r, &d, "title", a)) return LB_USAGE; }
    else return fail(r, LB_USAGE, "%s: what is \"%s\"? usage: lb %s %s[--brief T] [--accept T] [--after N] [--prio N] [--agent X] [--ready] | --from FILE | --open",
                     adding ? "add" : "edit", a, adding ? "add" : "edit", adding ? "TITLE|--title T " : "N ");
  }
  if (from || open_it) {
    if (from && open_it) return fail(r, LB_USAGE, "--from and --open are two ways to say the same thing");
    if (d.has_title || d.has_brief || d.has_accept || d.has_checks || d.has_agent || d.has_dir || d.has_prio || d.has_after) return fail(r, LB_USAGE, "say it in the document or in flags, not both");
    if (open_it) {
      if (!r->env->edit_doc) return fail(r, LB_FAILED, "this lb cannot open an editor");
      char start[DOC_MAX / 2];
      if (!dump_doc(r, id, start, sizeof start)) return fail(r, LB_NO_TASK, "no task #%lld", (long long)id);
      int er = r->env->edit_doc(r->env->ctx, start, text, sizeof text);
      if (er == -2) return fail(r, LB_FAILED, "your editor returned at once, so nothing was read: set VISUAL to one that waits (code --wait)");
      if (er < 0) return fail(r, LB_FAILED, "the editor did not finish");
      if (!strcmp(text, start)) { put(&r->out, "%s\n", adding ? "nothing was written, nothing added" : "nothing changed"); return LB_OK; }
    } else if (!read_doc(r, from, text, sizeof text)) return LB_USAGE;
    if (!parse_doc(r, text, &d)) {
      if (open_it) rescue_note(r, text);
      return LB_USAGE;
    }
    if (adding && !d.title[0]) { put(&r->out, "no title: nothing added\n"); return LB_OK; }
    d.after_replace = d.has_after;
  }
  if (!adding && !(d.has_title || d.has_brief || d.has_accept || d.has_checks || d.has_agent || d.has_dir || d.has_prio || d.has_after || d.has_status))
    return fail(r, LB_USAGE, "edit: nothing to change");
  int rc = save_doc(r, &d, id);
  if (rc != LB_OK && open_it) rescue_note(r, text);
  return rc;
}

static int cmd_add(Run *r, int argc, const char *const *argv) { return cmd_task(r, argc, argv, true); }
static int cmd_edit(Run *r, int argc, const char *const *argv) { return cmd_task(r, argc, argv, false); }

#define OPEN_BLOCKERS "(SELECT COUNT(*) FROM deps d JOIN tasks b ON b.id=d.blocker WHERE d.task=t.id AND b.status<>'done')"

static int cmd_ls(Run *r, int argc, const char *const *argv, bool only_next) {
  bool all = false;
  int64_t limit = LS_ROWS;
  for (int i = 0; i < argc; i++) {
    if (!strcmp(argv[i], "--all") && !only_next) all = true;
    else if (!strcmp(argv[i], "--limit") && !only_next && i + 1 < argc && parse_id0(argv[i + 1], &limit)) i++; /* 0: every open task */
    else return fail(r, LB_USAGE, only_next ? "next takes nothing" : "usage: lb ls [--all] [--limit N]");
  }
  sweep(r);
  const char *sql = only_next
    ? "SELECT t.id, t.title, t.status, t.claim_host, t.claim_pane, t.last_seen, t.claimed_at, " OPEN_BLOCKERS " FROM tasks t"
      " WHERE t.status='ready' AND t.claim_host IS NULL AND " OPEN_BLOCKERS "=0 ORDER BY t.prio DESC, t.pos, t.id LIMIT 3"
    : all
    ? "SELECT t.id, t.title, t.status, t.claim_host, t.claim_pane, t.last_seen, t.claimed_at, " OPEN_BLOCKERS " FROM tasks t ORDER BY t.id"
    : "SELECT t.id, t.title, t.status, t.claim_host, t.claim_pane, t.last_seen, t.claimed_at, " OPEN_BLOCKERS " FROM tasks t"
      " WHERE t.status<>'done' ORDER BY CASE t.status WHEN 'doing' THEN 0 WHEN 'ready' THEN 1 ELSE 2 END, (t.status='ready' AND " OPEN_BLOCKERS " > 0), t.prio DESC, t.pos, t.id";
  sqlite3_stmt *st = prep(r, sql, "");
  if (!st) return fail(r, LB_FAILED, "the task log could not be read: %s", sqlite3_errmsg(r->db));
  int n = 0;
  int64_t now = now_s(r);
  int64_t more = 0;
  while (sqlite3_step(st) == SQLITE_ROW) {
    n++;
    if (!all && !only_next && limit && n > limit) { more++; continue; }
    char tmp[TITLE_MAX + 8], who[48] = "", idle[40] = "";
    const char *status = (const char *)sqlite3_column_text(st, 2);
    int64_t blockers = sqlite3_column_int64(st, 7);
    if (sqlite3_column_type(st, 3) != SQLITE_NULL) {
      snprintf(who, sizeof who, "%sp%lld", mine(r, st, 3) ? "you:" : "", (long long)sqlite3_column_int64(st, 4));
      int64_t quiet = now - sqlite3_column_int64(st, 5);
      if (quiet >= IDLE_AFTER_S) {
        char t[16];
        idle_text(quiet, t, sizeof t);
        snprintf(idle, sizeof idle, " (idle %s)", t);
      }
    } else if (blockers && strcmp(status, "done")) {
      snprintf(who, sizeof who, "blocked");
    }
    put(&r->out, "#%lld %-8s %-8s %s%s\n", (long long)sqlite3_column_int64(st, 0), status, who,
        clip((const char *)sqlite3_column_text(st, 1), TITLE_MAX, tmp, sizeof tmp), idle);
  }
  sqlite3_finalize(st);
  if (more) put(&r->out, "... and %lld more (lb ls --limit 0 lists every open task, --all the finished ones too)\n", (long long)more);
  if (!n && only_next) { /* why: what waits, and for what; ideas wait for a person */
    char why[200] = "";
    size_t w = 0;
    int64_t waiting = scalar(r, "SELECT COUNT(*) FROM tasks t WHERE t.status='ready' AND t.claim_host IS NULL AND " OPEN_BLOCKERS " > 0", "");
    int64_t ideas = scalar(r, "SELECT COUNT(*) FROM tasks WHERE status='proposed'", "");
    if (waiting > 0) {
      w += (size_t)snprintf(why + w, sizeof why - w, "; %lld waiting on", (long long)waiting);
      sqlite3_stmt *bs = prep(r, "SELECT DISTINCT b.id FROM deps d JOIN tasks t ON t.id=d.task JOIN tasks b ON b.id=d.blocker"
                                 " WHERE t.status='ready' AND b.status<>'done' ORDER BY b.id LIMIT 3", "");
      for (int k = 0; bs && sqlite3_step(bs) == SQLITE_ROW; k++) w += (size_t)snprintf(why + w, sizeof why - w, "%s #%lld", k ? "," : "", (long long)sqlite3_column_int64(bs, 0));
      sqlite3_finalize(bs);
    }
    if (ideas > 0 && w + 40 < sizeof why) snprintf(why + w, sizeof why - w, "; %lld %s for a person to decide", (long long)ideas, ideas == 1 ? "idea" : "ideas");
    put(&r->out, "nothing is ready to start%s\n", why);
  } else if (!n) put(&r->out, "no tasks\n");
  return LB_OK;
}

static int cmd_show(Run *r, int argc, const char *const *argv) {
  int i = 0;
  bool all = false, newer = false;
  int64_t id = 0;
  for (; i < argc; i++) {
    if (!strcmp(argv[i], "--all")) all = true;
    else if (!strcmp(argv[i], "--new")) newer = true;
    else if (!id && parse_id(argv[i], &id)) continue;
    else return fail(r, LB_USAGE, "usage: lb show N [--all | --new]");
  }
  if (!r->swept) sweep(r);
  if (!id) {
    int k = argc;
    id = task_arg(r, &k, argc, argv);
    if (!id) return LB_USAGE;
  }
  sqlite3_stmt *st = prep(r, "SELECT title, brief, accept, status, summary, summary_at, result, claim_host, claim_pane, last_seen, summary_fid FROM tasks WHERE id=?", "i", id);
  if (!st || sqlite3_step(st) != SQLITE_ROW) {
    sqlite3_finalize(st);
    return fail(r, LB_NO_TASK, "no task #%lld", (long long)id);
  }
  /* --new: what this pane has not read yet. The first read (or one outside a pane) is the whole short read. */
  newer = newer && !all && have_who(r);
  int64_t cur_fid = 0, cur_sumfid = 0;
  bool delta = false;
  /* What the mark will say, taken before anything is read: whatever is written after this is newer than the mark, so at worst
   * it is shown twice and never skipped. */
  int64_t mark_fid = scalar(r, "SELECT COALESCE(MAX(id), 0) FROM findings WHERE task=?", "i", id);
  int64_t mark_ev = scalar(r, "SELECT COALESCE(MAX(id), 0) FROM events", "");
  if (newer) {
    sqlite3_stmt *cs = prep(r, "SELECT fid, sumfid, ev FROM reads WHERE host=? AND pane=? AND task=?", "sii", r->env->who_host, (int64_t)r->env->who_pane, id);
    if (cs && sqlite3_step(cs) == SQLITE_ROW) {
      delta = true;
      cur_fid = sqlite3_column_int64(cs, 0);
      cur_sumfid = sqlite3_column_int64(cs, 1);
      /* Only findings and checkpoints are "just news". Anything else done to the task since (edited, taken over, finished,
       * reopened, released, ...) could change what the agent must do, so it gets the short read again. */
      if (scalar(r, "SELECT COUNT(*) FROM events WHERE task=? AND id>? AND kind NOT IN('note','checkpoint','moved','follow-up')", "ii", id, sqlite3_column_int64(cs, 2)) != 0) delta = false;
    }
    sqlite3_finalize(cs);
  }
  char who[64] = "", t[16], when[16];
  if (sqlite3_column_type(st, 7) != SQLITE_NULL) {
    snprintf(who, sizeof who, ", %spane %lld", mine(r, st, 7) ? "your " : "", (long long)sqlite3_column_int64(st, 8));
    int64_t quiet = now_s(r) - sqlite3_column_int64(st, 9);
    if (quiet >= IDLE_AFTER_S) {
      idle_text(quiet, t, sizeof t);
      size_t n = strlen(who);
      snprintf(who + n, sizeof who - n, " (idle %s)", t);
    }
  }
  put(&r->out, "#%lld %s: %s%s\n", (long long)id, (const char *)sqlite3_column_text(st, 0), (const char *)sqlite3_column_text(st, 3), who);
  if (*sqlite3_column_text(st, 1) && !delta) put(&r->out, "Brief: %s\n", (const char *)sqlite3_column_text(st, 1));
  if (*sqlite3_column_text(st, 2) && !delta) put(&r->out, "Accept: %s\n", (const char *)sqlite3_column_text(st, 2));
  char status_now[16];
  snprintf(status_now, sizeof status_now, "%s", (const char *)sqlite3_column_text(st, 3));
  int64_t summary_at = sqlite3_column_int64(st, 5), summary_fid = sqlite3_column_int64(st, 10);
  char *summary = *sqlite3_column_text(st, 4) ? copy_of((const char *)sqlite3_column_text(st, 4)) : NULL;
  char *result = *sqlite3_column_text(st, 6) ? copy_of((const char *)sqlite3_column_text(st, 6)) : NULL;
  sqlite3_finalize(st);

  st = prep(r, "SELECT b.id, b.status FROM deps d JOIN tasks b ON b.id=d.blocker WHERE d.task=? ORDER BY b.id", "i", id);
  bool first = true;
  while (!delta && st && sqlite3_step(st) == SQLITE_ROW) {
    put(&r->out, "%s#%lld %s", first ? "Needs: " : ", ", (long long)sqlite3_column_int64(st, 0),
        !strcmp((const char *)sqlite3_column_text(st, 1), "done") ? "done" : "open");
    first = false;
  }
  sqlite3_finalize(st);
  if (!first) put(&r->out, "\n");
  bool quiet_read = delta && summary_fid == cur_sumfid;
  if (summary && (!delta || summary_fid != cur_sumfid)) {
    quiet_read = false;
    stamp(summary_at, when, sizeof when);
    put(&r->out, "Summary (%s): %s\n", when, summary);
  }
  free(summary);

  int64_t total = scalar(r, "SELECT COUNT(*) FROM findings WHERE task=? AND id<=?", "ii", id, mark_fid);
  int64_t fresh = all ? total : scalar(r, "SELECT COUNT(*) FROM findings WHERE task=? AND id>? AND id<=?", "iii", id, delta ? cur_fid : summary_fid, mark_fid);
  int64_t shown = all || fresh <= SHOWN_FINDINGS ? fresh : SHOWN_FINDINGS; /* never more than the plain read */
  if (delta && fresh) {
    quiet_read = false;
    if (shown == fresh) put(&r->out, "New findings (%lld):\n", (long long)fresh);
    else put(&r->out, "New findings (last %lld of %lld; `lb show %lld --all` for the rest):\n", (long long)shown, (long long)fresh, (long long)id);
  } else if (total && !delta) {
    if (shown == total) put(&r->out, "Findings (%lld):\n", (long long)total);
    else put(&r->out, "Findings (last %lld of %lld; `lb show %lld --all` for the rest):\n", (long long)shown, (long long)total, (long long)id);
  }
  if (shown) {
    st = prep(r, "SELECT at, text FROM (SELECT id, at, text FROM findings WHERE task=? AND id<=? ORDER BY id DESC LIMIT ?) ORDER BY id", "iii", id, mark_fid, shown);
    while (st && sqlite3_step(st) == SQLITE_ROW) {
      stamp(sqlite3_column_int64(st, 0), when, sizeof when);
      put(&r->out, " %s %s\n", when, (const char *)sqlite3_column_text(st, 1));
    }
    sqlite3_finalize(st);
  }
  if (result) put(&r->out, "Result: %s\n", result); /* a result only changes with a status change, which is a full read */
  free(result);
  if (delta && quiet_read) put(&r->out, "Nothing new since your last read.\n");
  if (newer) /* a failed write only means the next --new reads more */
    exec(r, "INSERT OR REPLACE INTO reads(host, pane, task, fid, sumfid, status, ev) VALUES(?,?,?,?,?,?,?)", "siiiisi",
         r->env->who_host, (int64_t)r->env->who_pane, id, mark_fid, summary_fid, status_now, mark_ev);
  return LB_OK;
}

/* Reordering. A column is the tasks with one status. Their order is priority, then `pos`, then number; a card dropped between two
 * others gets a pos between theirs (and their priority, so that the drop is not undone by a higher one). Positions are reals:
 * when two neighbours get too close the whole column is numbered again, which keeps the order. */
#define MOVE_MAX 4096
typedef struct { int64_t id; int64_t prio; double pos; } Slot;

static int cmd_move(Run *r, int argc, const char *const *argv) {
  const char *usage = "usage: lb move N --before M | --after M | --top | --bottom";
  int64_t id = 0, anchor = 0;
  int mode = 0; /* 1 before, 2 after, 3 top, 4 bottom */
  for (int i = 0; i < argc; i++) {
    if (!strcmp(argv[i], "--top") && !mode) mode = 3;
    else if (!strcmp(argv[i], "--bottom") && !mode) mode = 4;
    else if ((!strcmp(argv[i], "--before") || !strcmp(argv[i], "--after")) && !mode && i + 1 < argc && parse_id(argv[i + 1], &anchor)) {
      mode = !strcmp(argv[i], "--before") ? 1 : 2;
      i++;
    } else if (!id && parse_id(argv[i], &id)) continue;
    else return fail(r, LB_USAGE, "%s", usage);
  }
  if (!id || !mode) return fail(r, LB_USAGE, "%s", usage);
  if (id == anchor) return fail(r, LB_USAGE, "#%lld cannot go before or after itself", (long long)id);
  if (!begin(r)) return busy(r);
  static Slot col[MOVE_MAX];
  int n = 0, rc = LB_OK;
  char status[16] = "";
  int64_t own_prio = 0;
  sqlite3_stmt *st = prep(r, "SELECT status, prio FROM tasks WHERE id=?", "i", id);
  if (!st || sqlite3_step(st) != SQLITE_ROW) rc = fail(r, LB_NO_TASK, "no task #%lld", (long long)id);
  else {
    snprintf(status, sizeof status, "%s", (const char *)sqlite3_column_text(st, 0));
    own_prio = sqlite3_column_int64(st, 1);
  }
  sqlite3_finalize(st);
  if (rc == LB_OK && !strcmp(status, "done")) rc = fail(r, LB_REFUSED, "#%lld is done: finished tasks are ordered by when they finished", (long long)id);
  if (rc == LB_OK) { /* the column without the task itself */
    if (scalar_text(r, "SELECT COUNT(*) FROM tasks WHERE status=?", "s", status, 0) > MOVE_MAX)
      rc = fail(r, LB_REFUSED, "more than %d tasks are %s: too many to order by hand", MOVE_MAX, status);
  }
  if (rc == LB_OK) {
    /* ready tasks that wait for others are a group of their own, as on the board (the other columns have no such split): only the
     * same group is the neighbourhood */
    int64_t waiting = scalar(r, "SELECT t.status='ready' AND " OPEN_BLOCKERS " > 0 FROM tasks t WHERE t.id=?", "i", id) > 0;
    st = prep(r, "SELECT t.id, t.prio, t.pos FROM tasks t WHERE t.status=? AND t.id<>? AND (t.status='ready' AND " OPEN_BLOCKERS " > 0) = ?"
                   " ORDER BY t.prio DESC, t.pos, t.id", "sii", status, id, waiting);
    while (st && sqlite3_step(st) == SQLITE_ROW && n < MOVE_MAX) {
      col[n].id = sqlite3_column_int64(st, 0);
      col[n].prio = sqlite3_column_int64(st, 1);
      col[n].pos = sqlite3_column_double(st, 2);
      n++;
    }
    sqlite3_finalize(st);
  }
  int at = 0; /* the task goes in front of col[at] */
  if (rc == LB_OK) {
    if (mode == 3) at = 0;
    else if (mode == 4) at = n;
    else {
      int a = -1;
      for (int i = 0; i < n; i++) if (col[i].id == anchor) a = i;
      if (a < 0) rc = fail(r, LB_REFUSED, "#%lld is not in the same column as #%lld (%s)", (long long)anchor, (long long)id, status);
      else at = mode == 1 ? a : a + 1;
    }
  }
  if (rc == LB_OK) {
    for (int attempt = 0; attempt < 2; attempt++) {
      const Slot *p = at > 0 ? &col[at - 1] : NULL, *q = at < n ? &col[at] : NULL;
      /* the priority of the side the card was dropped on: before M, M's; after M, M's; the top and the bottom, the end's */
      int64_t prio = (mode == 1 || mode == 3) ? (q ? q->prio : p ? p->prio : own_prio) : (p ? p->prio : q ? q->prio : own_prio);
      bool lo = p && p->prio == prio, hi = q && q->prio == prio;
      double pos = lo && hi ? (p->pos + q->pos) / 2 : lo ? p->pos + 1024 : hi ? q->pos - 1024 : 1024;
      if (lo && hi && !(q->pos - p->pos > 1e-6)) { /* too close to split again: number the column afresh, then look again */
        for (int i = 0; i < n; i++) {
          col[i].pos = (i + 1) * 1024.0;
          if (!exec(r, "UPDATE tasks SET pos=? WHERE id=?", "di", col[i].pos, col[i].id)) rc = fail(r, LB_FAILED, "could not move: %s", sqlite3_errmsg(r->db));
        }
        if (rc != LB_OK) break;
        continue;
      }
      if (exec(r, "UPDATE tasks SET prio=?, pos=?, updated=? WHERE id=?", "idii", prio, pos, now_s(r), id)) {
        char what[40];
        snprintf(what, sizeof what, "%s", mode == 3 ? "to the top" : mode == 4 ? "to the bottom" : mode == 1 ? "before" : "after");
        if (anchor) {
          char ev[64];
          snprintf(ev, sizeof ev, "%s #%lld", what, (long long)anchor);
          event(r, id, "moved", ev);
          put(&r->out, "#%lld moved %s #%lld\n", (long long)id, what, (long long)anchor);
        } else {
          event(r, id, "moved", what);
          put(&r->out, "#%lld moved %s\n", (long long)id, what);
        }
      } else {
        rc = fail(r, LB_FAILED, "could not move: %s", sqlite3_errmsg(r->db));
      }
      break;
    }
  }
  end_txn(r, rc == LB_OK);
  return rc;
}

/* Triage: what was imported and nobody has looked at. `lb triage` lists, `lb triage N` or `--all` says it was looked at (making it
 * ready, proposing it or editing it does too). Nothing here changes a task's place. */
/* lb prune --older 90d [--yes]: the log only grows, so a person can cut the finished tasks that are older than that, with their
 * findings, waits and events. Without --yes it only says what it would remove. Open tasks are never touched. */
static int cmd_prune(Run *r, int argc, const char *const *argv) {
  const char *usage = "usage: lb prune --older 90d [--yes]   (d days, w weeks; a person runs it, and without --yes it only counts)";
  int64_t days = 0;
  bool yes = false;
  for (int i = 0; i < argc; i++) {
    if (!strcmp(argv[i], "--yes")) yes = true;
    else if (!strcmp(argv[i], "--older") && i + 1 < argc && !days) {
      char *end;
      long v = strtol(argv[++i], &end, 10);
      if (v <= 0 || v > 36500 || (*end && strcmp(end, "d") && strcmp(end, "w")) ) return fail(r, LB_USAGE, "%s", usage);
      days = *end == 'w' ? v * 7 : v;
    } else return fail(r, LB_USAGE, "%s", usage);
  }
  if (!days) return fail(r, LB_USAGE, "%s", usage);
  if (days < 7) return fail(r, LB_USAGE, "prune: at least 7 days (a task finished this week is still news)");
  if (!person_here(r)) return fail(r, LB_REFUSED, "only a person prunes the log");
  if (!begin(r)) return busy(r);
  int64_t cutoff = now_s(r) - days * 86400;
  /* The set is fixed once, first: deleting the events would otherwise change when a task counts as finished. The newest task
   * stays, so that a number is never given out twice (a follow-up's parent, a note, a commit message may still say it). */
  bool ok = exec(r, "CREATE TEMP TABLE IF NOT EXISTS prune_ids(id INTEGER PRIMARY KEY)", "") && exec(r, "DELETE FROM temp.prune_ids", "") &&
            exec(r, "INSERT INTO temp.prune_ids SELECT t.id FROM tasks t WHERE t.status='done' AND t.id < (SELECT MAX(id) FROM tasks)"
                    " AND COALESCE((SELECT MAX(e.at) FROM events e WHERE e.task=t.id AND e.kind='done'), t.updated) < ?", "i", cutoff);
  int64_t n = ok ? scalar(r, "SELECT COUNT(*) FROM temp.prune_ids", "") : -1;
  int64_t findings = ok ? scalar(r, "SELECT COUNT(*) FROM findings WHERE task IN (SELECT id FROM temp.prune_ids)", "") : -1;
  if (n < 0 || findings < 0) ok = false;
  if (ok && yes && n > 0) {
    static const char *const sql[] = {
      "DELETE FROM findings WHERE task IN (SELECT id FROM temp.prune_ids)", "DELETE FROM events WHERE task IN (SELECT id FROM temp.prune_ids)",
      "DELETE FROM deps WHERE task IN (SELECT id FROM temp.prune_ids) OR blocker IN (SELECT id FROM temp.prune_ids)",
      "DELETE FROM reads WHERE task IN (SELECT id FROM temp.prune_ids)", "UPDATE tasks SET parent=0 WHERE parent IN (SELECT id FROM temp.prune_ids)",
      "DELETE FROM tasks WHERE id IN (SELECT id FROM temp.prune_ids)" };
    for (size_t k = 0; ok && k < sizeof sql / sizeof sql[0]; k++) ok = exec(r, sql[k], "");
  }
  if (ok) exec(r, "DROP TABLE IF EXISTS temp.prune_ids", "");
  if (!ok) {
    int rc = fail(r, LB_FAILED, "the task log is busy or cannot be written: %s", sqlite3_errmsg(r->db)); /* said before the rollback wipes the message */
    end_txn(r, false);
    return rc;
  }
  end_txn(r, true);
  if (!n) put(&r->out, "nothing finished more than %lld days ago\n", (long long)days);
  else if (yes) put(&r->out, "removed %lld finished tasks and %lld findings older than %lld days\n", (long long)n, (long long)findings, (long long)days);
  else put(&r->out, "would remove %lld finished tasks and %lld findings older than %lld days; add --yes to do it\n", (long long)n, (long long)findings, (long long)days);
  return LB_OK;
}

static int cmd_triage(Run *r, int argc, const char *const *argv) {
  if (argc == 0) {
    /* what an agent proposed comes grouped under the task it came from, so it reads as one thread */
    sqlite3_stmt *st = prep(r, "SELECT id, title, parent FROM tasks WHERE seen=0 AND status<>'done' ORDER BY parent, id LIMIT 30", "");
    int n = 0;
    int64_t group = 0;
    while (st && sqlite3_step(st) == SQLITE_ROW) {
      char tmp[TITLE_MAX + 8];
      int64_t parent = sqlite3_column_int64(st, 2);
      n++;
      if (parent && parent != group) put(&r->out, "follow-ups under #%lld:\n", (long long)parent);
      group = parent;
      put(&r->out, "%s#%lld %s\n", parent ? "  " : "", (long long)sqlite3_column_int64(st, 0), clip((const char *)sqlite3_column_text(st, 1), TITLE_MAX, tmp, sizeof tmp));
    }
    sqlite3_finalize(st);
    if (!n) put(&r->out, "nothing new to look at\n");
    return LB_OK;
  }
  int64_t id = 0;
  if (argc != 1 || (strcmp(argv[0], "--all") && !parse_id(argv[0], &id))) return fail(r, LB_USAGE, "usage: lb triage [N | --all]");
  if (id && scalar(r, "SELECT id FROM tasks WHERE id=?", "i", id) != id) return fail(r, LB_NO_TASK, "no task #%lld", (long long)id);
  bool ok = id ? exec(r, "UPDATE tasks SET seen=1, unvetted=0 WHERE id=?", "i", id) : exec(r, "UPDATE tasks SET seen=1, unvetted=0 WHERE seen=0 OR unvetted=1", "");
  if (!ok) return busy(r);
  put(&r->out, "%s looked at\n", id ? "task" : "all");
  return LB_OK;
}

/* A short task in one command: make it, take it, and get on with it. The pane is the one that runs it, so there is no brief to write
 * and read back: the title is the task. The usual `lb done RESULT` ends it. */
static int cmd_start(Run *r, int argc, const char *const *argv);
static int cmd_do(Run *r, int argc, const char *const *argv) {
  if (argc < 1) return fail(r, LB_USAGE, "usage: lb do TITLE [--brief T] [--accept T] [--prio N]");
  if (!have_who(r)) return fail(r, LB_FAILED, "do claims the task for the pane you are in, and BERTH_HOST / BERTH_PANE are not set: run it inside a Berth pane, or use lb add");
  const char *args[40];
  int n = 0;
  for (int i = 0; i < argc && n < 38; i++) {
    if (!strcmp(argv[i], "--ready") || !strcmp(argv[i], "--after") || !strcmp(argv[i], "--from") || !strcmp(argv[i], "--open") || !strcmp(argv[i], "--parent")) return fail(r, LB_USAGE, "do: %s makes no sense here (a short task, and it starts now): use lb add", argv[i]);
    args[n++] = argv[i];
  }
  args[n++] = "--ready";
  int64_t busy_on = scalar_text(r, "SELECT id FROM tasks WHERE claim_host=? AND claim_pane=?", "si", r->env->who_host, (int64_t)r->env->who_pane);
  if (busy_on > 0) /* before anything is made, or a refused start would leave a task nobody asked for */
    return fail(r, LB_REFUSED, "this pane is still on #%lld: `lb done` or `lb release` it first", (long long)busy_on);
  r->added = 0;
  r->self = true;
  r->terse = true;
  int rc = cmd_add(r, n, args);
  r->self = false;
  if (rc != LB_OK || !r->added) return rc ? rc : LB_FAILED;
  r->out.n = 0; /* the line of `add` says nothing `start` will not */
  char num[24];
  snprintf(num, sizeof num, "%lld", (long long)r->added);
  const char *sargs[1] = { num };
  rc = cmd_start(r, 1, sargs);
  if (rc != LB_OK) {
    exec(r, "UPDATE tasks SET status='proposed' WHERE id=? AND claim_host IS NULL", "i", r->added); /* nobody started it: an idea, not something for the next agent to take */
    put(&r->out, "#%lld was made (an idea) but not started: lb start %lld\n", (long long)r->added, (long long)r->added);
  }
  return rc;
}

/* What happened since a change number. Cheap on purpose: no liveness check, nothing written. A surface keeps the number it was
 * given and asks again, so it never has to read the whole log. */
static int cmd_changes(Run *r, int argc, const char *const *argv) {
  int64_t since = -1;
  for (int i = 0; i < argc; i++) {
    if (!strcmp(argv[i], "--since") && i + 1 < argc && parse_id0(argv[i + 1], &since)) i++;
    else return fail(r, LB_USAGE, "usage: lb changes [--since N]");
  }
  int64_t now = scalar(r, "SELECT COALESCE(MAX(id), 0) FROM events", "");
  if (now < 0) return fail(r, LB_FAILED, "the task log could not be read: %s", sqlite3_errmsg(r->db));
  put(&r->out, "change %lld\n", (long long)now);
  if (since > now) { /* a log that is older than the caller's number: it was replaced or restored */
    put(&r->out, "reset: this log is older than %lld, read everything again\n", (long long)since);
    return LB_OK;
  }
  if (since < 0 || since == now) return LB_OK;
  sqlite3_stmt *st = prep(r, "SELECT id, task, kind, detail FROM events WHERE id>? ORDER BY id LIMIT ?", "ii", since, (int64_t)CHANGES_MAX);
  int64_t last = since;
  while (st && sqlite3_step(st) == SQLITE_ROW) {
    char d[64];
    const char *src = (const char *)sqlite3_column_text(st, 3);
    size_t n = 0;
    for (; src[n] && n < 60; n++) d[n] = (unsigned char)src[n] < 0x20 || src[n] == 0x7f ? ' ' : src[n];
    while (src[n] && n && ((unsigned char)src[n] & 0xC0) == 0x80) n--; /* do not cut a character in two */
    d[n] = 0;
    for (size_t k = 0; k + 1 < n; k++) /* C1 controls (U+0080..U+009F) are CSI and friends on some terminals */
      if ((unsigned char)d[k] == 0xC2 && (unsigned char)d[k + 1] < 0xA0 && (unsigned char)d[k + 1] >= 0x80) d[k] = d[k + 1] = ' ';
    last = sqlite3_column_int64(st, 0);
    put(&r->out, "%lld #%lld %s%s%s\n", (long long)last, (long long)sqlite3_column_int64(st, 1), (const char *)sqlite3_column_text(st, 2), n ? " " : "", d);
  }
  sqlite3_finalize(st);
  if (last < now) put(&r->out, "more: lb changes --since %lld\n", (long long)last);
  return LB_OK;
}

/* A claim of ours or of nobody's, or one the caller means to take. Called in a transaction. */
static int cmd_start(Run *r, int argc, const char *const *argv) {
  int64_t id = 0;
  bool takeover = false;
  for (int i = 0; i < argc; i++) {
    if (!strcmp(argv[i], "--takeover")) takeover = true;
    else if (!id && parse_id(argv[i], &id)) continue;
    else return fail(r, LB_USAGE, "usage: lb start N [--takeover]");
  }
  if (!id) return fail(r, LB_USAGE, "usage: lb start N [--takeover]");
  if (!have_who(r))
    return fail(r, LB_FAILED, "start claims a task for the pane you are in, and BERTH_HOST / BERTH_PANE are not set: run it inside a Berth pane");
  static LiveSet set; /* big; the program runs one command */
  gather(r, &set, r->env->who_session);
  if (!begin(r)) return busy(r);
  reconcile(r, &set);
  int rc = LB_OK;
  sqlite3_stmt *st = prep(r, "SELECT status, claim_host, claim_pane, title, " OPEN_BLOCKERS " FROM tasks t WHERE id=?", "i", id);
  if (!st || sqlite3_step(st) != SQLITE_ROW) {
    rc = fail(r, LB_NO_TASK, "no task #%lld", (long long)id);
  } else {
    const char *status = (const char *)sqlite3_column_text(st, 0);
    bool claimed = sqlite3_column_type(st, 1) != SQLITE_NULL;
    if (claimed && mine(r, st, 1)) {
      /* ours already: nothing changes, and that is the answer */
      exec(r, "DELETE FROM reads WHERE host=? AND pane=?", "si", r->env->who_host, (int64_t)r->env->who_pane); /* a fresh agent here reads everything */
    } else if (!strcmp(status, "done")) {
      rc = fail(r, LB_REFUSED, "#%lld is done", (long long)id);
    } else if (!strcmp(status, "proposed")) {
      rc = fail(r, LB_REFUSED, "#%lld is only proposed: a person marks it ready first (lb ready %lld)", (long long)id, (long long)id);
    } else if (sqlite3_column_int64(st, 4) > 0) {
      rc = fail(r, LB_REFUSED, "#%lld waits for other tasks (lb show %lld)", (long long)id, (long long)id);
    } else if (claimed && !takeover) {
      rc = fail(r, LB_REFUSED, "#%lld is being worked on in pane %lld. Pick another with `lb next`, or take it over with --takeover if you know it is stuck",
                (long long)id, (long long)sqlite3_column_int64(st, 2));
    }
  }
  sqlite3_finalize(st);
  if (rc == LB_OK) {
    /* one task per pane: the index would refuse, but say it in words */
    int64_t mine_other = 0;
    sqlite3_stmt *o = prep(r, "SELECT id FROM tasks WHERE claim_host=? AND claim_pane=? AND id<>?", "sii", r->env->who_host,
                           (int64_t)r->env->who_pane, id);
    if (o && sqlite3_step(o) == SQLITE_ROW) mine_other = sqlite3_column_int64(o, 0);
    sqlite3_finalize(o);
    if (mine_other) {
      rc = fail(r, LB_REFUSED, "this pane is still on #%lld: `lb done` or `lb release` it first", (long long)mine_other);
    } else {
      int64_t t = now_s(r);
      bool ok = exec(r, "UPDATE tasks SET claim_host=?, claim_pane=?, claim_session=?, claim_ev=(SELECT COALESCE(MAX(id), 0) + 1 FROM events), claimed_at=?, last_seen=?, status='doing',"
                     " seen=1, updated=? WHERE id=?",
                     "sisiiii", r->env->who_host, (int64_t)r->env->who_pane, r->env->who_session, t, t, t, id);
      if (ok) exec(r, "DELETE FROM reads WHERE host=? AND pane=?", "si", r->env->who_host, (int64_t)r->env->who_pane); /* a new claim reads everything */
      if (ok) event(r, id, "started", takeover ? "taken over" : "");
      else rc = fail(r, LB_FAILED, "could not claim: %s", sqlite3_errmsg(r->db));
    }
  }
  end_txn(r, rc == LB_OK);
  if (rc != LB_OK) return rc;
  /* The pane may have died while we wrote: look again, and let go of what is not real. */
  gather(r, &set, r->env->who_session);
  if (begin(r)) {
    reconcile(r, &set);
    end_txn(r, true);
  }
  if (scalar(r, "SELECT COUNT(*) FROM tasks WHERE id=? AND claim_host IS NOT NULL", "i", id) != 1) /* the pane died while we wrote: not ours any more */
    return fail(r, LB_FAILED, "#%lld was let go: its pane is gone", (long long)id);
  r->swept = true;
  tell_tab(r, "working", "", id);
  put(&r->out, "#%lld is yours.%s\n", (long long)id, r->terse ? " Brief and findings: lb show" : "");
  if (!r->terse) { /* the short read comes with the claim: no second call, and it counts as read, so `lb show --new` has only news */
    char num[24];
    snprintf(num, sizeof num, "%lld", (long long)id);
    const char *sa[2] = { num, "--new" }; /* the first --new read is the whole short read, and marks it read */
    cmd_show(r, 2, sa);
  }
  fire_hook(r, "start", id);
  return LB_OK;
}

/* note, checkpoint, done, release: they all act on one task and may need its claim to be ours. */
typedef enum { ACT_NOTE, ACT_CHECKPOINT, ACT_DONE, ACT_RELEASE } Act;

/* What changed in the folder, from git itself: nothing a model has to write, and nothing it can get wrong. Quietly nothing if git or a
 * repository is not there. The text is git's own count line, never a file name. */
static void capture_facts(Run *r, char *out, size_t cap) {
  out[0] = 0;
  if ((!r->env->run_quiet && !r->env->run_check) || cap < 40) return;
  const char *const argv[4] = { "git", "diff", "--shortstat", "HEAD" };
  char got[256];
  got[0] = 0;
  if (run_internal(r, argv, 4, got, sizeof got - 1, 10) != 0) return;
  got[sizeof got - 1] = 0;
  size_t a = 0, b = strlen(got);
  while (a < b && isspace((unsigned char)got[a])) a++;
  while (b > a && isspace((unsigned char)got[b - 1])) b--;
  if (b == a) return;
  for (size_t i = a; i < b; i++) /* one line of plain text... */
    if ((unsigned char)got[i] < 0x20 || (unsigned char)got[i] > 0x7e) return;
  got[b] = 0;
  if (!isdigit((unsigned char)got[a]) || !strstr(got + a, " changed")) return; /* ...that is git's count ("3 files changed, ..."), not a warning */
  snprintf(out, cap, "changes: %.*s", (int)(b - a), got + a);
}

static int cmd_act(Run *r, Act act, int argc, const char *const *argv) {
  static const char *const names[] = { "note", "checkpoint", "done", "release" };
  static const char *const needs[] = { "TEXT", "SUMMARY", "RESULT", "" };
  int i = 0;
  sweep(r);
  int64_t id = task_arg(r, &i, argc, argv);
  if (!id) return LB_USAGE;
  const char *text = i < argc ? argv[i++] : "";
  if (i < argc) return fail(r, LB_USAGE, "%s: one text, in quotes. usage: lb %s [N] %s", names[act], names[act], needs[act]);
  if (act != ACT_RELEASE && !*text) return fail(r, LB_USAGE, "%s: say what: lb %s [N] %s", names[act], names[act], needs[act]);
  if (!fits(r, "the text", text, TEXT_MAX)) return LB_USAGE;
  if (act == ACT_DONE && !r->no_check) { /* the checks first: a task is not done because somebody says so */
    bool ran, was_done;
    int crc = run_checks(r, id, &ran, &was_done);
    if (crc) return crc;
  }

  char facts[300];
  facts[0] = 0;
  if (act == ACT_DONE && have_who(r)) capture_facts(r, facts, sizeof facts); /* outside the transaction: git may take a moment */
  if (!begin(r)) return busy(r);
  /* the checks and the write are one transaction: a claim made a moment ago is seen */
  sqlite3_stmt *st = prep(r, "SELECT status, claim_host, claim_pane FROM tasks WHERE id=?", "i", id);
  if (!st || sqlite3_step(st) != SQLITE_ROW) {
    sqlite3_finalize(st);
    end_txn(r, false);
    return fail(r, LB_NO_TASK, "no task #%lld", (long long)id);
  }
  bool claimed = sqlite3_column_type(st, 1) != SQLITE_NULL, is_mine = claimed && mine(r, st, 1);
  bool is_done = !strcmp((const char *)sqlite3_column_text(st, 0), "done");
  int64_t other_pane = sqlite3_column_int64(st, 2);
  sqlite3_finalize(st);
  if (claimed && !is_mine && act != ACT_NOTE && !(act == ACT_RELEASE && r->force)) {
    end_txn(r, false);
    return fail(r, LB_REFUSED, "#%lld belongs to pane %lld, not to this one. If it is stuck: lb start %lld --takeover", (long long)id,
                (long long)other_pane, (long long)id);
  }
  if (is_done && act != ACT_NOTE) {
    end_txn(r, false);
    return fail(r, LB_REFUSED, "#%lld is already done", (long long)id);
  }
  int64_t t = now_s(r);
  bool ok = true;
  const char *line = "";
  switch (act) {
    case ACT_NOTE:
      ok = exec(r, "INSERT INTO findings(task, at, text) VALUES(?,?,?)", "iis", id, t, text);
      line = "noted";
      break;
    case ACT_CHECKPOINT:
      ok = exec(r, "INSERT INTO findings(task, at, text) VALUES(?,?,?)", "iis", id, t, "checkpoint: summary replaced the earlier findings in the short read") &&
           exec(r, "UPDATE tasks SET summary=?, summary_at=?, summary_fid=? WHERE id=?", "siii", text, t, (int64_t)sqlite3_last_insert_rowid(r->db), id);
      line = "checkpointed: the next session reads the summary, not the earlier findings";
      break;
    case ACT_DONE:
      ok = exec(r, "UPDATE tasks SET status='done', result=?, claim_host=NULL, claim_pane=NULL, claim_session=NULL, claimed_at=NULL, last_seen=NULL WHERE id=?", "si", text, id);
      if (ok && facts[0] && is_mine) ok = exec(r, "INSERT INTO findings(task, at, text) VALUES(?,?,?)", "iis", id, t, facts);
      line = "done";
      break;
    case ACT_RELEASE:
      ok = exec(r, "UPDATE tasks SET status=CASE WHEN status='doing' THEN (CASE WHEN unvetted THEN 'proposed' ELSE 'ready' END) ELSE status END, claim_host=NULL, claim_pane=NULL,"
                   " claim_session=NULL, claimed_at=NULL, last_seen=NULL WHERE id=?", "i", id);
      line = "released";
      break;
  }
  if (ok && is_mine && act != ACT_DONE && act != ACT_RELEASE) ok = exec(r, "UPDATE tasks SET last_seen=? WHERE id=?", "ii", t, id);
  if (ok) ok = exec(r, "UPDATE tasks SET updated=? WHERE id=?", "ii", t, id);
  if (ok) event(r, id, names[act], act == ACT_RELEASE ? "" : text);
  end_txn(r, ok);
  if (!ok) return busy(r);
  if (is_mine && act == ACT_DONE) tell_tab(r, "done", "", id);
  if (is_mine && act == ACT_RELEASE) tell_tab(r, "idle", "", 0);
  put(&r->out, "#%lld %s\n", (long long)id, line);
  if (act == ACT_DONE) fire_hook(r, "done", id);
  if (act == ACT_RELEASE) fire_hook(r, "release", id);
  return LB_OK;
}

/* Silent: it runs from a hook on every tool call. */
static int cmd_touch(Run *r) {
  if (!have_who(r)) return LB_OK;
  exec(r, "UPDATE tasks SET last_seen=? WHERE claim_host=? AND claim_pane=?", "isi", now_s(r), r->env->who_host, (int64_t)r->env->who_pane);
  return LB_OK;
}

static int cmd_set(Run *r, int argc, const char *const *argv, const char *status) {
  int64_t id;
  if (argc != 1 || !parse_id(argv[0], &id)) return fail(r, LB_USAGE, "usage: lb %s N", status);
  if (!strcmp(status, "ready") && !person_here(r)) return fail(r, LB_REFUSED, "only a person makes a task ready: it stays an idea until you look at it");
  if (!begin(r)) return busy(r);
  sqlite3_stmt *st = prep(r, "SELECT status, claim_host IS NOT NULL FROM tasks WHERE id=?", "i", id);
  int rc = LB_OK;
  if (!st || sqlite3_step(st) != SQLITE_ROW) rc = fail(r, LB_NO_TASK, "no task #%lld", (long long)id);
  else if (sqlite3_column_int(st, 1)) rc = fail(r, LB_REFUSED, "#%lld is being worked on; it cannot be moved back", (long long)id);
  else if (!strcmp((const char *)sqlite3_column_text(st, 0), "done")) rc = fail(r, LB_REFUSED, "#%lld is done", (long long)id);
  sqlite3_finalize(st);
  if (rc == LB_OK) {
    exec(r, "UPDATE tasks SET status=?, updated=?, seen=1, unvetted=0 WHERE id=?", "sii", status, now_s(r), id); /* a person decided: no longer new */
    event(r, id, status, "");
    put(&r->out, "#%lld %s\n", (long long)id, status);
  }
  end_txn(r, rc == LB_OK);
  return rc;
}

/* A finished task comes back as ready. What it found stays in its findings, so the next one starts from them. */
static int cmd_reopen(Run *r, int argc, const char *const *argv) {
  int64_t id;
  if (argc != 1 || !parse_id(argv[0], &id)) return fail(r, LB_USAGE, "usage: lb reopen N");
  if (!person_here(r)) return fail(r, LB_REFUSED, "only a person reopens a task: it would be ready for any agent to take");
  if (!begin(r)) return busy(r);
  sqlite3_stmt *st = prep(r, "SELECT status FROM tasks WHERE id=?", "i", id);
  int rc = LB_OK;
  if (!st || sqlite3_step(st) != SQLITE_ROW) rc = fail(r, LB_NO_TASK, "no task #%lld", (long long)id);
  else if (strcmp((const char *)sqlite3_column_text(st, 0), "done")) rc = fail(r, LB_REFUSED, "#%lld is not done", (long long)id);
  sqlite3_finalize(st);
  if (rc == LB_OK) {
    exec(r, "UPDATE tasks SET status='ready', check_state=0, updated=? WHERE id=?", "ii", now_s(r), id);
    event(r, id, "reopened", "");
    put(&r->out, "#%lld ready (reopened)\n", (long long)id);
  }
  end_txn(r, rc == LB_OK);
  return rc;
}

/* ------------------------------------------------------------------ import */
/* lb import URL [--ready]: the issue or work item becomes a card (an idea, or ready). The same link again updates
 * that card instead of making another, unless somebody is working on it. gh and az are the person's own, with their
 * own sign-in. What the issue says is stored as the brief, marked as text from outside. */
static int cmd_import(Run *r, int argc, const char *const *argv) {
  const char *link = NULL;
  bool ready = false;
  for (int i = 0; i < argc; i++) {
    if (!strcmp(argv[i], "--ready")) ready = true;
    else if (!link) link = argv[i];
    else return fail(r, LB_USAGE, "usage: lb import URL [--ready]");
  }
  if (!link) return fail(r, LB_USAGE, "usage: lb import URL [--ready]");
  if (ready && !person_here(r)) return fail(r, LB_REFUSED, "only a person makes a task ready: import it without --ready and a person decides");
  Source src;
  const char *why;
  if (!import_parse_url(link, &src, &why)) return fail(r, LB_USAGE, "import: expected %s", why);
  if (!r->env->fetch) return fail(r, LB_FAILED, "this lb cannot fetch from GitHub or Azure DevOps");
  char store[IMPORT_ARGS][320];
  const char *words[IMPORT_ARGS];
  int nw = import_command(&src, store, words);
  static char answer[400000];
  answer[0] = 0;
  int code = r->env->fetch(r->env->ctx, words, nw, answer, sizeof answer);
  if (code != 0) {
    char tmp[240];
    const char *tail = clip(answer, 200, tmp, sizeof tmp);
    return fail(r, LB_FAILED, "%s failed%s%s", words[0], tail[0] ? ": " : " (is it installed, and are you signed in?)", tail);
  }
  static Imported im;
  char problem[200];
  if (!import_read(&src, answer, &im, problem, sizeof problem)) return fail(r, LB_FAILED, "import: %s", problem);
  if (!begin(r)) return busy(r);
  int rc = LB_OK;
  int64_t t = now_s(r);
  sqlite3_stmt *st = prep(r, "SELECT id, status FROM tasks WHERE source=?", "s", src.key);
  int64_t id = 0;
  bool exists = false;
  if (st && sqlite3_step(st) == SQLITE_ROW) {
    exists = true;
    id = sqlite3_column_int64(st, 0);
    if (!strcmp((const char *)sqlite3_column_text(st, 1), "doing"))
      rc = fail(r, LB_REFUSED, "#%lld is being worked on; it is not changed. Import it again when it is released or done", (long long)id);
  }
  sqlite3_finalize(st);
  if (rc == LB_OK) {
    bool ok;
    if (exists) {
      ok = exec(r, "UPDATE tasks SET title=?, brief=?, accept=CASE WHEN ?<>'' THEN ? ELSE accept END,"
                " status=CASE WHEN ?=1 AND status='proposed' THEN 'ready' ELSE status END, updated=?,"
                " seen=CASE WHEN ? THEN seen ELSE 0 END, unvetted=CASE WHEN ? THEN unvetted ELSE 1 END WHERE id=?", /* a changed text needs a person's look */
                "ssssiiiii", im.title, im.brief, im.accept, im.accept, (int64_t)ready, t, (int64_t)person_here(r), (int64_t)person_here(r), id);
      if (ok) event(r, id, "imported", src.url);
      if (ok) put(&r->out, "#%lld updated from %s\n", (long long)id, src.url);
    } else {
      ok = exec(r, "INSERT INTO tasks(title, brief, accept, status, source, created, updated, seen) VALUES(?,?,?,?,?,?,?,0)", "sssssii", im.title, im.brief, im.accept,
                ready ? "ready" : "proposed", src.key, t, t);
      id = (int64_t)sqlite3_last_insert_rowid(r->db);
      if (ok) event(r, id, "imported", src.url);
      if (ok) put(&r->out, "#%lld %s\n", (long long)id, ready ? "ready" : "proposed");
    }
    if (!ok) rc = busy(r);
  }
  end_txn(r, rc == LB_OK);
  return rc;
}

/* ------------------------------------------------------------------ agents */
static int load_agents(Run *r, Agents *out) {
  agents_defaults(out);
  if (!r->env->agents) return LB_OK;
  FILE *f = fopen(r->env->agents, "rb");
  if (!f) return LB_OK; /* no file: claude */
  static char text[AGENTS_FILE_MAX + 2];
  size_t n = fread(text, 1, AGENTS_FILE_MAX + 1, f); /* one more than allowed, to see that it is too big */
  bool big = n > AGENTS_FILE_MAX;
  fclose(f);
  if (n > AGENTS_FILE_MAX) n = AGENTS_FILE_MAX;
  text[n] = 0;
  char why[160];
  int line = big ? 1 : agents_parse(text, out, why, sizeof why);
  if (big) snprintf(why, sizeof why, "the file is too big");
  if (line) return fail(r, LB_FAILED, "%s, line %d: %s", r->env->agents, line, why);
  return LB_OK;
}

/* lb run N [--agent NAME]: claims the task like start, then starts the agent in this pane, which is where the
 * work and its output stay in view. The agent is told only to run `lb show`: what it reads is the brief and the
 * findings, never the task text on a command line. */
static int cmd_run(Run *r, int argc, const char *const *argv) {
  const char *name = NULL, *idarg = NULL;
  bool takeover = false;
  const char *usage = "usage: lb run N [--agent NAME] [--takeover]";
  for (int i = 0; i < argc; i++) {
    if (!strcmp(argv[i], "--agent") && i + 1 < argc) name = argv[++i];
    else if (!strcmp(argv[i], "--takeover")) takeover = true;
    else if (!idarg) idarg = argv[i];
    else return fail(r, LB_USAGE, "%s", usage);
  }
  int64_t id = 0;
  if (!idarg || !parse_id(idarg, &id)) return fail(r, LB_USAGE, "%s", usage);
  static Agents ag; /* static: both are big, and the stack frame would pass 31 KB (analyzer C6262) */
  int rc = load_agents(r, &ag);
  if (rc) return rc;
  char task_agent[AGENT_NAME] = "";
  if (!name) { /* the task's own agent, if its document names one */
    sqlite3_stmt *ts = prep(r, "SELECT agent FROM tasks WHERE id=?", "i", id);
    if (ts && sqlite3_step(ts) == SQLITE_ROW) snprintf(task_agent, sizeof task_agent, "%s", (const char *)sqlite3_column_text(ts, 0));
    sqlite3_finalize(ts);
    if (task_agent[0] && agents_find(&ag, task_agent)) name = task_agent; /* a name taken out of agents.txt since: the default */
  }
  const Agent *a = agents_find(&ag, name);
  if (!a) return fail(r, LB_USAGE, "no agent \"%s\". `lb agents` lists them", name ? name : "(default)");
  if (!r->env->launch) return fail(r, LB_FAILED, "this lb cannot start programs");
  static char store[AGENT_ARGS][AGENT_EXPANDED];
  const char *words[AGENT_ARGS];
  int nw = agents_expand(a, id, store, words);
  if (nw < 0) return fail(r, LB_FAILED, "agent %s: an argument is too long once {prompt} is in it", a->name);
  if (r->env->prepare && r->env->prepare(r->env->ctx, words, nw) < 0) return LB_FAILED; /* nothing is claimed */
  const char *sv[2] = { idarg, "--takeover" };
  r->terse = true;
  rc = cmd_start(r, takeover ? 2 : 1, sv);
  if (rc) return rc;
  put(&r->out, "starting %s on #%lld\n", a->name, (long long)id);
  r->launch_n = agents_expand(a, id, r->launch_store, r->launch_argv);
  return LB_OK;
}

static int cmd_agents(Run *r) {
  static Agents ag; /* static: both are big, and the stack frame would pass 31 KB (analyzer C6262) */
  int rc = load_agents(r, &ag);
  if (rc) return rc;
  for (int i = 0; i < ag.n; i++) {
    put(&r->out, "%s%s =", ag.a[i].name, !strcmp(ag.a[i].name, ag.def) ? " (default)" : "");
    for (int k = 0; k < ag.a[i].n; k++) put(&r->out, strchr(ag.a[i].arg[k], ' ') ? " \"%s\"" : " %s", ag.a[i].arg[k]);
    put(&r->out, "\n");
  }
  return LB_OK;
}

/* ------------------------------------------------------------------ the tab */
static void b64(const char *s, size_t n, char *out) {
  static const char abc[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  size_t o = 0;
  for (size_t i = 0; i < n; i += 3) {
    unsigned v = (unsigned char)s[i] << 16;
    if (i + 1 < n) v |= (unsigned char)s[i + 1] << 8;
    if (i + 2 < n) v |= (unsigned char)s[i + 2];
    out[o++] = abc[v >> 18];
    out[o++] = abc[(v >> 12) & 63];
    out[o++] = i + 1 < n ? abc[(v >> 6) & 63] : '=';
    out[o++] = i + 2 < n ? abc[v & 63] : '=';
  }
  out[o] = 0;
}

/* Says what this pane is doing: state is one of idle working blocked done error; kind may be "". The
 * message is "#57 Title" of the task the pane holds, or empty. */
static void tell_tab(Run *r, const char *state, const char *kind, int64_t task) {
  if ((!r->env->emit && !r->print) || !have_who(r)) return;
  char msg[160] = "";
  if (task > 0) {
    sqlite3_stmt *st = prep(r, "SELECT title FROM tasks WHERE id=?", "i", task);
    if (st && sqlite3_step(st) == SQLITE_ROW) {
      const char *t = (const char *)sqlite3_column_text(st, 0);
      int hn = snprintf(msg, sizeof msg, "#%lld ", (long long)task);
      size_t head = hn > 0 && hn < (int)sizeof msg - 1 ? (size_t)hn : 0;
      size_t room = sizeof msg - head - 1, n = strlen(t);
      if (n > room) {
        n = room;
        while (n && ((unsigned char)t[n] & 0xC0) == 0x80) n--; /* not in the middle of a character */
      }
      memcpy(msg + head, t, n);
      msg[head + n] = 0;
    }
    sqlite3_finalize(st);
  }
  char enc[256], osc[400];
  b64(msg, strlen(msg), enc);
  int k = snprintf(osc, sizeof osc, "\x1b]7501;state=%s%s%s:app=lb%s%s\x1b\\", state, kind[0] ? ":kind=" : "", kind,
                   msg[0] ? ":msg=" : "", msg[0] ? enc : "");
  if (k <= 0 || (size_t)k >= sizeof osc) return;
  if (r->print) put(&r->out, "%s", osc);
  else r->env->emit(r->env->ctx, osc, (size_t)k);
}

/* The hooks' one call: the heartbeat, and what the tab says. */
static int cmd_status(Run *r, int argc, const char *const *argv) {
  static const char *const states[] = { "idle", "working", "blocked", "done", "error" };
  static const char *const kinds[] = { "", "permission", "question", "auth" };
  const char *state = NULL, *kind = "";
  for (int i = 0; i < argc; i++) {
    bool found = false;
    for (size_t k = 0; k < sizeof states / sizeof states[0] && !state; k++)
      if (!strcmp(argv[i], states[k])) { state = states[k]; found = true; }
    if (found) continue;
    if (!strcmp(argv[i], "--print")) {
      r->print = true;
    } else if (!strcmp(argv[i], "--kind") && i + 1 < argc) {
      kind = NULL;
      for (size_t k = 1; k < sizeof kinds / sizeof kinds[0]; k++)
        if (!strcmp(argv[i + 1], kinds[k])) kind = kinds[k];
      if (!kind) return fail(r, LB_USAGE, "status: --kind is permission, question or auth");
      i++;
    } else return fail(r, LB_USAGE, "usage: lb status idle|working|blocked|done|error [--kind permission|question|auth]");
  }
  if (!state) return fail(r, LB_USAGE, "usage: lb status idle|working|blocked|done|error [--kind permission|question|auth]");
  if (!have_who(r)) { r->print = false; return LB_OK; } /* not in a pane: nothing to tell, and a hook must not fail */
  cmd_touch(r);
  sqlite3_stmt *st = prep(r, "SELECT id FROM tasks WHERE claim_host=? AND claim_pane=?", "si", r->env->who_host, (int64_t)r->env->who_pane);
  int64_t task = st && sqlite3_step(st) == SQLITE_ROW ? sqlite3_column_int64(st, 0) : 0;
  sqlite3_finalize(st);
  tell_tab(r, state, !strcmp(state, "blocked") ? kind : "", task);
  return LB_OK;
}

/* The hooks for Claude Code's settings.json. In WSL the bytes go to the shell's own terminal. */
static void print_hooks(Run *r, bool wsl) {
  /* a hook that fails is shown to the user, and exit 2 even stops Claude: it must never fail */
  const char *tail = wsl ? " --print 2>/dev/null > /dev/tty || true" : " || true";
  static const struct { const char *event, *matcher, *args; } h[] = {
    { "UserPromptSubmit", NULL, "working" },
    { "PreToolUse", NULL, "working" },
    { "Notification", "permission_prompt", "blocked --kind permission" },
    { "Notification", "elicitation_dialog", "blocked --kind question" },
    { "Stop", NULL, "done" },
    { "SessionEnd", NULL, "idle" },
  };
  put(&r->out, "{\n  \"hooks\": {\n");
  for (size_t i = 0; i < sizeof h / sizeof h[0]; i++) {
    bool first = i == 0 || strcmp(h[i - 1].event, h[i].event), last = i + 1 == sizeof h / sizeof h[0] || strcmp(h[i + 1].event, h[i].event);
    if (first) put(&r->out, "    \"%s\": [\n", h[i].event);
    put(&r->out, "      { %s%s%s\"hooks\": [{ \"type\": \"command\", \"command\": \"lb.exe status %s%s\" }] }%s\n",
        h[i].matcher ? "\"matcher\": \"" : "", h[i].matcher ? h[i].matcher : "", h[i].matcher ? "\", " : "", h[i].args, tail,
        last ? "" : ",");
    if (last) put(&r->out, "    ]%s\n", i + 1 == sizeof h / sizeof h[0] ? "" : ",");
  }
  put(&r->out, "  }\n}\n");
}

static const char help_text[] =
    "lb: the task log shared by people and agents\n"
    "  lb ls [--all] [--limit N]                  open tasks, one line each\n"
    "  lb next                        up to 3 tasks you may start now\n"
    "  lb show [N] [--all | --new]    brief, criteria, summary, last findings, result; --new: only what you have not read yet\n"
    "  lb changes [--since N]         the newest change number, and what changed after N\n"
    "  lb start N [--takeover]        claim a task for this pane\n"
    "  lb status STATE [--kind K]     hooks: heartbeat, and the tab says what this pane is on\n"
    "  lb note [N] TEXT               append a finding\n"
    "  lb checkpoint [N] SUMMARY      replace the findings in the short read by a summary\n"
    "  lb done [N] RESULT             finish and release\n"
    "  lb release [N]                 give it back without finishing (a person adds --force for another pane's)\n"
    "  lb add TITLE [--brief T] [--accept T] [--after N] [--prio N] [--agent X] [--dir D] [--ready]   or: lb add --open | --from FILE|-\n"
    "  lb check [N]                   run the task's checks (checks.txt); lb done runs them too, and refuses if one fails\n"
    "  lb import URL [--ready]        a GitHub issue or pull request, or an Azure DevOps work item, as a card (uses gh / az)\n"
    "  lb run N [--agent NAME]        claim it and start the agent here (lb agents lists them)\n"
    "  lb ready N | lb propose N      move a task that nobody has claimed\n"
    "  lb reopen N                    a finished task comes back as ready\n"
    "  lb prune --older 90d [--yes]   cut finished tasks older than that from the log (a person; without --yes it only counts)\n"
    "  lb triage [N | --all]          imported tasks nobody has looked at; N or --all marks them looked at\n"
    "  lb do TITLE                    a short task in one go: make it ready, claim it, start; end it with lb done\n"
    "  (hooks.txt beside the log runs your command at start, done and release: `done = notify.cmd {task}`)\n"
    "  lb move N --before M | --after M | --top | --bottom   put a task where you want it inside its column\n"
    "  lb edit N --title|--brief|--accept T | --prio N | --agent X | --dir D | --check A,B | --after M   or: lb edit N --open | --from FILE|-\n"
    "  lb skill                       text for an agent's CLAUDE.md\n"
    "  lb hooks [--wsl]               the Claude Code hooks that keep the tab and the heartbeat up to date\n"
    "Add --tokens to ls, next or show to see what the answer costs.\n"
    "Exit: 0 done, 1 refused, 2 usage, 3 no such task, 4 the log could not be used.\n";

int lb_run(int argc, const char *const *argv, const LbEnv *env, FILE *out, FILE *err) {
  Run r = { .env = env, .err = err };
  /* --tokens may stand anywhere */
  const char *args[64];
  int n = 0;
  for (int i = 0; i < argc && n < 64; i++) {
    if (!strcmp(argv[i], "--tokens")) r.tokens = true;
    else if (!strcmp(argv[i], "--no-check") && !env->who_pane && !env->who_host[0] && !env->who_session[0]) r.no_check = true;
    else if (!strcmp(argv[i], "--force") && !env->who_pane && !env->who_host[0] && !env->who_session[0]) r.force = true; /* a person has no BERTH_* variables. An agent that clears them can still do it: this is a guard against mistakes, not a lock */
    else args[n++] = argv[i];
  }
  int rc;
  if (n == 0 || !strcmp(args[0], "help") || !strcmp(args[0], "--help")) {
    fputs(help_text, n == 0 ? err : out);
    return n == 0 ? LB_USAGE : LB_OK;
  }
  if (!strcmp(args[0], "skill")) {
    fputs(lb_skill_text(), out);
    return LB_OK;
  }
  if (!open_db(&r)) {
    int c = fail(&r, LB_FAILED, "the task log %s could not be opened: %s", env->db, r.db ? sqlite3_errmsg(r.db) : "out of memory");
    if (r.db) sqlite3_close(r.db);
    return c;
  }
  const char *cmd = args[0];
  int ac = n - 1;
  const char *const *av = args + 1;
  if (!strcmp(cmd, "add")) rc = cmd_add(&r, ac, av);
  else if (!strcmp(cmd, "ls")) rc = cmd_ls(&r, ac, av, false);
  else if (!strcmp(cmd, "next")) rc = cmd_ls(&r, ac, av, true);
  else if (!strcmp(cmd, "show")) rc = cmd_show(&r, ac, av);
  else if (!strcmp(cmd, "changes")) rc = cmd_changes(&r, ac, av);
  else if (!strcmp(cmd, "move")) rc = cmd_move(&r, ac, av);
  else if (!strcmp(cmd, "do")) rc = cmd_do(&r, ac, av);
  else if (!strcmp(cmd, "triage")) rc = cmd_triage(&r, ac, av);
  else if (!strcmp(cmd, "prune")) rc = cmd_prune(&r, ac, av);
  else if (!strcmp(cmd, "start")) rc = cmd_start(&r, ac, av);
  else if (!strcmp(cmd, "check")) rc = cmd_check(&r, ac, av);
  else if (!strcmp(cmd, "import")) rc = cmd_import(&r, ac, av);
  else if (!strcmp(cmd, "run")) rc = cmd_run(&r, ac, av);
  else if (!strcmp(cmd, "agents")) rc = cmd_agents(&r);
  else if (!strcmp(cmd, "note")) rc = cmd_act(&r, ACT_NOTE, ac, av);
  else if (!strcmp(cmd, "checkpoint")) rc = cmd_act(&r, ACT_CHECKPOINT, ac, av);
  else if (!strcmp(cmd, "done")) rc = cmd_act(&r, ACT_DONE, ac, av);
  else if (!strcmp(cmd, "release")) rc = cmd_act(&r, ACT_RELEASE, ac, av);
  else if (!strcmp(cmd, "touch")) rc = cmd_touch(&r);
  else if (!strcmp(cmd, "hooks")) {
    bool wsl = ac == 1 && !strcmp(av[0], "--wsl");
    if (ac == 0 || wsl) {
      print_hooks(&r, wsl);
      rc = LB_OK;
    } else {
      rc = fail(&r, LB_USAGE, "usage: lb hooks [--wsl]");
    }
  } else if (!strcmp(cmd, "status")) rc = cmd_status(&r, ac, av);
  else if (!strcmp(cmd, "ready")) rc = cmd_set(&r, ac, av, "ready");
  else if (!strcmp(cmd, "propose")) rc = cmd_set(&r, ac, av, "proposed");
  else if (!strcmp(cmd, "reopen")) rc = cmd_reopen(&r, ac, av);
  else if (!strcmp(cmd, "edit")) rc = cmd_edit(&r, ac, av);
  else rc = fail(&r, LB_USAGE, "lb: no command \"%s\". `lb help` lists them", cmd);
  if (r.out.n) {
    fwrite(r.out.p, 1, r.out.n, out);
    if (r.tokens) fprintf(out, "[~%zu tokens]\n", (r.out.n + 3) / 4);
  }
  free(r.out.p);
  sqlite3_close(r.db);
  if (rc == LB_OK && r.launch_n) { /* the log is closed: the agent may be hours */
    fflush(out);
    int code = env->launch(env->ctx, r.launch_argv, r.launch_n);
    return code < 0 ? LB_FAILED : code;
  }
  return rc;
}

/* ------------------------------------------------------------------ what an agent is told */
const char *lb_skill_text(void) {
  return
    "## Tasks (lb)\n"
    "Work comes from the shared task log. Run `lb.exe` (in WSL too; never open the database file yourself).\n"
    "- `lb next` shows what you may start. `lb start N` claims it for this pane; if it refuses, pick another.\n"
    "- `lb start N` already prints your task (brief, criteria, summary, last findings): no `lb show` needed. After /clear, `lb show` reads it again. Read nothing else about it.\n"
    "- Looking again in the same session: `lb show --new` prints only what you have not read. After /clear use plain `lb show`.\n"
    "- Learned something the next session needs? `lb note \"...\"`. Short, dated, one fact each.\n"
    "- Context getting long? `lb checkpoint \"what is done, what is next\"`, then /clear. `lb show` brings you back.\n"
    "- Finished? Check the acceptance criteria, then `lb done \"what changed, in a line or two\"`.\n"
    "- Found work that does not belong in this task? `lb add \"title\" --brief \"why, and where to look\" --accept \"how to know it is done\"`: it becomes an idea linked to your task, and a person decides. At most 5 per task, and not what you can finish now.\n"
    "- Cannot continue? `lb release`, with a note saying why. Never leave a claim you are not working on.\n"
    "- In WSL, `lb.exe` only knows your pane if `export WSLENV=$WSLENV:BERTH_HOST:BERTH_PANE:BERTH_SESSION` is set (put it in ~/.bashrc).\n";
}
