/* board.h - the task board: what the window shows of the task log (design/tasks.md).
 *
 * Reads the log lb.exe keeps, read only, and turns each task into one line of the panel (Ctrl+Shift+K).
 * Writes nothing: claims, notes and finishing are lb's. Pure but for SQLite: no Windows, so a test
 * can make a log with lb.c and read it back.
 *
 * Thread: any, one at a time.  Locks: SQLite's, never waited for longer than BOARD_WAIT_MS.
 * Owns: nothing it returns. */
#ifndef BERTH_BOARD_H
#define BERTH_BOARD_H

#include <stdbool.h>
#include <stddef.h> /* wchar_t */
#include <stdint.h>

#define BOARD_MAX 100
#define BOARD_DONE_SHOWN 10 /* the most recent finished tasks that follow the open ones */
#define BOARD_WAIT_MS 80

typedef struct {
  int64_t id;
  char title[201], status[9], session[33];
  int blockers;   /* tasks it waits for that are not done */
  int claim_pane; /* 0: nobody */
  int64_t last_seen;
} BoardTask;

/* The open tasks, then the latest finished ones. Doing first, then what can be started, then
 * what waits, then ideas. Returns how many; -1 if there is no log yet or it cannot be read. */
int board_load(const char *db, BoardTask *out, int cap);

typedef enum { BOARD_NOTHING, BOARD_JUMP, BOARD_START } BoardDo;
typedef enum { TONE_NORMAL, TONE_ACCENT, TONE_GOOD, TONE_MUTED } BoardTone;

typedef struct {
  wchar_t group[16], name[96], value[128]; /* the three columns of a palette row */
  BoardTone tone;
  BoardDo act; /* what Enter does */
} BoardLine;

/* my_session: this window's session name. pane_here: the claiming pane is one of this window's. */
void board_line(const BoardTask *t, const char *my_session, bool pane_here, int64_t now, BoardLine *out);

#endif
