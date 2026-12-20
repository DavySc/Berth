#include "envblock.h"
#include <string.h>

#define MAX_SET 8

static uint16_t upper(uint16_t c) { return c >= 'a' && c <= 'z' ? (uint16_t)(c - 'a' + 'A') : c; }

/* Length of the name of "NAME=value": up to the first '=' after the first character, so that a
 * leading '=' belongs to the name. Returns 0 if there is no '='. */
static size_t name_len(const uint16_t *s) {
  for (size_t i = s[0] == '=' ? 1 : 0; s[i]; i++)
    if (s[i] == '=') return i;
  return 0;
}

static size_t str_len(const uint16_t *s) {
  size_t n = 0;
  while (s[n]) n++;
  return n;
}

/* Order of two names of the given lengths, ignoring case. */
static int name_cmp(const uint16_t *a, size_t an, const uint16_t *b, size_t bn) {
  size_t n = an < bn ? an : bn;
  for (size_t i = 0; i < n; i++) {
    uint16_t x = upper(a[i]), y = upper(b[i]);
    if (x != y) return x < y ? -1 : 1;
  }
  return an < bn ? -1 : an > bn;
}

size_t env_length(const uint16_t *block) {
  if (!block) return 2;
  size_t n = 0;
  while (block[n]) n += str_len(block + n) + 1;
  return n + 1;
}

typedef struct {
  uint16_t *out;
  size_t cap, n;
  bool ok;
} Out;

static void put(Out *o, const uint16_t *s) {
  size_t len = str_len(s) + 1;
  /* room is kept for the final NUL */
  if (!o->ok || o->n + len + 1 > o->cap) { o->ok = false; return; }
  memcpy(o->out + o->n, s, len * sizeof *s);
  o->n += len;
}

size_t env_merge(const uint16_t *base, const uint16_t *const *set, int nset, uint16_t *out, size_t cap) {
  if (nset < 0 || nset > MAX_SET || (nset && !set) || !out) return 0;
  /* the new entries, in order by name */
  int order[MAX_SET];
  for (int i = 0; i < nset; i++) {
    size_t nl = set[i] ? name_len(set[i]) : 0;
    if (!nl || set[i][0] == '=') return 0;
    int at = i;
    while (at > 0 && name_cmp(set[order[at - 1]], name_len(set[order[at - 1]]), set[i], nl) > 0) {
      order[at] = order[at - 1];
      at--;
    }
    order[at] = i;
  }
  Out o = { out, cap, 0, true };
  int next = 0; /* the next of the new entries not yet written */
  static const uint16_t none[2] = { 0, 0 };
  for (const uint16_t *e = base ? base : none; *e; e += str_len(e) + 1) {
    size_t nl = name_len(e);
    bool replaced = false;
    for (int i = 0; i < nset && nl; i++)
      if (name_cmp(e, nl, set[i], name_len(set[i])) == 0) replaced = true;
    if (replaced) continue;
    /* an entry with no '=' or a leading '=' sorts by its whole text and is kept */
    size_t en = nl ? nl : str_len(e);
    while (next < nset && name_cmp(set[order[next]], name_len(set[order[next]]), e, en) < 0) put(&o, set[order[next++]]);
    put(&o, e);
  }
  while (next < nset) put(&o, set[order[next++]]);
  if (!o.ok || o.n + 1 > cap) return 0;
  if (o.n == 0) { /* an empty block still needs two NULs */
    if (cap < 2) return 0;
    o.out[o.n++] = 0;
  }
  o.out[o.n++] = 0;
  return o.n;
}
