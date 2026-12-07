/* pointer.c - selecting, the wheel and held buttons. */
#include "pointer.h"

GhosttyPoint pointer_cell(Box grid, int cell_w, int cell_h, int cols, int rows, int x, int y) {
  int cx = (x - grid.x) / (cell_w > 0 ? cell_w : 1);
  int cy = (y - grid.y) / (cell_h > 0 ? cell_h : 1);
  if (cx >= cols) cx = cols - 1;
  if (cy >= rows) cy = rows - 1;
  if (cx < 0) cx = 0;
  if (cy < 0) cy = 0;
  GhosttyPoint pt = { .tag = GHOSTTY_POINT_TAG_VIEWPORT };
  pt.value.coordinate.x = (uint16_t)cx;
  pt.value.coordinate.y = (uint32_t)cy;
  return pt;
}

static int apart(int a, int b) { return a > b ? a - b : b - a; }

int pointer_click(Clicks *c, int x, int y, uint64_t now_ms, uint32_t double_ms, int cell_w, int cell_h) {
  bool near_last = apart(x, c->x) < cell_w && apart(y, c->y) < cell_h;
  c->count = near_last && now_ms - c->at_ms <= double_ms ? c->count % 3 + 1 : 1;
  c->at_ms = now_ms;
  c->x = x;
  c->y = y;
  return c->count;
}

void select_begin(GhosttyTerminal t, GhosttyPoint cell, int clicks, GhosttyTrackedGridRef *anchor,
                  GhosttyTerminalScreen *screen) {
  GhosttyGridRef ref;
  GhosttySelection sel;
  ghostty_terminal_set(t, GHOSTTY_TERMINAL_OPT_SELECTION, NULL);
  if (*anchor) {
    ghostty_tracked_grid_ref_free(*anchor);
    *anchor = NULL;
  }
  if (ghostty_terminal_get(t, GHOSTTY_TERMINAL_DATA_ACTIVE_SCREEN, screen) != GHOSTTY_SUCCESS)
    *screen = GHOSTTY_TERMINAL_SCREEN_PRIMARY;
  if (ghostty_terminal_grid_ref(t, cell, &ref) != GHOSTTY_SUCCESS) return;
  if (clicks == 2) {
    GhosttyTerminalSelectWordOptions o = GHOSTTY_INIT_SIZED(GhosttyTerminalSelectWordOptions);
    o.ref = ref;
    if (ghostty_terminal_select_word(t, &o, &sel) == GHOSTTY_SUCCESS)
      ghostty_terminal_set(t, GHOSTTY_TERMINAL_OPT_SELECTION, &sel);
  } else if (clicks == 3) {
    GhosttyTerminalSelectLineOptions o = GHOSTTY_INIT_SIZED(GhosttyTerminalSelectLineOptions);
    o.ref = ref;
    if (ghostty_terminal_select_line(t, &o, &sel) == GHOSTTY_SUCCESS)
      ghostty_terminal_set(t, GHOSTTY_TERMINAL_OPT_SELECTION, &sel);
  } else if (ghostty_terminal_grid_ref_track(t, cell, anchor) != GHOSTTY_SUCCESS) {
    *anchor = NULL;
  }
}

void select_extend(GhosttyTerminal t, GhosttyPoint cell, bool block, GhosttyTrackedGridRef *anchor,
                   GhosttyTerminalScreen screen) {
  if (!*anchor) return;
  GhosttySelection sel = { 0 };
  /* the library requires both ends to be on the screen that is showing */
  GhosttyTerminalScreen now = screen;
  ghostty_terminal_get(t, GHOSTTY_TERMINAL_DATA_ACTIVE_SCREEN, &now);
  if (now != screen) {
    ghostty_tracked_grid_ref_free(*anchor);
    *anchor = NULL;
  } else if (ghostty_tracked_grid_ref_snapshot(*anchor, &sel.start) == GHOSTTY_SUCCESS &&
             ghostty_terminal_grid_ref(t, cell, &sel.end) == GHOSTTY_SUCCESS) {
    sel.rectangle = block;
    ghostty_terminal_set(t, GHOSTTY_TERMINAL_OPT_SELECTION, &sel);
  }
}

bool select_any(GhosttyTerminal t) {
  GhosttySelection sel;
  return ghostty_terminal_get(t, GHOSTTY_TERMINAL_DATA_SELECTION, &sel) == GHOSTTY_SUCCESS;
}

Wheel pointer_wheel(GhosttyTerminal t, int notches, int scroll_lines) {
  int steps = notches > 0 ? notches : -notches;
  if (steps > 10) steps = 10;
  Wheel w = { WHEEL_NOTHING, steps * scroll_lines, NULL };
  GhosttyTerminalScreen screen = GHOSTTY_TERMINAL_SCREEN_PRIMARY;
  GhosttyTerminalModeConfig app_cursor = { .mode = ghostty_mode_new(1, false) };
  GhosttyTerminalModeConfig arrows = { .mode = GHOSTTY_MODE_MOUSE_ALTERNATE_SCROLL };
  if (!notches) return w;
  ghostty_terminal_get(t, GHOSTTY_TERMINAL_DATA_MODE, &arrows);
  ghostty_terminal_get(t, GHOSTTY_TERMINAL_DATA_ACTIVE_SCREEN, &screen);
  ghostty_terminal_get(t, GHOSTTY_TERMINAL_DATA_MODE, &app_cursor);
  if (screen != GHOSTTY_TERMINAL_SCREEN_ALTERNATE) {
    w.what = WHEEL_SCROLL;
    if (notches > 0) w.lines = -w.lines;
  } else if (arrows.value) { /* less, man; mode 1007 turns it off */
    w.what = WHEEL_ARROWS;
    w.arrow = notches > 0 ? (app_cursor.value ? "\x1bOA" : "\x1b[A") : (app_cursor.value ? "\x1bOB" : "\x1b[B");
  }
  return w;
}

static const GhosttyMouseButton plain_buttons[] = { GHOSTTY_MOUSE_BUTTON_LEFT, GHOSTTY_MOUSE_BUTTON_MIDDLE,
                                                    GHOSTTY_MOUSE_BUTTON_RIGHT };

static unsigned bit(GhosttyMouseButton b) { return 1u << (unsigned)b; }

void buttons_press(Buttons *b, GhosttyMouseButton button) {
  if (!b->held) b->motion = button;
  b->held |= bit(button);
}

bool buttons_release(Buttons *b, GhosttyMouseButton button) {
  if (!(b->held & bit(button))) return false;
  b->held &= ~bit(button);
  for (int i = 0; b->held && !(b->held & bit(b->motion)) && i < 3; i++)
    b->motion = plain_buttons[i];
  return true;
}

bool buttons_drop(Buttons *b, GhosttyMouseButton *released) {
  for (int i = 0; i < 3; i++) {
    if (!(b->held & bit(plain_buttons[i]))) continue;
    *released = plain_buttons[i];
    return buttons_release(b, plain_buttons[i]);
  }
  b->held = 0;
  return false;
}
