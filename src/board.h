/* board.h - the task board: what the window shows of the task log (design/tasks.md).
 *
 * Reads the log lb.exe keeps, read only, for the task board (Ctrl+Shift+K; boardcols.h says where each card goes).
 * Writes nothing: claims, notes and finishing are lb's. Pure but for SQLite: no Windows, so a test
 * can make a log with lb.c and read it back.
 *
 * Thread: any, one at a time.  Locks: SQLite's, never waited for longer than BOARD_WAIT_MS.
 * Owns: nothing it returns. */
#ifndef BERTH_BOARD_H
#define BERTH_BOARD_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define BOARD_MAX 100
#define BOARD_DONE_SHOWN 10 /* the most recent finished tasks that follow the open ones */
#define BOARD_WAIT_MS 80

typedef struct {
  int64_t id;
  char title[201], status[9], session[33];
  int blockers;   /* tasks it waits for that are not done */
  int check;      /* the last run of its checks: 0 none, 1 passed, 2 failed */
  int claim_pane; /* 0: nobody */
  int64_t last_seen;
  int64_t prio;   /* with pos: where lb sorts it (the window guesses a move with them) */
  double pos;
  int unseen;     /* imported, and nobody has looked at it yet (lb triage) */
  char result[161]; /* what a finished task said it did (the first 160 bytes, on one line) */
} BoardTask;

/* The open tasks, then the latest finished ones. Doing first, then what can be started, then
 * what waits, then ideas. Returns how many; -1 if there is no log yet or it cannot be read. */
int board_load(const char *db, BoardTask *out, int cap);

/* What a task says about how to start it: its agent (a name from agents.txt, "" for the default) and the folder, "" for the usual one.
 * False if the log or the task is not there. Older logs have neither. */
bool board_launch_info(const char *db, int64_t id, char *agent, size_t agent_cap, char *dir, size_t dir_cap);

/* What its last checks said (lb writes it as a finding): "checks passed: build, tests" or "check build failed (exit 3): ...".
 * Up to cap-1 bytes, lines kept, control characters but newline dropped. 0: nothing yet or no log. */
int board_detail(const char *db, int64_t id, char *out, int cap);

#endif
