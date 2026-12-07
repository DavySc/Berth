/* render.h - drawing the window.
 *
 * Thread: UI only.
 * Locks: takes each pane's lock in turn while reading it.
 * Owns: where the tabs and buttons were last drawn, and the frame timings.
 *       The draw_* functions are only valid while a frame is being built. */
#ifndef BERTH_RENDER_H
#define BERTH_RENDER_H

#include "win.h"
#include <stdbool.h>

#include "layout.h"

typedef enum { ALIGN_LEFT, ALIGN_CENTER, ALIGN_RIGHT } Align;
typedef struct { unsigned frames; float p50, p99, max; } RenderStats; /* ms */

/* Builds and draws the whole window. capture: also save it as a BMP. */
bool render_frame(bool present, const wchar_t *capture);
RenderStats render_stats(bool reset);
unsigned render_rebuilds(void);               /* the glyph atlas ran out */
int render_tab_at(int x, int y);              /* tab index, ntabs for "+", or -1 */
int render_tab_close_at(int x, int y);        /* tab whose close button this is, or -1 */
bool render_settings_hint_at(int x, int y);   /* the status bar's "settings" */
int render_hover_at(int x, int y);            /* changes when the highlight should */
void draw_fill(int x, int y, int w, int h, COLORREF c);
void draw_round(Box b, int radius, COLORREF c);
void draw_panel(Box b, int radius, COLORREF fill, COLORREF edge);
void draw_shadow(Box b, int radius, int blur, COLORREF bg); /* under a raised panel */
int draw_keycap(int right, int mid_y, const wchar_t *keys, COLORREF base, COLORREF fg); /* width */
void draw_label(Box r, const wchar_t *s, bool bold, COLORREF c, Align align);

#endif
