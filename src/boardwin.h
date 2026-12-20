/* boardwin.h - the task board in the window (Ctrl+Shift+K): keys, mouse, drag, and the lb.exe it runs for a move.
 *
 * It is the palette's other face: app.palette.open with app.palette.tasks set. The window never writes to
 * the log itself; a move is `lb.exe ready|propose|release|reopen N`, run on its own, and the log is read again
 * when it is done (design/tasks.md).
 *
 * Thread: UI only.  Locks: none.
 * Owns: the one lb.exe it has running, and what it read of the log. */
#ifndef BERTH_BOARDWIN_H
#define BERTH_BOARDWIN_H

#include <stdbool.h>

#include "frame.h"
#include "keys.h"

void tasks_open(void);
void tasks_close(void);
bool tasks_key(const KeyPress *k);
/* A press. False: it was outside the board (a tab, the status bar), so the board is closed and the press is the window's. */
bool tasks_down(int x, int y, bool right);
void tasks_move(int x, int y);
void tasks_up(int x, int y);
void tasks_cancel_drag(void); /* the mouse was taken away */
void tasks_wheel(int dir);
/* Every 100 ms while the board is open: reads the log again now and then, and sees lb.exe finish. True: redraw. */
bool tasks_tick(void);
void tasks_view(BoardView *v, int width, int height);

#endif
