/* events.h - what the other threads tell the UI thread, as window messages.
 *
 * Thread: posted by the link's reader, handled by the UI thread (main.c).
 * Locks: -.  Owns: nothing; wParam and lParam are plain numbers. */
#ifndef BERTH_EVENTS_H
#define BERTH_EVENTS_H

#include "win.h"

#define WM_APP_OUTPUT (WM_APP + 1) /* wParam = pane id: repaint */
#define WM_APP_META   (WM_APP + 2) /* wParam = pane id: title, status, bell, clipboard */
#define WM_APP_EXIT   (WM_APP + 3) /* wParam = pane id, lParam = exit code */
#define WM_APP_FAILED (WM_APP + 4) /* wParam = pane id: the command did not start */
#define WM_APP_LOST   (WM_APP + 5) /* the session host went away */
#define WM_APP_SIZED  (WM_APP + 6) /* wParam = pane id: a resize was answered */

#endif
