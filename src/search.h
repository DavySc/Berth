/* search.h - one search through a terminal's scrollback: the text typed, the
 * matches, and which one you are on. libghostty-vt does the matching.
 *
 * Thread: any one at a time.
 * Locks: none of its own. The caller guards the terminal for every call that
 *        takes one, and for search_close, search_restart and search_feed. The
 *        others only touch the Search, so output can go on while they run.
 * Owns: the library's search, the tracked current match and two lists. */
#ifndef BERTH_SEARCH_H
#define BERTH_SEARCH_H

#include <ghostty/vt.h>
#include <stdbool.h>
#include <stddef.h> /* wchar_t; <wchar.h> would have to follow windows.h */
#include <stdint.h>

#include "keys.h"
#include "spans.h"

#define SEARCH_NEEDLE_MAX 127 /* UTF-16 units */

typedef struct {
  GhosttySelection *at;
  size_t cap;
} SearchList;

typedef struct { /* all zero: closed */
  GhosttySearch lib;
  wchar_t text[SEARCH_NEEDLE_MAX + 1];
  int len;
  bool from_copy;   /* opened with / in copy mode: Enter goes back there */
  bool want_select; /* jump to the newest match as soon as there is one */

  GhosttyTrackedGridRef current; /* start of the match you are on */
  GhosttyTerminalScreen screen;  /* the screen it is on */
  size_t total, index;           /* index: 0 is the newest match */
  bool busy, stale;              /* stale: index needs working out again */
  uint64_t counted_ms;
  uint32_t seen;                 /* the output already searched */

  /* what the terminal and view looked like at the last feed */
  bool fed;
  uint32_t fed_seq;
  uint64_t fed_offset, fed_rows;
  uint16_t fed_cols, fed_height;

  SearchList all, in_view; /* the library's matches, copied out for positions */
} Search;

typedef enum {
  SEARCH_NOT_MINE, /* a shortcut, perhaps */
  SEARCH_TAKEN,    /* nothing to do; the key must not reach the program */
  SEARCH_EDITED,   /* the text changed: search_restart */
  SEARCH_PASTE,    /* search_type with the clipboard, then search_restart */
  SEARCH_CLOSE,
  SEARCH_OLDER,
  SEARCH_NEWER,
  SEARCH_TO_COPY,  /* hand the current match to copy mode */
} SearchDo;

typedef enum {
  SEARCH_COMPLETE,
  SEARCH_RUNNING, /* search_tick: needs no lock */
  SEARCH_HUNGRY,  /* search_feed: reads the terminal */
  SEARCH_FAILED,
} SearchState;

bool search_open(Search *s, GhosttyTerminal t, bool from_copy);
void search_close(Search *s);

/* Edits the text for typing and erasing; says what else a key asks for. */
SearchDo search_key(Search *s, const KeyPress *k);
void search_type(Search *s, const wchar_t *text, int n); /* up to a line break */
/* Looks for the text from the start. */
void search_restart(Search *s, uint32_t output_seq);

SearchState search_state(const Search *s);
bool search_tick(Search *s);
bool search_feed(Search *s);
/* New output is only seen by feeding. Call when output_seq differs from seen. */
void search_output(Search *s, GhosttyTerminal t, uint32_t output_seq);

/* To the next match, older (up) or newer; wraps around. False: nothing matches. */
bool search_step(Search *s, GhosttyTerminal t, uint32_t output_seq, bool older);

/* total and busy as the library has them now. */
void search_progress(Search *s);
/* Whether the current match's number should be counted again, and doing so.
 * Counting copies every match, so with many it is done twice a second. */
bool search_recount_due(const Search *s, uint64_t now_ms);
void search_recount(Search *s, GhosttyTerminal t, uint32_t output_seq, uint64_t now_ms);

bool search_current(const Search *s, GhosttyGridRef *out);
int search_spans(Search *s, GhosttyTerminal t, uint32_t output_seq, Span *out, int cap);
/* The bar's two texts: what was typed and "3/111". */
void search_describe(const Search *s, wchar_t *needle, int needle_cap, wchar_t *count, int count_cap);

#endif
