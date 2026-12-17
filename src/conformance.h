/* conformance.h - the case tables in tests/conformance: a portable statement
 * of what a correct terminal does with a byte stream, and the runner that
 * checks this build against them. The tables are text; any implementation can
 * read them. Pure C, no Windows; the bytes are a program's output, so none of
 * it is trusted.
 *
 * The format. '#' starts a comment to the end of the line. A case starts with
 * "case NAME" at the left edge; its steps follow, indented, one per line:
 *
 *   feed bytes          into a fresh terminal, the rest of the line, escaped
 *                       as in C (\a \b \e \f \n \r \t \v \xNN \\ \"); the
 *                       bytes the terminal answers are recorded from here
 *   size COLS ROWS      the terminal for this case (default 80 24), first
 *   split               the case's one feed is also run cut at every byte
 *                       boundary: a parser must survive any cut of any stream
 *   known-divergence WHY  this build differs: reported every run, never failed
 *   expect ...          checked at the point it appears:
 *     cursor COL ROW | pending wrap|nowrap | visible|hidden
 *     row N "text"     | wrapped N on|off | reply "bytes"
 *     mode WORD on|off | screen primary|alternate
 *     cell R C bold=on|off italic=on|off faint=on|off blink=on|off
 *          inverse=on|off invisible=on|off strike=on|off overline=on|off
 *          underline=none|single|double|curly fg=NN|rrggbb|default bg=...
 *     link R C "url"   | title "t" | pwd "t" | scrollback N
 *     progress N|none|indeterminate|error|pause | prompt R
 *     unknown "content" [st|bel] [truncated]
 *          what the terminal handed to the unknown-sequence callback
 *          since the last feed, the number at the start included
 *
 * The mode words: wrap insert origin reverse cursor-keys bracketed-paste
 * focus synchronized alt-screen alt-screen-legacy.
 *
 * Unknown words and wrong argument counts are errors, so a misspelled check
 * cannot pass silently. Parse borrows the text; format writes a canonical
 * form that parses back to the same cases.
 *
 * Thread: one at a time; the runner keeps scratch buffers and no terminal is
 * guarded here.  Locks: none.  Owns: nothing; borrows the text, the cases
 * and the result. */
#ifndef BERTH_CONFORMANCE_H
#define BERTH_CONFORMANCE_H

#include <ghostty/vt.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define CONF_MAX_CASES 512       /* in one table */
#define CONF_MAX_STEPS 64        /* feeds and expectations, in one case */
#define CONF_MAX_TEXT 4096       /* decoded bytes of any one quoted string */
#define CONF_SPLIT_FEED_MAX 512  /* a split case's feed: the case runs once per cut */
#define CONF_NAME_MAX 120        /* a case name, bytes */
#define CONF_DETAIL_MAX 256       /* how a failure explains itself */

/* ------------------------------------------------------------------ a case */
typedef enum {
  CONF_FEED, CONF_CURSOR, CONF_PENDING, CONF_VISIBLE, CONF_ROW, CONF_WRAPPED,
  CONF_REPLY, CONF_MODE, CONF_SCREEN, CONF_CELL, CONF_LINK, CONF_TITLE, CONF_PWD,
  CONF_SCROLLBACK, CONF_PROGRESS, CONF_PROMPT, CONF_UNKNOWN
} ConfStepKind;

/* What one "expect cell" asks. A flag is in `want` or `off` when the case
 * says bold=on|off, and in neither when it does not say. */
typedef struct {
  uint16_t want, off;
  int underline; /* -1: not asked; else a GhosttySgrUnderline value */
  bool fg_check, bg_check;
  uint8_t fg_kind, bg_kind; /* 0: default  1: palette  2: rgb */
  uint32_t fg, bg;          /* palette index 0..255, or 0xRRGGBB */
} ConfCell;

typedef struct {
  ConfStepKind kind;
  int a, b;                /* cursor: col row. row/prompt/wrapped: row. cell/link: row col */
  bool on;                 /* pending, visible, wrapped, mode, screen(alternate) */
  GhosttyMode mode;
  const char *p;           /* the quoted string, still as written: feed, reply,
                           * row text, title, pwd, link. Points into the text. */
  size_t n;
  ConfCell cell;
  int prog;                /* progress: 0..100, or -1 none, 101 indeterminate, 102 error, 103 pause */
} ConfStep;

typedef struct {
  const char *name;
  size_t name_len;
  int line;                /* where it starts, for reports */
  int cols, rows;          /* 0 0: the default 80 24 */
  bool split;
  const char *divergence;  /* NULL: none. The rest of the line, trimmed */
  size_t divergence_len;
  int nsteps;
  ConfStep steps[CONF_MAX_STEPS];
} ConfCase;

typedef struct {
  int ncases;
  ConfCase cases[CONF_MAX_CASES];
} Conformance;

/* Reads one table. text is borrowed: the cases point into it, so it must
 * outlive them. On false, err says "line N: ...". err_cap >= 1; err always
 * ends. */
bool conformance_parse(const char *text, size_t len, Conformance *out, char *err, size_t err_cap);

/* The cases back as canonical text: the same cases parse out of it again.
 * Returns the bytes written (without the terminator), or 0 if cap is too
 * small. Comments are not kept; the format is the case list. */
size_t conformance_format(const Conformance *t, char *out, size_t cap);

/* ------------------------------------------------------------------ running */
typedef enum { CONF_PASS, CONF_FAIL, CONF_DIVERGES, CONF_RESOLVED } ConfStatus;

typedef struct {
  ConfStatus status;
  int step;                /* which one failed, -1 none */
  int variants;            /* how many runs the case took: one, plus one per cut */
  char detail[CONF_DETAIL_MAX];
} ConfResult;

/* Runs one case against this build: a fresh terminal of the case's size, each
 * feed written, each expectation checked where it stands. A split case also
 * runs its feed cut at every byte boundary. A case marked known-divergence
 * that fails is CONF_DIVERGES, not CONF_FAIL; one that passes is
 * CONF_RESOLVED, so its mark can go. Returns false only when the case cannot
 * run at all (the terminal itself would not start): detail says so. */
bool conformance_run(const ConfCase *c, ConfResult *out);

#endif
