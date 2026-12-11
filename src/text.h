/* text.h - reading what is on the screen: web addresses, words, and the folder a
 * shell says it is in. Pure C, no Windows; unit tested and fuzzed. All of it
 * takes bytes a program chose, so none of it is trusted.
 *
 * Thread: any; no state.  Locks: none.  Owns: nothing. */
#ifndef BERTH_TEXT_H
#define BERTH_TEXT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* The http or https address covering cell `at` of a line (one codepoint per
 * cell, 0 for an empty cell or the second half of a wide character). The line
 * may be several wrapped rows joined together. */
bool text_url_at(const uint32_t *cells, int n, int at, int *start, int *end);

typedef enum { WORD_NEXT, WORD_PREV, WORD_END } WordMove;

/* The column a vi-style w, b or e lands on within one line, or -1 when the
 * motion leaves the line. */
int text_word(const uint32_t *cells, int n, int x, WordMove move);

/* The folder in a shell's report: a bare path (OSC 9;9) or a file:// address
 * (OSC 7). Only a folder on a local drive letter is accepted: opening a network
 * path would sign in to whatever server a program named. `host` is this
 * computer's name. Writes UTF-8 with backslashes. */
bool text_folder(const char *report, size_t len, const char *host, char *out, size_t cap);

/* A file's path as it may be typed into a shell, whichever of cmd and PowerShell
 * runs there: bare when that is safe, else quoted. False if it does not fit, or
 * if no one way of quoting it is safe in both. Dropped files can have any name,
 * and the next thing pressed is Enter. */
bool text_quote_path(const uint16_t *path, uint16_t *out, size_t cap);

/* What follows the first "--" argument of a Windows command line, or NULL. The
 * rest is a command line of its own and keeps its quoting. */
const uint16_t *text_after_dashes(const uint16_t *line);

/* UTF-8 to UTF-16, always terminated, cut before a character that does not fit.
 * A byte that is not part of a valid sequence becomes U+FFFD. cap >= 1.
 * Returns the number of units written, without the terminator. */
int text_utf16(const uint8_t *s, size_t len, uint16_t *out, int cap);

/* One code point as UTF-8 (a surrogate is the caller's to avoid). Returns 1 to 4. */
size_t text_put_utf8(uint32_t cp, uint8_t out[4]);

/* UTF-16 (terminated) to UTF-8, always terminated, cut before a character that does not
 * fit; a lone surrogate becomes U+FFFD. cap >= 1. Returns the bytes written without the
 * terminator. The output never has a NUL inside, and is always valid UTF-8. */
size_t text_utf8(const uint16_t *s, char *out, size_t cap);

#endif
