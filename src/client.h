/* client.h - the window's side of the connection to the session host.
 * Everything here is called from the UI thread; one reader thread feeds panes. */
#ifndef BERTH_CLIENT_H
#define BERTH_CLIENT_H

#include "berth.h"
#include "wire.h"

typedef struct {
  bool old_host;                 /* a host from another build still holds sessions */
  char layout[WORKSPACE_MAX_TEXT];
  size_t layout_len;
} Attached;

/* Finds a session with no window (or starts a host) and creates a pane for
 * everything it holds. session NULL: the first free numbered one. */
bool client_attach(const wchar_t *session, HWND hwnd, const Settings *s, Attached *out);
int client_new_id(void);
void client_send(const WireMsg *m, const void *data, size_t len); /* never blocks */
void client_config(const Settings *s);
/* The folder (UTF-8) the next new pane starts in. */
void client_start_folder(const Settings *s, const char *folder);
void client_layout(const char *text, size_t len); /* sent only when it changed */
int client_busy(void);                  /* panes running something; waits up to 1 s */
void client_detach(bool end_sessions);  /* end: kill every program first */
void client_kill(const wchar_t *session); /* stop hosts; NULL: all numbered ones */

#endif
