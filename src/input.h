/* input.h - the keyboard and the clipboard: shortcuts first, then the program.
 *
 * Thread: UI only.
 * Locks: takes the pane lock itself; the caller holds none.
 * Owns: libghostty's key encoder. */
#ifndef BERTH_INPUT_H
#define BERTH_INPUT_H

#include "win.h"
#include <ghostty/vt.h>
#include <stdbool.h>

#include "keys.h"
#include "pane.h"

bool input_init(void);
void input_key(const KeyPress *k);            /* bindings, then the pty */
void input_text(const wchar_t *s, int n);     /* IME and injected characters */
bool input_message(HWND h, UINT m, WPARAM wp, LPARAM lp); /* keyboard messages */
void input_paste(Pane *p);
/* Dropped files: their paths, quoted, as if pasted. Enter is not pressed. */
void input_insert_paths(Pane *p, const wchar_t *const *paths, int n);
bool input_copy(Pane *p);                     /* false: nothing reached the clipboard */
const wchar_t *input_last_copy(void);         /* scripted runs leave the clipboard alone */
int input_clipboard(wchar_t *out, int cap);   /* characters copied */
GhosttyMods input_mods(void);
void input_focus_sync(void);                  /* mode 1004 reports, once per loop turn */

#endif
