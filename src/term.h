/* term.h - what the window and the session host both do with a libghostty
 * terminal. The host's terminal is the real one; a window keeps a copy. */
#ifndef BERTH_TERM_H
#define BERTH_TERM_H

#include <ghostty/vt.h>
#include <stdbool.h>
#include <assert.h>
#include <wchar.h>

#include "settings.h"
#include "status.h"

/* A tracked unfinished escape sequence, so a snapshot can be taken mid-stream. */
/* Pure, as the session host's core and its simulator need it to be. */
static_assert(sizeof(wchar_t) == 2, "titles are UTF-16");
#define TERM_CONTINUATION_MAX ((size_t)1024 * 1024)

/* Colors; cursor_too also re-applies the default cursor, which writes to the
 * terminal and so must not happen right after restoring a snapshot. */
void term_apply_settings(GhosttyTerminal t, const Settings *s, bool cursor_too);
void term_apply_scrollback(GhosttyTerminal t, const Settings *s);
/* The program a command line starts: what a pane is called until the program
 * names itself (the newer ConPTY no longer does that for PowerShell). */
void term_program_title(const wchar_t *cmdline, wchar_t *out, int cap);
bool term_status_report(const GhosttyTerminalProgramStatus *in, StatusReport *out);
void term_title(GhosttyTerminal t, wchar_t *out, int cap);
int term_progress(const GhosttyTerminalProgressReport *r);
GhosttyColorScheme term_color_scheme(const Settings *s);

/* The second half of a wide character (or the gap it left at a line's end). */
#define TERM_TAIL 0xFFFFFFFFu

/* Row y of the whole screen (0: oldest scrollback) as one codepoint per cell,
 * 0 for an empty one. Returns how many cells were written. wraps: the line goes
 * on in the next row; continues: it started in the one before. */
int term_row(GhosttyTerminal t, uint32_t y, uint32_t *cells, int cap, bool *wraps, bool *continues);

#endif
