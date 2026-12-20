/* test_board.c - the task board reads what lb wrote: order, one line each, what Enter does. */
#include "../src/board.h"
#include "../src/lb.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int checks, failures;
#define CHECK(x) do { checks++; if (!(x)) { failures++; printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #x); } } while (0)

static const char *db = "test-board.db";
static int64_t clock_s = 1766257200;
static int64_t now_fn(void *ctx) { (void)ctx; return clock_s; }

static void lb(const char *host, int pane, int argc, const char *const *argv) {
  LbEnv env = { .db = db, .who_pane = pane, .now = now_fn };
  snprintf(env.who_host, sizeof env.who_host, "%s", host);
  snprintf(env.who_session, sizeof env.who_session, "%s", "2");
  FILE *o = tmpfile(), *e = tmpfile();
  lb_run(argc, argv, &env, o, e);
  fclose(o);
  fclose(e);
}
#define LB(host, pane, ...) do { const char *a_[] = { __VA_ARGS__ }; lb(host, pane, (int)(sizeof a_ / sizeof a_[0]), a_); } while (0)

static void wipe(void) {
  char f[64];
  remove(db);
  snprintf(f, sizeof f, "%s-wal", db); remove(f);
  snprintf(f, sizeof f, "%s-shm", db); remove(f);
}

int main(void) {
  static BoardTask t[BOARD_MAX];
  wipe();
  CHECK(board_load(db, t, BOARD_MAX) == -1); /* no log yet */

  const char *H = "0123456789abcdef";
  LB("", 0, "add", "Idea", "--brief", "later");
  LB("", 0, "add", "First", "--ready");
  LB("", 0, "add", "Second", "--ready", "--after", "2");
  LB("", 0, "add", "Third", "--ready", "--prio", "5");
  LB("", 0, "add", "Finished", "--ready");
  LB(H, 3, "start", "5");
  LB(H, 3, "done", "ok");
  LB(H, 4, "start", "4");
  clock_s += 3 * 3600;

  int n = board_load(db, t, BOARD_MAX);
  /* doing (#4), can start (#2 first by id, higher prio first: #4 is taken, so #2), waiting (#3), idea (#1), done (#5) */
  CHECK(n == 5);
  CHECK(t[0].id == 4 && !strcmp(t[0].status, "doing") && t[0].claim_pane == 4 && !strcmp(t[0].session, "2"));
  CHECK(t[1].id == 2 && !strcmp(t[1].status, "ready") && t[1].blockers == 0);
  CHECK(t[2].id == 3 && t[2].blockers == 1);
  CHECK(t[3].id == 1 && !strcmp(t[3].status, "proposed"));
  CHECK(t[4].id == 5 && !strcmp(t[4].status, "done"));

  BoardLine l;
  board_line(&t[0], "2", true, clock_s, &l);
  CHECK(!wcscmp(l.group, L"doing") && !wcscmp(l.name, L"#4 Third") && l.act == BOARD_JUMP && wcsstr(l.value, L"pane 4") && wcsstr(l.value, L"idle 3h") && l.tone == TONE_ACCENT);
  board_line(&t[0], "2", false, clock_s, &l);
  CHECK(l.act == BOARD_NOTHING && wcsstr(l.value, L"not in this window"));
  board_line(&t[0], "7", false, clock_s, &l);
  CHECK(l.act == BOARD_NOTHING && wcsstr(l.value, L"window 2, pane 4"));
  board_line(&t[1], "2", false, clock_s, &l);
  CHECK(!wcscmp(l.group, L"can start") && l.act == BOARD_START && l.tone == TONE_GOOD);
  board_line(&t[2], "2", false, clock_s, &l);
  CHECK(!wcscmp(l.group, L"waiting") && l.act == BOARD_NOTHING);
  board_line(&t[3], "2", false, clock_s, &l);
  CHECK(!wcscmp(l.group, L"idea") && wcsstr(l.value, L"lb ready 1"));
  board_line(&t[4], "2", false, clock_s, &l);
  CHECK(!wcscmp(l.group, L"done") && l.act == BOARD_NOTHING);

  /* a long title and a non-ASCII one are cut or kept whole, never broken */
  LB("", 0, "add", "\xE4\xB8\xAD\xE6\x96\x87 title", "--ready");
  n = board_load(db, t, BOARD_MAX);
  bool found = false;
  for (int i = 0; i < n; i++)
    if (t[i].id == 6) { board_line(&t[i], "2", false, clock_s, &l); found = l.name[3] == 0x4E2D; }
  CHECK(found);

  /* only the latest finished tasks follow the open ones */
  for (int i = 0; i < 14; i++) {
    LB("", 0, "add", "bulk", "--ready");
    clock_s += 1;
    char id[16];
    snprintf(id, sizeof id, "%d", 7 + i);
    LB(H, 9, "start", id);
    LB(H, 9, "done", "x");
  }
  n = board_load(db, t, BOARD_MAX);
  int done = 0;
  for (int i = 0; i < n; i++) done += !strcmp(t[i].status, "done");
  CHECK(done == BOARD_DONE_SHOWN);
  CHECK(board_load(db, t, 3) == 3); /* a small room is respected */

  wipe();
  printf("%d checks, %d failures\n", checks, failures);
  return failures != 0;
}
