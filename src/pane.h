/* pane.h - the window's copy of one terminal. The program itself lives in the
 * session host: output arrives over the link, input goes back, and this copy
 * never answers queries.
 *
 * Thread: UI, except pane_apply and pane_report_exit (the link's reader).
 * Locks: a table lock (internal), then one lock per pane. Whoever reads or
 *        changes p->term, or a field marked [lock], holds that pane's lock, and
 *        calls no window function while holding it.
 * Owns: the Pane, its terminal and render state. */
#ifndef BERTH_PANE_H
#define BERTH_PANE_H

#include "win.h"
#include <ghostty/vt.h>
#include <stdbool.h>
#include <stdint.h>

#include "layout.h"
#include "mirror.h"
#include "settings.h"
#include "status.h"
#include "term.h"
#include "wire.h"

typedef struct Pane {
  int id;

  SRWLOCK lock; /* guards term and everything marked [lock] */
  DWORD owner;  /* thread holding it, 0 when free: for assertions */
  volatile LONG ui_waiting;
  GhosttyTerminal term;                 /* [lock] */
  GhosttyRenderState rs;                /* UI thread */
  GhosttyRenderStateRowIterator rows_it;
  GhosttyRenderStateRowCells cells;
  GhosttyTrackedGridRef anchor;         /* selection start, UI thread under lock */

  volatile LONG output_posted, meta_posted;
  volatile LONG output_seq; /* counts chunks of output */

  /* written by the terminal's callbacks, read by the UI thread: [lock] */
  PaneMeta meta;       /* title, progress, status: what the host keeps too */
  TermWatch watch;     /* how the callbacks find them */
  bool bell;
  wchar_t *pending_clip;
  bool flash_wanted;
  bool render_held;    /* synchronized output (mode 2026) */
  ULONGLONG held_since;

  /* UI thread only */
  int cols, rows, cell_w, cell_h; /* wanted; the terminal follows (mirror.h) */
  MirrorAsk size;      /* getting the host to agree */
  Box box;             /* whole pane area in client pixels */
  Box grid;            /* the character grid inside it */
  bool exited;
  bool lost;           /* no connection to the host: state unknown */
  DWORD exit_code;
  ULONGLONG bell_until;
} Pane;

bool pane_create(Pane **out, HWND hwnd, const wchar_t *cmdline, const char *folder, int cols, int rows,
                 int cell_w, int cell_h, const Settings *s);
void pane_destroy(Pane *p);     /* forget it here; the program runs on */
void pane_destroy_all(void);
void pane_kill(Pane *p);        /* end the program, then forget it */
Pane *pane_by_id(int id);
int pane_ids(int *out, int cap); /* oldest first */
/* a pane the host already has, then its terminal */
void pane_adopt(HWND hwnd, int id, int cols, int rows, const Settings *s,
                const PaneMeta *meta, bool exited, DWORD exit_code);
void pane_restore(Pane *p, const uint8_t *snapshot, size_t len, const Settings *s);
/* from the link's reader thread */
void pane_apply(const WireMsg *m); /* output or a new size for one pane */
void pane_report_exit(int id, DWORD code);

void pane_size_answered(int id);   /* WM_APP_SIZED: ask for the next, if any */
void pane_write(Pane *p, const void *data, size_t len); /* never blocks */
void pane_resize(Pane *p, int cols, int rows, int cell_w, int cell_h);
void pane_apply_settings(Pane *p, const Settings *s, bool cursor_too); /* colors, cursor */
void pane_lock(Pane *p);
void pane_unlock(Pane *p);
void pane_assert_locked(const Pane *p); /* by this thread */

#endif
