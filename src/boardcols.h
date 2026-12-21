/* boardcols.h - the task board as columns: which card sits where, what a drop or a key does, where
 * everything is. No window, no log: a test builds the tasks by hand (design/tasks.md).
 *
 * Thread: any.  Locks: none.
 * Owns: nothing; the caller holds the arrays. */
#ifndef BERTH_BOARDCOLS_H
#define BERTH_BOARDCOLS_H

#include <stdbool.h>
#include <stddef.h> /* wchar_t */
#include <stdint.h>

#include "board.h"
#include "layout.h" /* Box */

typedef enum { COL_IDEAS, COL_CAN, COL_DOING, COL_DONE, COL_N } BoardCol;

/* What a card looks like: seven states. Waiting sits in "Can start", dimmed. */
typedef enum { CS_IDEA, CS_CAN, CS_WAITING, CS_HERE, CS_ELSEWHERE, CS_IDLE, CS_DONE } CardState;

typedef struct { int idx[BOARD_MAX]; int n; } ColList; /* indexes into the task array, in order */
typedef struct { ColList col[COL_N]; } Columns;

BoardCol board_col_of(CardState s);
/* my_session: this window's. pane_here: the claiming pane is one of this window's. */
CardState board_state(const BoardTask *t, const char *my_session, bool pane_here, int64_t now);
/* Deals the tasks into columns, keeping those whose "#id title" holds filter (any case). */
void board_split(const BoardTask *t, const CardState *state, int n, const wchar_t *filter, Columns *out);
/* The card's title line and its second line. */
void board_title(const BoardTask *t, wchar_t *out, int cap);
/* What a finished task said it did, on one line ("" if nothing). */
void board_result(const BoardTask *t, wchar_t *out, int cap);
void board_sub(const BoardTask *t, CardState s, int64_t now, wchar_t *out, int cap);

/* ---- moving a card (by drop, or by R and P) */
typedef enum { OP_NONE, OP_READY, OP_PROPOSE, OP_RELEASE, OP_REOPEN } BoardOp;
/* What putting a card of this state into column `to` does. OP_NONE with *why set: it is not allowed, and why
 * says so. OP_NONE with *why NULL: nothing to do (same column). */
BoardOp board_move(CardState s, BoardCol to, const wchar_t **why);
/* The lb arguments of an op, for task `id`; returns how many (0 for OP_NONE). */
int board_op_args(BoardOp op, int64_t id, char args[4][24]);
bool board_can_start_on_tab(CardState s); /* dropping it on a tab starts it there */

/* ---- what the window shows before lb has answered (the next read of the log is the truth and replaces it) */
/* The array as board_load would deliver it after `lb ready|propose|release|reopen ID`. */
void board_apply_op(BoardTask *t, int n, int64_t id, BoardOp op);
/* The same for the args of board_reorder_args (`move ID --top|--bottom|--before M`). */
void board_apply_reorder(BoardTask *t, int n, char args[4][24], int nargs);

/* ---- putting a card in order inside its own column (a drop in the same column) */
bool board_reorderable(BoardCol col); /* the finished column is ordered by when they finished, not by hand */
/* The lb arguments for dropping the card at index `from` of `ids[0..n)` so that it lands at insert position `at` (0..n, counted before it
 * is taken out): `move ID --top|--bottom|--before M`. Returns how many (0: it would stay where it is). */
int board_reorder_args(const int64_t *ids, int n, int from, int at, char args[4][24]);

/* ---- starting by themselves (the setting "Start ready tasks by themselves") */
/* How many agents are at work: claimed cards, in this window, elsewhere, or quiet. */
int board_working(const CardState *state, int n);
/* The cards to start now, in the order the board shows them: ready, nothing it waits for, nobody on it, looked at by a person (not
 * a new import), not in `tried`. At most `max`. Returns the indexes in out. */
int board_autopick(const BoardTask *t, const CardState *state, int n, const int64_t *tried, int ntried, int max, int *out);
/* The agents-at-once the setting's choice index means (0 off). */
int board_auto_limit(int choice);

/* ---- the keys */
/* Moves the selection one step (dx columns, dy cards). Empty columns are stepped over. */
void board_step(const Columns *c, int *col, int *k, int dx, int dy);
/* Puts the selection on task `id` if it is shown; else keeps the column and clamps the card. */
void board_reselect(const Columns *c, const BoardTask *t, int64_t id, int *col, int *k);

/* ---- where everything is */
typedef struct {
  Box area, header, footer, drawer; /* drawer.w == 0: no details open */
  Box col[COL_N];
  int card_h, gap, head_h, pad, visible; /* visible: whole cards that fit in a column */
} BoardGeom;
void board_geom(BoardGeom *g, Box area, int dpi, bool drawer);
Box board_card_box(const BoardGeom *g, int col, int k, int first); /* first: the card at the top */
/* Where a card dropped at height y goes in column `col`: 0..n, n being after the last card. */
int board_insert_at(const BoardGeom *g, const Columns *c, const int first[COL_N], int col, int y);
/* The column x is in, or -1. Then the card y is on (k) or -1 for the empty part. */
int board_col_at(const BoardGeom *g, int x);
int board_card_at(const BoardGeom *g, const Columns *c, const int first[COL_N], int x, int y, int *col);
/* Keeps `first` so the card k shows. */
void board_scroll_to(const BoardGeom *g, int k, int n, int *first);

#endif
