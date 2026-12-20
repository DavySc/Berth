/* board.c - see board.h. */
#include "board.h"

#include <stdio.h>
#include <string.h>

#include "../vendor/sqlite/sqlite3.h"

#define BLOCKERS "(SELECT COUNT(*) FROM deps d JOIN tasks b ON b.id=d.blocker WHERE d.task=t.id AND b.status<>'done')"
#define COLUMNS "t.id, t.title, t.status, COALESCE(t.claim_session,''), COALESCE(t.claim_pane,0), COALESCE(t.last_seen,0), " BLOCKERS

static int collect(sqlite3_stmt *st, BoardTask *out, int at, int cap) {
  while (at < cap && sqlite3_step(st) == SQLITE_ROW) {
    BoardTask *t = &out[at++];
    memset(t, 0, sizeof *t);
    t->id = sqlite3_column_int64(st, 0);
    snprintf(t->title, sizeof t->title, "%s", (const char *)sqlite3_column_text(st, 1));
    snprintf(t->status, sizeof t->status, "%s", (const char *)sqlite3_column_text(st, 2));
    snprintf(t->session, sizeof t->session, "%s", (const char *)sqlite3_column_text(st, 3));
    t->claim_pane = sqlite3_column_int(st, 4);
    t->last_seen = sqlite3_column_int64(st, 5);
    t->blockers = sqlite3_column_int(st, 6);
  }
  return at;
}

int board_load(const char *db, BoardTask *out, int cap) {
  sqlite3 *h = NULL;
  if (sqlite3_open_v2(db, &h, SQLITE_OPEN_READONLY, NULL) != SQLITE_OK) {
    sqlite3_close(h);
    return -1;
  }
  sqlite3_busy_timeout(h, BOARD_WAIT_MS);
  int n = 0;
  sqlite3_stmt *st = NULL;
  if (sqlite3_prepare_v2(h,
        "SELECT " COLUMNS " FROM tasks t WHERE t.status<>'done' ORDER BY CASE"
        " WHEN t.status='doing' THEN 0 WHEN t.status='ready' AND " BLOCKERS "=0 THEN 1 WHEN t.status='ready' THEN 2 ELSE 3 END,"
        " t.prio DESC, t.id", -1, &st, NULL) != SQLITE_OK) {
    sqlite3_close(h);
    return -1;
  }
  n = collect(st, out, 0, cap);
  sqlite3_finalize(st);
  if (n < cap && sqlite3_prepare_v2(h, "SELECT " COLUMNS " FROM tasks t WHERE t.status='done' ORDER BY t.updated DESC, t.id DESC LIMIT ?", -1, &st, NULL) == SQLITE_OK) {
    int room = cap - n < BOARD_DONE_SHOWN ? cap - n : BOARD_DONE_SHOWN;
    sqlite3_bind_int(st, 1, room);
    n = collect(st, out, n, cap);
    sqlite3_finalize(st);
  }
  sqlite3_close(h);
  return n;
}
