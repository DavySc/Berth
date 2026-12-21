/* board.c - see board.h. */
#include "board.h"

#include <stdio.h>
#include <string.h>

#include "../vendor/sqlite/sqlite3.h"

#define BLOCKERS "(SELECT COUNT(*) FROM deps d JOIN tasks b ON b.id=d.blocker WHERE d.task=t.id AND b.status<>'done')"
/* check_state exists from log version 3; a log lb has not touched yet since then reads as "no checks run" */
#define COLUMNS_WITH(check, posx, seen) "t.id, t.title, t.status, COALESCE(t.claim_session,''), COALESCE(t.claim_pane,0), COALESCE(t.last_seen,0), " BLOCKERS ", " check ", t.prio, " posx ", " seen ", substr(COALESCE(t.result,''),1,160)"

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
    t->check = sqlite3_column_int(st, 7);
    t->prio = sqlite3_column_int64(st, 8);
    t->pos = sqlite3_column_double(st, 9);
    t->unseen = sqlite3_column_int(st, 10) == 0;
    snprintf(t->result, sizeof t->result, "%s", (const char *)sqlite3_column_text(st, 11));
    for (char *c = t->result; *c; c++)
      if ((unsigned char)*c < 0x20) *c = ' '; /* one line */
    size_t rn = strlen(t->result), lead = rn; /* a cut character is dropped, a whole one stays */
    while (lead && ((unsigned char)t->result[lead - 1] & 0xC0) == 0x80) lead--;
    if (lead) {
      unsigned char c0 = (unsigned char)t->result[lead - 1];
      size_t need = c0 >= 0xF0 ? 4 : c0 >= 0xE0 ? 3 : c0 >= 0xC0 ? 2 : 1;
      if (need > rn - (lead - 1)) t->result[lead - 1] = 0;
    }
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
  const char *check = "COALESCE(t.check_state,0)";
  char sql[1400];
  const char *pos = "t.pos,", *posx = "t.pos", *seenx = "t.seen";
  for (int attempt = 0;; attempt++) { /* newest log first; a log lb has not opened since is older */
    snprintf(sql, sizeof sql, "SELECT " COLUMNS_WITH("%s", "%s", "%s") " FROM tasks t WHERE t.status<>'done' ORDER BY CASE"
             " WHEN t.status='doing' THEN 0 WHEN t.status='ready' AND " BLOCKERS "=0 THEN 1 WHEN t.status='ready' THEN 2 ELSE 3 END,"
             " t.prio DESC, %s t.id", check, posx, seenx, pos);
    if (sqlite3_prepare_v2(h, sql, -1, &st, NULL) == SQLITE_OK) break;
    /* an older log lacks the newer columns: log 4 has pos, 3 has checks, 5 has seen */
    if (attempt == 0) seenx = "1";
    else if (attempt == 1) pos = "", posx = "0";
    else if (attempt == 2) check = "0";
    else {
      sqlite3_close(h);
      return -1;
    }
  }
  n = collect(st, out, 0, cap);
  sqlite3_finalize(st);
  snprintf(sql, sizeof sql, "SELECT " COLUMNS_WITH("%s", "%s", "%s") " FROM tasks t WHERE t.status='done' ORDER BY t.updated DESC, t.id DESC LIMIT ?", check, posx, seenx);
  if (n < cap && sqlite3_prepare_v2(h, sql, -1, &st, NULL) == SQLITE_OK) {
    int room = cap - n < BOARD_DONE_SHOWN ? cap - n : BOARD_DONE_SHOWN;
    sqlite3_bind_int(st, 1, room);
    n = collect(st, out, n, cap);
    sqlite3_finalize(st);
  }
  sqlite3_close(h);
  return n;
}

int board_detail(const char *db, int64_t id, char *out, int cap) {
  if (cap <= 0) return 0;
  out[0] = 0;
  sqlite3 *h = NULL;
  if (sqlite3_open_v2(db, &h, SQLITE_OPEN_READONLY, NULL) != SQLITE_OK) {
    sqlite3_close(h);
    return 0;
  }
  sqlite3_busy_timeout(h, BOARD_WAIT_MS);
  sqlite3_stmt *st = NULL;
  int n = 0;
  if (sqlite3_prepare_v2(h, "SELECT text FROM findings WHERE task=? AND (text GLOB 'check * failed (exit *): *' OR text GLOB 'check * could not run: *' OR text GLOB 'checks passed: *') "
                            "ORDER BY id DESC LIMIT 1", -1, &st, NULL) == SQLITE_OK) {
    sqlite3_bind_int64(st, 1, id);
    if (sqlite3_step(st) == SQLITE_ROW) {
      const unsigned char *s = sqlite3_column_text(st, 0);
      for (; s && *s && n < cap - 1; s++) {
        if (*s == '\t') { out[n++] = ' '; continue; }
        if (*s == '\r') continue;
        if (*s < 32 && *s != '\n') continue;
        out[n++] = (char)*s;
      }
      if (s && *s) { /* cut: not in the middle of a character */
        while (n > 0 && ((unsigned char)out[n - 1] & 0xC0) == 0x80) n--;
        if (n > 0 && (unsigned char)out[n - 1] >= 0xC0) n--;
      }
      out[n] = 0;
    }
  }
  sqlite3_finalize(st);
  sqlite3_close(h);
  return n;
}

bool board_launch_info(const char *db, int64_t id, char *agent, size_t agent_cap, char *dir, size_t dir_cap) {
  if (agent_cap) agent[0] = 0;
  if (dir_cap) dir[0] = 0;
  sqlite3 *h = NULL;
  if (sqlite3_open_v2(db, &h, SQLITE_OPEN_READONLY, NULL) != SQLITE_OK) {
    sqlite3_close(h);
    return false;
  }
  sqlite3_busy_timeout(h, BOARD_WAIT_MS);
  bool found = false;
  sqlite3_stmt *st = NULL;
  if (sqlite3_prepare_v2(h, "SELECT agent, dir FROM tasks WHERE id=?", -1, &st, NULL) == SQLITE_OK ||
      sqlite3_prepare_v2(h, "SELECT '', '' FROM tasks WHERE id=?", -1, &st, NULL) == SQLITE_OK) { /* a log from before version 6 */
    sqlite3_bind_int64(st, 1, id);
    if (sqlite3_step(st) == SQLITE_ROW) {
      found = true;
      if (agent_cap) snprintf(agent, agent_cap, "%s", (const char *)sqlite3_column_text(st, 0));
      if (dir_cap) snprintf(dir, dir_cap, "%s", (const char *)sqlite3_column_text(st, 1));
    }
  }
  sqlite3_finalize(st);
  sqlite3_close(h);
  return found;
}
