/* test_board.c - the task board reads what lb wrote: order, one line each, what Enter does. */
#include "../src/board.h"
#include "../vendor/sqlite/sqlite3.h"
#include "../src/boardcols.h"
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
  if (host[0]) snprintf(env.who_session, sizeof env.who_session, "%s", "2"); /* a person has no BERTH_* at all */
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

  /* the seven states, and the column each sits in */
  CardState st[BOARD_MAX];
  for (int i = 0; i < n; i++) st[i] = board_state(&t[i], "2", i == 0, clock_s);
  CHECK(st[0] == CS_IDLE && board_col_of(st[0]) == COL_DOING); /* #4: quiet for 3 hours */
  CHECK(board_state(&t[0], "2", true, t[0].last_seen + 60) == CS_HERE);
  CHECK(board_state(&t[0], "7", false, t[0].last_seen + 60) == CS_ELSEWHERE);
  CHECK(st[1] == CS_CAN && st[2] == CS_WAITING && st[3] == CS_IDEA && st[4] == CS_DONE);
  CHECK(board_col_of(CS_WAITING) == COL_CAN && board_col_of(CS_DONE) == COL_DONE && board_col_of(CS_IDEA) == COL_IDEAS);

  wchar_t w[240];
  board_title(&t[0], w, 240);
  CHECK(!wcscmp(w, L"#4 Third"));
  board_sub(&t[0], CS_IDLE, clock_s, w, 96);
  CHECK(wcsstr(w, L"pane 4") && wcsstr(w, L"quiet for 3h"));
  board_sub(&t[0], CS_ELSEWHERE, clock_s, w, 96);
  CHECK(wcsstr(w, L"window 2, pane 4"));
  board_sub(&t[2], CS_WAITING, clock_s, w, 96);
  CHECK(wcsstr(w, L"waits for 1 other task") && !wcsstr(w, L"tasks"));

  Columns cols;
  board_split(t, st, n, L"", &cols);
  CHECK(cols.col[COL_DOING].n == 1 && cols.col[COL_CAN].n == 2 && cols.col[COL_IDEAS].n == 1 && cols.col[COL_DONE].n == 1);
  CHECK(cols.col[COL_CAN].idx[0] == 1 && cols.col[COL_CAN].idx[1] == 2); /* the log's order is kept */
  board_split(t, st, n, L"THIRD", &cols); /* any case */
  CHECK(cols.col[COL_DOING].n == 1 && cols.col[COL_CAN].n == 0 && cols.col[COL_IDEAS].n == 0);
  board_split(t, st, n, L"#2", &cols);
  CHECK(cols.col[COL_CAN].n == 1 && t[cols.col[COL_CAN].idx[0]].id == 2);
  board_split(t, st, n, L"", &cols);

  /* the drag matrix of the design */
  const wchar_t *why;
  CHECK(board_move(CS_IDEA, COL_CAN, &why) == OP_READY && !why);
  CHECK(board_move(CS_CAN, COL_IDEAS, &why) == OP_PROPOSE);
  CHECK(board_move(CS_WAITING, COL_IDEAS, &why) == OP_PROPOSE);
  CHECK(board_move(CS_HERE, COL_CAN, &why) == OP_RELEASE);
  CHECK(board_move(CS_ELSEWHERE, COL_CAN, &why) == OP_RELEASE && board_move(CS_IDLE, COL_CAN, &why) == OP_RELEASE);
  CHECK(board_move(CS_DONE, COL_CAN, &why) == OP_REOPEN);
  CHECK(board_move(CS_CAN, COL_CAN, &why) == OP_NONE && !why); /* same column: nothing, and nothing to say */
  CHECK(board_move(CS_CAN, COL_DOING, &why) == OP_NONE && why);
  CHECK(board_move(CS_IDEA, COL_DONE, &why) == OP_NONE && why);
  CHECK(board_move(CS_HERE, COL_DONE, &why) == OP_NONE && why);
  CHECK(board_move(CS_HERE, COL_IDEAS, &why) == OP_NONE && why);
  CHECK(board_move(CS_DONE, COL_IDEAS, &why) == OP_NONE && why);
  CHECK(board_can_start_on_tab(CS_CAN) && !board_can_start_on_tab(CS_WAITING) && !board_can_start_on_tab(CS_IDEA) && !board_can_start_on_tab(CS_HERE));
  char args[4][24];
  CHECK(board_op_args(OP_RELEASE, 4, args) == 3 && !strcmp(args[0], "release") && !strcmp(args[1], "4") && !strcmp(args[2], "--force"));
  CHECK(board_op_args(OP_REOPEN, 5, args) == 2 && !strcmp(args[0], "reopen"));
  CHECK(board_op_args(OP_NONE, 5, args) == 0);

  /* the keys: empty columns are stepped over, the ends stop */
  int col = COL_IDEAS, k = 0;
  board_step(&cols, &col, &k, 1, 0);
  CHECK(col == COL_CAN && k == 0);
  board_step(&cols, &col, &k, 0, 1);
  CHECK(k == 1);
  board_step(&cols, &col, &k, 0, 1);
  CHECK(k == 1); /* the last card */
  board_step(&cols, &col, &k, 1, 0);
  CHECK(col == COL_DOING && k == 0); /* one card there: k is kept inside */
  board_step(&cols, &col, &k, 1, 0);
  board_step(&cols, &col, &k, 1, 0);
  CHECK(col == COL_DONE);
  board_step(&cols, &col, &k, -1, 0);
  board_step(&cols, &col, &k, -1, 0);
  board_step(&cols, &col, &k, -1, 0);
  board_step(&cols, &col, &k, -1, 0);
  CHECK(col == COL_IDEAS);
  col = COL_CAN; k = 5;
  board_reselect(&cols, t, 4, &col, &k); /* by id: #4 is in Doing */
  CHECK(col == COL_DOING && k == 0);
  board_reselect(&cols, t, 99, &col, &k); /* gone: stays in the column */
  CHECK(col == COL_DOING);
  Columns none = { 0 };
  col = COL_DONE; k = 3;
  board_reselect(&none, t, 99, &col, &k);
  CHECK(k == 0);

  /* where things are: columns side by side, cards under their heads, hits agree */
  BoardGeom g;
  board_geom(&g, (Box){ 0, 40, 1200, 700 }, 96, false);
  CHECK(g.col[0].x < g.col[1].x && g.col[1].x + g.col[1].w <= g.col[2].x && g.col[3].x + g.col[3].w <= 1200);
  CHECK(g.visible >= 3 && g.drawer.w == 0);
  Box c0 = board_card_box(&g, COL_CAN, 0, 0), c1 = board_card_box(&g, COL_CAN, 1, 0);
  CHECK(c1.y == c0.y + g.card_h + g.gap && c0.x > g.col[COL_CAN].x && c0.x + c0.w < g.col[COL_CAN].x + g.col[COL_CAN].w);
  int first[COL_N] = { 0 }, at_col;
  CHECK(board_card_at(&g, &cols, first, c1.x + 5, c1.y + 5, &at_col) == 1 && at_col == COL_CAN);
  CHECK(board_card_at(&g, &cols, first, c1.x + 5, c1.y + c1.h + 1, &at_col) == -1 && at_col == COL_CAN); /* the gap */
  CHECK(board_card_at(&g, &cols, first, 2, 2, &at_col) == -1 && at_col == -1);
  Box scrolled = board_card_box(&g, COL_CAN, 3, 2);
  CHECK(scrolled.y == c1.y);
  int top = 0;
  board_scroll_to(&g, g.visible + 2, 40, &top);
  CHECK(top == 3);
  board_scroll_to(&g, 0, 40, &top);
  CHECK(top == 0);
  board_geom(&g, (Box){ 0, 40, 1200, 700 }, 96, true);
  CHECK(g.drawer.w > 0 && g.col[3].x + g.col[3].w <= g.drawer.x);
  board_geom(&g, (Box){ 0, 0, 40, 40 }, 192, true); /* absurdly small: no crash, no zero-size column */
  CHECK(g.col[0].w >= 1 && g.visible >= 1);

  /* a long title and a non-ASCII one are cut or kept whole, never broken */
  LB("", 0, "add", "\xE4\xB8\xAD\xE6\x96\x87 title", "--ready");
  n = board_load(db, t, BOARD_MAX);
  bool found = false;
  for (int i = 0; i < n; i++)
    if (t[i].id == 6) { board_title(&t[i], w, 240); found = w[3] == 0x4E2D; }
  CHECK(found);
  LB("", 0, "add", "\xF0\x9F\x98\x80 emoji", "--ready"); /* outside the BMP: a surrogate pair */
  n = board_load(db, t, BOARD_MAX);
  found = false;
  for (int i = 0; i < n; i++)
    if (t[i].id == 7) { board_title(&t[i], w, 240); found = w[3] == 0xD83D && w[4] == 0xDE00; }
  CHECK(found);

  /* only the latest finished tasks follow the open ones */
  for (int i = 0; i < 14; i++) {
    LB("", 0, "add", "bulk", "--ready");
    clock_s += 1;
    char id[16];
    snprintf(id, sizeof id, "%d", 8 + i);
    LB(H, 9, "start", id);
    LB(H, 9, "done", "x");
  }
  n = board_load(db, t, BOARD_MAX);
  int done = 0;
  for (int i = 0; i < n; i++) done += !strcmp(t[i].status, "done");
  CHECK(done == BOARD_DONE_SHOWN);
  CHECK(board_load(db, t, 3) == 3); /* a small room is respected */

  /* a finished card carries what it said it did, on one line */
  {
    LB("", 0, "add", "Talker", "--ready");
    LB(H, 9, "start", "22");
    LB(H, 9, "done", "fixed it\nsecond line");
    n = board_load(db, t, BOARD_MAX);
    wchar_t s[96];
    bool seen_res = false;
    for (int i = 0; i < n; i++)
      if (t[i].id == 22) { board_sub(&t[i], CS_DONE, 0, s, 96); seen_res = !wcsncmp(s, L"fixed it second", 15) && !strchr(t[i].result, 10); }
    CHECK(seen_res);
  }


  wipe();
  /* the manual order shows: a task moved to the top of the column comes first; a log from before the order existed still loads */
  wipe();
  LB("", 0, "add", "One", "--ready");
  LB("", 0, "add", "Two", "--ready");
  LB("", 0, "move", "2", "--top");
  static BoardTask t2[BOARD_MAX];
  int n2 = board_load(db, t2, BOARD_MAX);
  CHECK(n2 == 2 && t2[0].id == 2 && t2[1].id == 1);
  {
    sqlite3 *h = NULL;
    sqlite3_open(db, &h);
    sqlite3_exec(h, "DROP TRIGGER pos_on_insert; ALTER TABLE tasks DROP COLUMN pos; PRAGMA user_version = 3", NULL, NULL, NULL);
    sqlite3_close(h);
    n2 = board_load(db, t2, BOARD_MAX);
    CHECK(n2 == 2 && t2[0].id == 1 && t2[1].id == 2); /* no pos: by number again */
  }

  /* dropping a card inside its own column: where it goes, in lb's words */
  {
    int64_t ids[4] = { 10, 11, 12, 13 };
    char a[4][24];
    CHECK(board_reorder_args(ids, 4, 1, 1, a) == 0 && board_reorder_args(ids, 4, 1, 2, a) == 0); /* the gaps next to it */
    CHECK(board_reorder_args(ids, 4, 2, 0, a) == 3 && !strcmp(a[0], "move") && !strcmp(a[1], "12") && !strcmp(a[2], "--top"));
    CHECK(board_reorder_args(ids, 4, 0, 4, a) == 3 && !strcmp(a[1], "10") && !strcmp(a[2], "--bottom"));
    CHECK(board_reorder_args(ids, 4, 0, 3, a) == 4 && !strcmp(a[2], "--before") && !strcmp(a[3], "13")); /* between 12 and 13 */
    CHECK(board_reorder_args(ids, 4, 3, 1, a) == 4 && !strcmp(a[1], "13") && !strcmp(a[2], "--before") && !strcmp(a[3], "11"));
    CHECK(board_reorder_args(ids, 1, 0, 0, a) == 0 && board_reorder_args(ids, 4, 4, 0, a) == 0 && board_reorder_args(ids, 4, -1, 0, a) == 0);
    CHECK(board_reorder_args(ids, 4, 1, 99, a) == 3 && !strcmp(a[2], "--bottom") && board_reorder_args(ids, 4, 1, -5, a) == 3 && !strcmp(a[2], "--top"));
    CHECK(board_reorderable(COL_IDEAS) && board_reorderable(COL_CAN) && board_reorderable(COL_DOING) && !board_reorderable(COL_DONE));
    BoardGeom geo;
    board_geom(&geo, (Box){ 0, 0, 1200, 700 }, 96, false);
    Columns c;
    memset(&c, 0, sizeof c);
    c.col[COL_CAN].n = 3;
    for (int i = 0; i < 3; i++) c.col[COL_CAN].idx[i] = i;
    int shown[COL_N] = { 0 };
    Box b0 = board_card_box(&geo, COL_CAN, 0, 0), b1 = board_card_box(&geo, COL_CAN, 1, 0), b2 = board_card_box(&geo, COL_CAN, 2, 0);
    CHECK(board_insert_at(&geo, &c, shown, COL_CAN, b0.y) == 0);
    CHECK(board_insert_at(&geo, &c, shown, COL_CAN, b0.y + b0.h) == 1);
    CHECK(board_insert_at(&geo, &c, shown, COL_CAN, b1.y + b1.h / 2 + 1) == 2);
    CHECK(board_insert_at(&geo, &c, shown, COL_CAN, b2.y + b2.h + 50) == 3);
    shown[COL_CAN] = 1; /* the first card is scrolled out above */
    CHECK(board_insert_at(&geo, &c, shown, COL_CAN, b0.y) == 1);
  }
  /* the guess shown before lb answers */
  {
    BoardTask gs[6];
    memset(gs, 0, sizeof gs);
    const char *stv[6] = { "doing", "ready", "ready", "proposed", "proposed", "done" };
    for (int i = 0; i < 6; i++) { gs[i].id = i + 1; gs[i].pos = (i + 1) * 1024.0; snprintf(gs[i].status, sizeof gs[i].status, "%s", stv[i]); }
    gs[2].blockers = 1; /* #3 waits */
    char a[4][24];
    board_apply_op(gs, 6, 4, OP_READY); /* an idea becomes ready: by pos it follows #2 (it was made later) */
    CHECK(!strcmp(gs[3].status, "ready") && gs[1].id == 2 && gs[2].id == 4 && gs[3].id == 3 && gs[4].id == 5 && gs[5].id == 6);
    board_apply_op(gs, 6, 1, OP_RELEASE); /* the claim goes: it is ready again, and (with nobody on it) can start */
    CHECK(!strcmp(gs[0].status, "ready") && gs[0].claim_pane == 0 && gs[0].id == 1 && gs[1].id == 2 && gs[2].id == 4 && gs[3].id == 3); /* by pos, as lb sorts: #1 was made first */
    board_apply_op(gs, 6, 6, OP_REOPEN);
    int reopened = 0;
    for (int i = 0; i < 6; i++) if (gs[i].id == 6) reopened = !strcmp(gs[i].status, "ready") && i < 5;
    CHECK(reopened); /* the reopened one left the finished end */
    BoardTask h[4];
    memset(h, 0, sizeof h);
    for (int i = 0; i < 4; i++) { h[i].id = 10 + i; snprintf(h[i].status, sizeof h[i].status, "ready"); }
    snprintf(a[0], 24, "move"); snprintf(a[1], 24, "13"); snprintf(a[2], 24, "--top");
    board_apply_reorder(h, 4, a, 3);
    CHECK(h[0].id == 13 && h[1].id == 10 && h[3].id == 12);
    snprintf(a[1], 24, "13"); snprintf(a[2], 24, "--bottom");
    board_apply_reorder(h, 4, a, 3);
    CHECK(h[3].id == 13 && h[0].id == 10);
    snprintf(a[1], 24, "10"); snprintf(a[2], 24, "--before"); snprintf(a[3], 24, "12");
    board_apply_reorder(h, 4, a, 4);
    CHECK(h[0].id == 11 && h[1].id == 10 && h[2].id == 12 && h[3].id == 13);
    snprintf(a[1], 24, "13"); snprintf(a[3], 24, "11");
    board_apply_reorder(h, 4, a, 4);
    CHECK(h[0].id == 13 && h[1].id == 11 && h[2].id == 10 && h[3].id == 12);
    snprintf(a[1], 24, "12"); snprintf(a[3], 24, "99"); /* an anchor that is not there: unchanged */
    board_apply_reorder(h, 4, a, 4);
    CHECK(h[0].id == 13 && h[3].id == 12);
  }
  /* starting by themselves: ready, nothing it waits for, looked at, not tried; as many as the room says, in the board's order */
  {
    BoardTask a[5];
    CardState s[5];
    memset(a, 0, sizeof a);
    for (int i = 0; i < 5; i++) { a[i].id = 10 + i; strcpy(a[i].status, "ready"); s[i] = CS_CAN; }
    a[1].blockers = 1; s[1] = CS_WAITING;
    a[2].unseen = true;                      /* an import nobody has looked at */
    a[3].status[0] = 0; s[3] = CS_HERE;      /* somebody is on it */
    int pick[5];
    CHECK(board_autopick(a, s, 5, NULL, 0, 5, pick) == 2 && pick[0] == 0 && pick[1] == 4);
    int64_t tried[1] = { 10 };
    CHECK(board_autopick(a, s, 5, tried, 1, 1, pick) == 1 && pick[0] == 4);
    CHECK(board_autopick(a, s, 5, tried, 1, 0, pick) == 0);
    CHECK(board_working(s, 5) == 1);
    s[0] = CS_IDLE; s[4] = CS_ELSEWHERE;
    CHECK(board_working(s, 5) == 3 && board_auto_limit(0) == 0 && board_auto_limit(1) == 1 && board_auto_limit(6) == 8 && board_auto_limit(7) == 0 && board_auto_limit(-1) == 0);
  }
  /* what a task says about how to start it */
  {
    char ag[24], dir[300];
    LB("", 0, "add", "Startable", "--ready", "--agent", "codex", "--dir", "C:\\src\\app");
    int64_t id = 0;
    CHECK(!board_launch_info("none.db", 1, ag, sizeof ag, dir, sizeof dir));
    n = board_load(db, t, BOARD_MAX);
    for (int i = 0; i < n; i++)
      if (!strcmp(t[i].title, "Startable")) id = t[i].id;
    CHECK(id > 0 && board_launch_info(db, id, ag, sizeof ag, dir, sizeof dir) && !strcmp(ag, "codex") && !strcmp(dir, "C:\\src\\app"));
    CHECK(!board_launch_info(db, 999, ag, sizeof ag, dir, sizeof dir));
  }
  printf("%d checks, %d failures\n", checks, failures);
  return failures != 0;
}
