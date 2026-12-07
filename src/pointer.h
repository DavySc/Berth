/* pointer.h - what the mouse does to a terminal: which cell it is on, selecting,
 * the wheel, and which buttons a program believes are down.
 *
 * Thread: any one at a time.
 * Locks: none of its own. The caller guards the terminal for calls that take
 *        one.
 * Owns: nothing; the selection's anchor is the caller's. */
#ifndef BERTH_POINTER_H
#define BERTH_POINTER_H

#include <ghostty/vt.h>
#include <stdbool.h>
#include <stdint.h>

#include "layout.h" /* Box */

/* The viewport cell under a pixel, clamped into the grid. */
GhosttyPoint pointer_cell(Box grid, int cell_w, int cell_h, int cols, int rows, int x, int y);

typedef struct {
  int count;      /* 1 click, 2 word, 3 line */
  int x, y;       /* where the last one was */
  uint64_t at_ms;
} Clicks;

/* A press at (x, y): one more of a series when it is soon and near enough. */
int pointer_click(Clicks *c, int x, int y, uint64_t now_ms, uint32_t double_ms, int cell_w, int cell_h);

/* A press that selects. One click only sets the anchor; two take the word,
 * three the line. *screen: the screen it happened on. */
void select_begin(GhosttyTerminal t, GhosttyPoint cell, int clicks, GhosttyTrackedGridRef *anchor,
                  GhosttyTerminalScreen *screen);
/* Dragged to a cell. A program that switched screens meanwhile drops the
 * anchor, which ends the drag's selection. */
void select_extend(GhosttyTerminal t, GhosttyPoint cell, bool block, GhosttyTrackedGridRef *anchor,
                   GhosttyTerminalScreen screen);
bool select_any(GhosttyTerminal t);

typedef enum {
  WHEEL_NOTHING,
  WHEEL_SCROLL, /* move the view by .lines rows, negative: up */
  WHEEL_ARROWS, /* send .arrow .lines times: a full-screen program has no scrollback */
} WheelDo;

typedef struct {
  WheelDo what;
  int lines;
  const char *arrow; /* 3 bytes */
} Wheel;

/* For a program that is not following the mouse. notches: positive is away
 * from you (up). */
Wheel pointer_wheel(GhosttyTerminal t, int notches, int scroll_lines);

/* The buttons a program following the mouse believes are down. Motion is
 * reported with one of them, which is always one that is still down. */
typedef struct {
  unsigned held; /* a bit per GhosttyMouseButton; 0: none */
  GhosttyMouseButton motion;
} Buttons;

void buttons_press(Buttons *b, GhosttyMouseButton button);
/* False when it was not down, so there is nothing to report. */
bool buttons_release(Buttons *b, GhosttyMouseButton button);
/* Releases one of those still down (left, middle, right): for when the releases
 * will never arrive. False: none left. */
bool buttons_drop(Buttons *b, GhosttyMouseButton *released);

#endif
