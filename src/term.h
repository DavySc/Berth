/* term.h - what the window and the session host both do with a libghostty
 * terminal. The host's terminal is the real one; a window keeps a copy. */
#ifndef BERTH_TERM_H
#define BERTH_TERM_H

#include "win.h"
#include <ghostty/vt.h>
#include <stdbool.h>

#include "settings.h"
#include "status.h"

/* A tracked unfinished escape sequence, so a snapshot can be taken mid-stream. */
#define TERM_CONTINUATION_MAX ((size_t)1024 * 1024)

/* Colors; cursor_too also re-applies the default cursor, which writes to the
 * terminal and so must not happen right after restoring a snapshot. */
void term_apply_settings(GhosttyTerminal t, const Settings *s, bool cursor_too);
void term_apply_scrollback(GhosttyTerminal t, const Settings *s);
bool term_status_report(const GhosttyTerminalProgramStatus *in, StatusReport *out);
void term_title(GhosttyTerminal t, wchar_t *out, int cap);
int term_progress(const GhosttyTerminalProgressReport *r);
GhosttyColorScheme term_color_scheme(const Settings *s);

#endif
