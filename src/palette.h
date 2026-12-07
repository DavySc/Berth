/* palette.h - the command palette: every action and setting, searchable.
 *
 * Thread: UI only.  Locks: none.
 * Owns: nothing; its state is app.palette. */
#ifndef BERTH_PALETTE_H
#define BERTH_PALETTE_H

#include <stdbool.h>
#include <stddef.h> /* wchar_t; <wchar.h> would have to follow windows.h */

#include "actions.h"
#include "frame.h"
#include "input.h"

typedef struct {
  bool open;
  wchar_t query[64];
  int qlen;
  int sel, top;
} Palette;

void palette_open(void);
void palette_close(void);
bool palette_key(const KeyPress *k);
bool palette_click(int x, int y, bool right);
void palette_wheel(int dir);
/* The update step before a frame: what the panel shows in a window this size. */
void palette_view(PaletteView *v, int width, int height);
const wchar_t *palette_hint(Action a);        /* current shortcut text */

#endif
