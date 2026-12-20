/* envblock.h - the environment a pane's program starts with: the host's own, plus who and
 * where the pane is. Pure: it works on a block as CreateProcess takes it (UTF-16 strings
 * "NAME=value", each ended by a NUL, the last followed by one more) and touches nothing.
 *
 * Thread: any; no state.  Locks: none.  Owns: nothing. */
#ifndef BERTH_ENVBLOCK_H
#define BERTH_ENVBLOCK_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* The names berth sets in every pane. A program, or an agent in it, reads them to address its own
 * pane: `berthctl --session %BERTH_SESSION% capture %BERTH_PANE%`. */
#define ENV_PANE "BERTH_PANE"
#define ENV_SESSION "BERTH_SESSION"
#define ENV_HOST "BERTH_HOST" /* 16 hex digits: the host process; with the pane number it names a pane for good */

/* Writes base (NULL for an empty one) with each of set (strings "NAME=value") added, and any
 * entry of base with the same name, compared without regard to case, taken out. A base in order
 * by name, as Windows hands it out, stays in order with the new entries put where they belong;
 * one that is not keeps its order. An entry starting with '=' (a drive's current folder) is kept
 * as it is. Returns the length in units, both terminating NULs included, or 0 if it does not
 * fit in cap or a string of set is not "NAME=value" with a name of at least one character that
 * does not start with '='. Set strings need not be in order. `out` may not overlap the inputs. */
size_t env_merge(const uint16_t *base, const uint16_t *const *set, int nset, uint16_t *out, size_t cap);

/* How long a block is, both NULs included. */
size_t env_length(const uint16_t *block);

#endif
