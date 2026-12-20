/* mouse.h - clicks, drags, the wheel, and web addresses under the pointer.
 *
 * Thread: UI only.
 * Locks: takes the pane lock itself, except mouse_link_spans (caller holds it).
 * Owns: the drag in progress and libghostty's mouse encoder. */
#ifndef BERTH_MOUSE_H
#define BERTH_MOUSE_H

#include "win.h"
#include <stdbool.h>

#include "pane.h"
#include "spans.h"

bool mouse_init(void);
bool mouse_message(HWND h, UINT m, WPARAM wp, LPARAM lp);
void mouse_tick(void);                        /* focus-follows-mouse, autoscroll */
void mouse_end_drag(void);                    /* a drag of the mouse ends: a window opened over it */
bool mouse_over_link(int x, int y);           /* a web address a middle click would open */
const wchar_t *mouse_last_url(void);          /* scripted runs open nothing */
int mouse_link_spans(Pane *p, Span *out, int cap);

#endif
