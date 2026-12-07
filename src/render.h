/* render.h - drawing the window: collect (render.c), build (frame.h), present
 * (gpu.h).
 *
 * Thread: UI only.
 * Locks: takes each pane's lock in turn while reading it.
 * Owns: the snapshot's buffers, where the tabs and buttons were last drawn, and
 *       the frame timings. */
#ifndef BERTH_RENDER_H
#define BERTH_RENDER_H

#include "win.h"
#include <stdbool.h>

typedef struct { unsigned frames; float p50, p99, max; } RenderStats; /* ms */

/* Builds and draws the whole window. capture: also save it as a BMP. */
bool render_frame(bool present, const wchar_t *capture);
RenderStats render_stats(bool reset);
unsigned render_rebuilds(void);               /* the glyph atlas ran out */
int render_tab_at(int x, int y);              /* tab index, ntabs for "+", or -1 */
int render_tab_close_at(int x, int y);        /* tab whose close button this is, or -1 */
bool render_settings_hint_at(int x, int y);   /* the status bar's "settings" */
int render_hover_at(int x, int y);            /* changes when the highlight should */

#endif
