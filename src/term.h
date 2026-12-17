/* term.h - what the window and the session host both do with a libghostty
 * terminal. The host's terminal is the real one; a window keeps a copy.
 *
 * Thread: whoever guards the terminal.  Locks: none.
 * Owns: nothing; borrows the terminal and the PaneMeta. */
#ifndef BERTH_TERM_H
#define BERTH_TERM_H

#include <ghostty/vt.h>
#include <stdbool.h>
#include <assert.h>
#include <stddef.h> /* wchar_t; <wchar.h> would have to follow windows.h */

#include "settings.h"
#include "status.h"

/* A tracked unfinished escape sequence, so a snapshot can be taken mid-stream. */
/* Pure, as the session host's core and its simulator need it to be. */
#define TERM_CONTINUATION_MAX ((size_t)1024 * 1024)

/* ------------------------------------------------------------------ what a program says
 * Both ends keep a PaneMeta from the same output with the same callbacks. */
typedef enum { TERM_TITLE, TERM_STATUS, TERM_PROGRESS, TERM_PROMPT, TERM_NOTIFY, TERM_UNKNOWN } TermChange;

typedef struct {
  PaneMeta *meta;
  /* told after meta changed, from inside vt_write; may be NULL. reported is
   * the new state for TERM_STATUS, ST_NONE otherwise. */
  void (*changed)(void *owner, TermChange what, StatusState reported);
  void *owner;
  /* An OSC the library does not know, handed to the owner inside vt_write.
   * NULL: none is reported. The bytes are borrowed for the call only. */
  void (*unknown)(void *owner, const uint8_t *content, size_t len, bool bel, bool truncated);
} TermWatch;

/* Makes w the terminal's userdata and installs the callbacks that keep
 * w->meta. The owner's other callbacks are handed w too, and reach their own
 * state through w->owner. */
bool term_watch(GhosttyTerminal t, TermWatch *w);

/* Colors; cursor_too also re-applies the default cursor, which writes to the
 * terminal and so must not happen right after restoring a snapshot. */
void term_apply_settings(GhosttyTerminal t, const Settings *s, bool cursor_too);
void term_apply_scrollback(GhosttyTerminal t, const Settings *s);
/* The program a command line starts: what a pane is called until the program
 * names itself (the newer ConPTY no longer does that for PowerShell). */
void term_program_title(const wchar_t *cmdline, wchar_t *out, int cap);
GhosttyColorScheme term_color_scheme(const Settings *s);

/* The second half of a wide character (or the gap it left at a line's end). */
#define TERM_TAIL 0xFFFFFFFFu

/* Row y of the whole screen (0: oldest scrollback) as one codepoint per cell,
 * 0 for an empty one. Returns how many cells were written. wraps: the line goes
 * on in the next row; continues: it started in the one before. */
int term_row(GhosttyTerminal t, uint32_t y, uint32_t *cells, int cap, bool *wraps, bool *continues);

/* The text of a terminal as UTF-8, one line per row (rows the terminal wrapped are joined),
 * every line ending in \n, blank rows at the bottom left out. scrollback: from the oldest
 * row, else only the screen; trim: no spaces at the end of a line; max_rows: only the last
 * so many rows, 0 for all. Allocated with malloc, to be freed by the caller; NULL with
 * *len 0 for no text. If it would pass `limit` bytes, or means reading more than row_limit
 * rows, the blank ones at the bottom included (or memory runs out): NULL and *too_big. */
uint8_t *term_capture(GhosttyTerminal t, bool scrollback, bool trim, uint32_t max_rows, size_t limit,
                      uint32_t row_limit, size_t *len, bool *too_big);

#endif
