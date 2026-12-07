/* urls.h - web addresses on the screen, and which of them may be opened. A
 * program chooses both what the screen says and where an OSC 8 link goes, so
 * only http and https are ever handed out.
 *
 * Thread: UI only (it works in static buffers).
 * Locks: none of its own. The caller guards the terminal.
 * Owns: nothing. */
#ifndef BERTH_URLS_H
#define BERTH_URLS_H

#include <ghostty/vt.h>
#include <stdbool.h>
#include <stddef.h> /* wchar_t; <wchar.h> would have to follow windows.h */

#include "spans.h"

#define URL_UNITS 2048

/* The address written out in the text at a viewport cell, following a line that
 * wraps. Fills url (URL_UNITS) and, if asked, adds the visible cells it covers
 * to spans, which has room for cap and holds *nspans. */
bool url_written(GhosttyTerminal t, int col, int row, wchar_t *url, Span *spans, int cap, int *nspans);

typedef enum {
  URL_NONE,
  URL_OPEN,    /* url holds an http or https address */
  URL_REFUSED, /* a link to something else: say so, open nothing */
} UrlDo;

/* What a middle click on a viewport cell asks for. An OSC 8 link goes before an
 * address in the text; plain: look for those too. */
UrlDo url_click(GhosttyTerminal t, GhosttyPoint cell, bool plain, wchar_t *url);
/* Whether there is something to click, for the pointer's shape. */
bool url_under(GhosttyTerminal t, GhosttyPoint cell, bool plain);

#endif
