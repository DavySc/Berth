/* board.c - see board.h. */
#include "board.h"

#include <stdio.h>
#include <string.h>

#include "../vendor/sqlite/sqlite3.h"
#include "text.h"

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

static void wide(const char *s, wchar_t *out, int cap) { text_utf16((const uint8_t *)s, strlen(s), (uint16_t *)out, cap); }

static void ago(int64_t secs, wchar_t *out, int cap) {
  if (secs < 3600) _snwprintf(out, (size_t)cap, L"%dm", (int)(secs / 60));
  else if (secs < 86400) _snwprintf(out, (size_t)cap, L"%dh", (int)(secs / 3600));
  else _snwprintf(out, (size_t)cap, L"%dd", (int)(secs / 86400));
  out[cap - 1] = 0;
}

void board_line(const BoardTask *t, const char *my_session, bool pane_here, int64_t now, BoardLine *out) {
  memset(out, 0, sizeof *out);
  char name[260];
  snprintf(name, sizeof name, "#%lld %s", (long long)t->id, t->title);
  wide(name, out->name, 96);
  const wchar_t *group = L"";
  if (!strcmp(t->status, "doing")) {
    group = L"doing";
    out->tone = TONE_ACCENT;
    bool here = !strcmp(t->session, my_session);
    wchar_t idle[16] = L"";
    int64_t quiet = now - t->last_seen;
    if (t->last_seen && quiet >= 30 * 60) {
      wchar_t a[12];
      ago(quiet, a, 12);
      _snwprintf(idle, 16, L" \x00B7 idle %ls", a);
      idle[15] = 0;
    }
    if (here && pane_here) {
      out->act = BOARD_JUMP;
      _snwprintf(out->value, 128, L"pane %d%ls", t->claim_pane, idle);
    } else if (here) {
      _snwprintf(out->value, 128, L"pane %d, not in this window%ls", t->claim_pane, idle);
    } else {
      _snwprintf(out->value, 128, L"window %hs, pane %d%ls", t->session[0] ? t->session : "?", t->claim_pane, idle);
    }
  } else if (!strcmp(t->status, "ready") && !t->blockers) {
    group = L"can start";
    out->tone = TONE_GOOD;
    out->act = BOARD_START;
    wcscpy(out->value, L"Enter starts it");
  } else if (!strcmp(t->status, "ready")) {
    group = L"waiting";
    out->tone = TONE_MUTED;
    wcscpy(out->value, L"needs other tasks");
  } else if (!strcmp(t->status, "proposed")) {
    group = L"idea";
    out->tone = TONE_MUTED;
    _snwprintf(out->value, 128, L"lb ready %lld", (long long)t->id);
  } else {
    group = L"done";
    out->tone = TONE_MUTED;
  }
  wcsncpy(out->group, group, 15);
  out->value[127] = 0;
}
