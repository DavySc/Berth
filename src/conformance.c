#include "conformance.h"
#include "limits.h"
#include "settings.h"
#include "term.h"
#include <stdio.h>
#include <string.h>

/* ------------------------------------------------------------------ reading */
typedef struct {
  char *err;      /* where the first error goes, "line N: ..." */
  size_t err_cap;
  bool bad;
} In;

static void fail(In *in, int line, const char *msg) {
  if (in->bad) return;
  in->bad = true;
  if (in->err_cap) snprintf(in->err, in->err_cap, "line %d: %s", line, msg);
}

static void fail_span(In *in, int line, const char *msg, const char *w, size_t n) {
  if (in->bad) return;
  in->bad = true;
  if (in->err_cap) {
    size_t show = n < 40 ? n : 40;
    snprintf(in->err, in->err_cap, "line %d: %s '%.*s'", line, msg, (int)show, w);
  }
}

static void skip_ws(const char **p, const char *end) {
  while (*p < end && (**p == ' ' || **p == '\t')) (*p)++;
}

/* The next word, if any. A word is anything up to the next space or tab. */
static const char *take_word(const char **p, const char *end, size_t *n) {
  skip_ws(p, end);
  const char *w = *p;
  while (*p < end && **p != ' ' && **p != '\t') (*p)++;
  *n = (size_t)(*p - w);
  return w;
}

static bool word_is(const char *w, size_t n, const char *s) {
  return n == strlen(s) && !memcmp(w, s, n);
}

/* A number, digits only, within [lo hi]. */
static bool num(In *in, int line, const char **p, const char *end, int lo, int hi, int *out) {
  skip_ws(p, end);
  const char *d = *p;
  long v = 0;
  while (*p < end && **p >= '0' && **p <= '9') {
    v = v * 10 + (**p - '0');
    if (v > 1000000000L) v = 1000000001L; /* past every hi, so it fails the range */
    (*p)++;
  }
  if (*p == d) {
    if (in->err_cap && !in->bad)
      snprintf(in->err, in->err_cap, "line %d: a number from %d to %d was expected", line, lo, hi);
    in->bad = true;
    return false;
  }
  if (v < lo || v > hi) {
    if (in->err_cap && !in->bad)
      snprintf(in->err, in->err_cap, "line %d: a number from %d to %d was expected", line, lo, hi);
    in->bad = true;
    return false;
  }
  *out = (int)v;
  return true;
}

static size_t span_decoded(const char *p, size_t n) {
  size_t k = 0;
  for (size_t i = 0; i < n; i++)
    if (p[i] == '\\' && p[i + 1] == 'x' && i + 1 < n) i += 2; /* \xNN: four source chars, one byte */
  /* the loop below counts again, simply */
  k = 0;
  const char *end = p + n;
  while (p < end) {
    if (*p == '\\' && p + 1 < end) {
      p += p[1] == 'x' && p + 3 < end ? 3 : 1; /* validated already; count one byte */
    }
    p++;
    k++;
  }
  return k;
}

static int hexval(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

/* Walks escaped bytes: \e \xNN \r \n \t \\ \" are one byte each, anything
 * above a control byte is one byte, a raw control byte is refused (a table is
 * text, so it must be written \xNN). Returns the decoded length, or (size_t)-1
 * after saying why. */
static size_t escapes_ok(In *in, int line, const char *p, const char *end) {
  size_t decoded = 0;
  while (p < end) {
    if (*p == '\\') {
      p++;
      if (p >= end) {
        fail(in, line, "a span of bytes ends with a lone backslash");
        return (size_t)-1;
      }
      if (*p == 'x') {
        if (end - p < 3 || hexval(p[1]) < 0 || hexval(p[2]) < 0) {
          fail(in, line, "\\x wants two hex digits");
          return (size_t)-1;
        }
        p += 3;
      } else if (*p == '\\' || *p == '"' || *p == 'e' || *p == 'a' || *p == 'b' || *p == 'f' ||
                 *p == 'v' || *p == 'r' || *p == 'n' || *p == 't') {
        p++;
      } else {
        fail(in, line, "in a span of bytes: not an escape (only \\a \\b \\e \\f \\n \\r \\t \\v \\xNN \\ \\ \")");
        return (size_t)-1;
      }
    } else if ((unsigned char)*p < 0x20 || (unsigned char)*p == 0x7f) {
      fail(in, line, "in a span of bytes: a control byte must be written \\xNN");
      return (size_t)-1;
    } else {
      p++;
    }
    if (++decoded > CONF_MAX_TEXT) {
      if (in->err_cap && !in->bad)
        snprintf(in->err, in->err_cap, "line %d: in a span of bytes: more than %d bytes when unescaped",
                 line, CONF_MAX_TEXT);
      in->bad = true;
      return (size_t)-1;
    }
  }
  return decoded;
}

/* A "quoted string" of escaped bytes. The span between the quotes is kept as
 * written; the runner decodes it. */
static bool quoted(In *in, int line, const char **p, const char *end, const char **sp, size_t *sn) {
  skip_ws(p, end);
  if (*p >= end || **p != '"') {
    fail(in, line, "a \"quoted string\" was expected");
    return false;
  }
  (*p)++;
  const char *s = *p, *q = *p;
  while (q < end && *q != '"') {
    if (*q == '\\' && q + 1 < end) q += 2; /* an escaped quote is not the end */
    else q++;
  }
  if (q >= end) {
    fail(in, line, "the string does not end on its line");
    return false;
  }
  *sp = s;
  *sn = (size_t)(q - s);
  *p = q + 1;
  return escapes_ok(in, line, s, q) != (size_t)-1;
}

/* Row text is compared as text, so it must be UTF-8. The parser has checked
 * the escapes; this walks the unescaped codepoints. */
static bool utf8_span_ok(In *in, int line, const char *s, size_t n) {
  size_t i = 0;
  while (i < n) {
    unsigned char c = (unsigned char)s[i];
    size_t k;
    unsigned char lo = 0x80, hi = 0xbf; /* the range the first continuation byte allows */
    if (c < 0x80) k = 1;
    else if ((c & 0xe0) == 0xc0 && c >= 0xc2) { k = 2; }
    else if ((c & 0xf0) == 0xe0) { k = 3; if (c == 0xe0) lo = 0xa0; if (c == 0xed) hi = 0x9f; }
    else if ((c & 0xf8) == 0xf0 && c <= 0xf4) { k = 4; if (c == 0xf0) lo = 0x90; if (c == 0xf4) hi = 0x8f; }
    else {
      fail(in, line, "in a string: not valid UTF-8");
      return false;
    }
    if (n - i < k) {
      fail(in, line, "in a string: not valid UTF-8");
      return false;
    }
    if (k > 1) { /* the first continuation byte may be narrowed, the rest are plain */
      if ((unsigned char)s[i + 1] < lo || (unsigned char)s[i + 1] > hi) {
        fail(in, line, "in a string: not valid UTF-8");
        return false;
      }
      for (size_t j = 2; j < k; j++)
        if (((unsigned char)s[i + j] & 0xc0) != 0x80) {
          fail(in, line, "in a string: not valid UTF-8");
          return false;
        }
    }
    i += k;
  }
  return true;
}

/* What the step means, one per word. Kept for error messages and format. */
static const struct {
  const char *name;
  uint16_t value;
  bool ansi;
} MODE_WORDS[] = {
  { "wrap", 7, false },             { "insert", 4, true },
  { "origin", 6, false },           { "reverse", 5, false },
  { "cursor-keys", 1, false },      { "bracketed-paste", 2004, false },
  { "focus", 1004, false },         { "synchronized", 2026, false },
  { "alt-screen", 1047, false },    { "alt-screen-legacy", 47, false },
};

static GhosttyMode mode_word(const char *w, size_t n) {
  for (size_t i = 0; i < sizeof MODE_WORDS / sizeof MODE_WORDS[0]; i++)
    if (word_is(w, n, MODE_WORDS[i].name)) return ghostty_mode_new(MODE_WORDS[i].value, MODE_WORDS[i].ansi);
  return 0;
}

static const char *mode_name(GhosttyMode m) {
  for (size_t i = 0; i < sizeof MODE_WORDS / sizeof MODE_WORDS[0]; i++)
    if (ghostty_mode_new(MODE_WORDS[i].value, MODE_WORDS[i].ansi) == m) return MODE_WORDS[i].name;
  return "?";
}

static const struct {
  const char *name;
  uint16_t bit;
} FLAG_WORDS[] = {
  { "bold", GHOSTTY_STYLE_FLAG_BOLD },           { "italic", GHOSTTY_STYLE_FLAG_ITALIC },
  { "faint", GHOSTTY_STYLE_FLAG_FAINT },         { "blink", GHOSTTY_STYLE_FLAG_BLINK },
  { "inverse", GHOSTTY_STYLE_FLAG_INVERSE },     { "invisible", GHOSTTY_STYLE_FLAG_INVISIBLE },
  { "strike", GHOSTTY_STYLE_FLAG_STRIKETHROUGH }, { "overline", GHOSTTY_STYLE_FLAG_OVERLINE },
};

static const char *flag_name(uint16_t bit) {
  for (size_t i = 0; i < sizeof FLAG_WORDS / sizeof FLAG_WORDS[0]; i++)
    if (FLAG_WORDS[i].bit == bit) return FLAG_WORDS[i].name;
  return "?";
}

static const char *u_name(int u) {
  switch (u) {
    case GHOSTTY_SGR_UNDERLINE_NONE: return "none";
    case GHOSTTY_SGR_UNDERLINE_SINGLE: return "single";
    case GHOSTTY_SGR_UNDERLINE_DOUBLE: return "double";
    case GHOSTTY_SGR_UNDERLINE_CURLY: return "curly";
    case GHOSTTY_SGR_UNDERLINE_DOTTED: return "dotted";
    case GHOSTTY_SGR_UNDERLINE_DASHED: return "dashed";
    default: return "?";
  }
}

static int u_word(const char *w, size_t n) {
  static const struct { const char *name; int u; } words[] = {
    { "none", GHOSTTY_SGR_UNDERLINE_NONE },     { "single", GHOSTTY_SGR_UNDERLINE_SINGLE },
    { "double", GHOSTTY_SGR_UNDERLINE_DOUBLE }, { "curly", GHOSTTY_SGR_UNDERLINE_CURLY },
    { "dotted", GHOSTTY_SGR_UNDERLINE_DOTTED }, { "dashed", GHOSTTY_SGR_UNDERLINE_DASHED },
  };
  for (size_t i = 0; i < sizeof words / sizeof words[0]; i++)
    if (word_is(w, n, words[i].name)) return words[i].u;
  return -2;
}

static bool color_value(In *in, int line, const char *v, size_t n, uint8_t *kind, uint32_t *out) {
  if (word_is(v, n, "default")) {
    *kind = 0;
    return true;
  }
  if (n == 6) { /* six hex digits is an RGB color, never a palette index */
    uint32_t rgb = 0;
    for (size_t i = 0; i < n; i++) {
      int d = hexval(v[i]);
      if (d < 0) break;
      rgb = rgb << 4 | (uint32_t)d;
      if (i == n - 1) {
        *kind = 2;
        *out = rgb;
        return true;
      }
    }
  }
  if (n <= 3) { /* else a palette index, 0..255 */
    long idx = 0;
    for (size_t i = 0; i < n; i++) {
      if (v[i] < '0' || v[i] > '9') break;
      idx = idx * 10 + (v[i] - '0');
      if (i == n - 1 && idx <= 255) {
        *kind = 1;
        *out = (uint32_t)idx;
        return true;
      }
    }
  }
  fail_span(in, line, "in a cell check: a color is NN, rrggbb or default, not", v, n);
  return false;
}

static bool on_off(In *in, int line, const char **p, const char *end, bool *out) {
  size_t n;
  const char *w = take_word(p, end, &n);
  if (word_is(w, n, "on")) {
    *out = true;
    return true;
  }
  if (word_is(w, n, "off")) {
    *out = false;
    return true;
  }
  fail_span(in, line, "wanted on or off, not", w, n);
  return false;
}

static bool rest_blank(In *in, int line, const char *p, const char *end) {
  skip_ws(&p, end);
  if (p >= end) return true;
  fail_span(in, line, "unexpected", p, (size_t)(end - p));
  return false;
}

/* ------------------------------------------------------------------ steps */
static ConfStep *next_step(In *in, ConfCase *c) {
  if (c->nsteps >= CONF_MAX_STEPS) {
    char why[64];
    snprintf(why, sizeof why, "a case holds at most %d steps", CONF_MAX_STEPS);
    fail(in, c->line, why);
    return NULL;
  }
  ConfStep *s = &c->steps[c->nsteps++];
  *s = (ConfStep){ 0 };
  s->cell.underline = -1;
  return s;
}

static bool cell_spec(In *in, int line, const char **q, const char *end, ConfCell *cell) {
  uint16_t seen = 0; /* one bit per FLAG_WORDS entry */
  bool u_seen = false, fg_seen = false, bg_seen = false;
  for (;;) {
    size_t kl;
    const char *k = take_word(q, end, &kl);
    if (!kl) break;
    const char *eq = memchr(k, '=', kl);
    if (!eq || eq == k || eq == k + kl - 1) {
      fail_span(in, line, "in a cell check: not key=value:", k, kl);
      return false;
    }
    size_t nl = (size_t)(eq - k);
    const char *v = eq + 1;
    size_t vl = kl - nl - 1;

    int fi = -1;
    for (size_t i = 0; i < sizeof FLAG_WORDS / sizeof FLAG_WORDS[0]; i++)
      if (word_is(k, nl, FLAG_WORDS[i].name)) fi = (int)i;
    if (fi >= 0) {
      if (seen & (1u << fi)) {
        fail_span(in, line, "in a cell check: twice:", k, nl);
        return false;
      }
      seen |= (uint16_t)(1u << fi);
      bool on;
      if (word_is(v, vl, "on")) on = true;
      else if (word_is(v, vl, "off")) on = false;
      else {
        fail_span(in, line, "in a cell check: wanted on or off, not", v, vl);
        return false;
      }
      if (on) cell->want |= FLAG_WORDS[fi].bit;
      else cell->off |= FLAG_WORDS[fi].bit;
      continue;
    }
    if (word_is(k, nl, "underline")) {
      if (u_seen) {
        fail_span(in, line, "in a cell check: twice:", k, nl);
        return false;
      }
      u_seen = true;
      int u = u_word(v, vl);
      if (u == -2) {
        fail_span(in, line, "in a cell check: underline wants none single double curly dotted or dashed, not", v, vl);
        return false;
      }
      cell->underline = u;
      continue;
    }
    if (word_is(k, nl, "fg") || word_is(k, nl, "bg")) {
      bool is_fg = k[0] == 'f';
      if ((is_fg && fg_seen) || (!is_fg && bg_seen)) {
        fail_span(in, line, "in a cell check: twice:", k, nl);
        return false;
      }
      uint8_t kind = 0;
      uint32_t value = 0;
      if (!color_value(in, line, v, vl, &kind, &value)) return false;
      if (is_fg) {
        cell->fg_check = true;
        cell->fg_kind = kind;
        cell->fg = value;
        fg_seen = true;
      } else {
        cell->bg_check = true;
        cell->bg_kind = kind;
        cell->bg = value;
        bg_seen = true;
      }
      continue;
    }
    fail_span(in, line, "in a cell check: unknown word", k, nl);
    return false;
  }
  return true;
}

static bool parse_expect(In *in, int line, ConfCase *c, const char *q, const char *end) {
  size_t wl;
  const char *w = take_word(&q, end, &wl);
  if (!wl) {
    fail(in, line, "expect needs what to check");
    return false;
  }
  ConfStep *s = next_step(in, c);
  if (!s) return false;

  if (word_is(w, wl, "cursor")) {
    s->kind = CONF_CURSOR;
    if (!num(in, line, &q, end, 0, 9999, &s->a)) return false;
    if (!num(in, line, &q, end, 0, 9999, &s->b)) return false;
  } else if (word_is(w, wl, "pending")) {
    s->kind = CONF_PENDING;
    size_t tl;
    const char *t = take_word(&q, end, &tl);
    if (word_is(t, tl, "wrap")) s->on = true;
    else if (word_is(t, tl, "nowrap")) s->on = false;
    else {
      fail_span(in, line, "pending wants wrap or nowrap, not", t, tl);
      return false;
    }
  } else if (word_is(w, wl, "visible")) {
    s->kind = CONF_VISIBLE;
    s->on = true;
  } else if (word_is(w, wl, "hidden")) {
    s->kind = CONF_VISIBLE;
    s->on = false;
  } else if (word_is(w, wl, "row")) {
    s->kind = CONF_ROW;
    if (!num(in, line, &q, end, 0, 4999, &s->a)) return false;
    if (!quoted(in, line, &q, end, &s->p, &s->n)) return false;
    if (!s->n) {
      fail(in, line, "row text is never empty");
      return false;
    }
    if (!utf8_span_ok(in, line, s->p, s->n)) return false;
  } else if (word_is(w, wl, "wrapped")) {
    s->kind = CONF_WRAPPED;
    if (!num(in, line, &q, end, 0, 4999, &s->a)) return false;
    if (!on_off(in, line, &q, end, &s->on)) return false;
  } else if (word_is(w, wl, "reply")) {
    s->kind = CONF_REPLY;
    if (!quoted(in, line, &q, end, &s->p, &s->n)) return false;
  } else if (word_is(w, wl, "mode")) {
    s->kind = CONF_MODE;
    size_t ml;
    const char *mw = take_word(&q, end, &ml);
    s->mode = mode_word(mw, ml);
    if (!s->mode) {
      fail_span(in, line, "unknown mode", mw, ml);
      return false;
    }
    if (!on_off(in, line, &q, end, &s->on)) return false;
  } else if (word_is(w, wl, "screen")) {
    s->kind = CONF_SCREEN;
    size_t tl;
    const char *t = take_word(&q, end, &tl);
    if (word_is(t, tl, "primary")) s->on = false;
    else if (word_is(t, tl, "alternate")) s->on = true;
    else {
      fail_span(in, line, "screen wants primary or alternate, not", t, tl);
      return false;
    }
  } else if (word_is(w, wl, "cell")) {
    s->kind = CONF_CELL;
    if (!num(in, line, &q, end, 0, 4999, &s->a)) return false;
    if (!num(in, line, &q, end, 0, 9999, &s->b)) return false;
    if (!cell_spec(in, line, &q, end, &s->cell)) return false;
  } else if (word_is(w, wl, "link")) {
    s->kind = CONF_LINK;
    if (!num(in, line, &q, end, 0, 4999, &s->a)) return false;
    if (!num(in, line, &q, end, 0, 9999, &s->b)) return false;
    if (!quoted(in, line, &q, end, &s->p, &s->n)) return false;
  } else if (word_is(w, wl, "title")) {
    s->kind = CONF_TITLE;
    if (!quoted(in, line, &q, end, &s->p, &s->n)) return false;
  } else if (word_is(w, wl, "pwd")) {
    s->kind = CONF_PWD;
    if (!quoted(in, line, &q, end, &s->p, &s->n)) return false;
  } else if (word_is(w, wl, "scrollback")) {
    s->kind = CONF_SCROLLBACK;
    if (!num(in, line, &q, end, 0, 10000000, &s->a)) return false;
  } else if (word_is(w, wl, "progress")) {
    s->kind = CONF_PROGRESS;
    size_t tl;
    const char *t = take_word(&q, end, &tl);
    if (word_is(t, tl, "none")) s->prog = -1;
    else if (word_is(t, tl, "indeterminate")) s->prog = 101;
    else if (word_is(t, tl, "error")) s->prog = 102;
    else if (word_is(t, tl, "pause")) s->prog = 103;
    else if (tl && tl <= 3) { /* a percentage */
      long v = 0;
      bool ok = true;
      for (size_t i = 0; i < tl; i++) {
        if (t[i] < '0' || t[i] > '9') ok = false;
        v = v * 10 + (t[i] - '0');
      }
      if (!ok || v > 100) {
        fail_span(in, line, "progress wants a percentage, none, indeterminate, error or pause, not", t, tl);
        return false;
      }
      s->prog = (int)v;
    } else {
      fail_span(in, line, "progress wants a percentage, none, indeterminate, error or pause, not", t, tl);
      return false;
    }
  } else if (word_is(w, wl, "prompt")) {
    s->kind = CONF_PROMPT;
    if (!num(in, line, &q, end, 0, 4999, &s->a)) return false;
  } else if (word_is(w, wl, "unknown")) {
    s->kind = CONF_UNKNOWN;
    if (!quoted(in, line, &q, end, &s->p, &s->n)) return false;
    s->b = -1; /* the terminator: not asked; the content decides */
    size_t tl;
    const char *t = take_word(&q, end, &tl);
    bool terminator_seen = false, truncated_seen = false;
    while (tl) {
      if (word_is(t, tl, "st")) {
        if (terminator_seen) {
          fail_span(in, line, "the terminator comes once:", t, tl);
          return false;
        }
        terminator_seen = true;
        s->b = 0;
      } else if (word_is(t, tl, "bel")) {
        if (terminator_seen) {
          fail_span(in, line, "the terminator comes once:", t, tl);
          return false;
        }
        terminator_seen = true;
        s->b = 1;
      } else if (word_is(t, tl, "truncated")) {
        if (truncated_seen) {
          fail_span(in, line, "truncated comes once:", t, tl);
          return false;
        }
        truncated_seen = true;
        s->on = true;
      } else {
        fail_span(in, line, "after the content: wanted st, bel or truncated, not", t, tl);
        return false;
      }
      t = take_word(&q, end, &tl);
    }
  } else {
    fail_span(in, line, "unknown check", w, wl);
    return false;
  }
  return rest_blank(in, line, q, end);
}

static bool parse_step(In *in, int line, ConfCase *c, const char *q, const char *end) {
  size_t wl;
  const char *w = take_word(&q, end, &wl);
  if (word_is(w, wl, "feed")) {
    ConfStep *s = next_step(in, c);
    if (!s) return false;
    s->kind = CONF_FEED;
    skip_ws(&q, end);                 /* the rest of the line is the bytes */
    while (end > q && (end[-1] == ' ' || end[-1] == '\t')) end--;
    if (q >= end) {
      fail(in, line, "a feed needs bytes");
      return false;
    }
    if (escapes_ok(in, line, q, end) == (size_t)-1) return false;
    s->p = q;
    s->n = (size_t)(end - q);
    return true;
  }
  if (word_is(w, wl, "size")) {
    int cols = 0, rows = 0;
    if (!num(in, line, &q, end, TERM_MIN_COLS, TERM_MAX_COLS, &cols)) return false;
    if (!num(in, line, &q, end, 1, TERM_MAX_ROWS, &rows)) return false;
    if (!rest_blank(in, line, q, end)) return false;
    if (c->cols || c->rows) {
      fail(in, line, "size comes once");
      return false;
    }
    for (int i = 0; i < c->nsteps; i++)
      if (c->steps[i].kind == CONF_FEED) {
        fail(in, line, "size comes before the feeds");
        return false;
      }
    c->cols = cols;
    c->rows = rows;
    return true;
  }
  if (word_is(w, wl, "split")) {
    if (!rest_blank(in, line, q, end)) return false;
    if (c->split) {
      fail(in, line, "split comes once");
      return false;
    }
    c->split = true;
    return true;
  }
  if (word_is(w, wl, "known-divergence")) {
    skip_ws(&q, end);
    const char *d = q;
    while (end > q && (end[-1] == ' ' || end[-1] == '\t')) end--; /* trim, on a copy of the pointer */
    if (q >= end) {
      fail(in, line, "known-divergence says why");
      return false;
    }
    if (c->divergence) {
      fail(in, line, "known-divergence comes once");
      return false;
    }
    c->divergence = d;
    c->divergence_len = (size_t)(end - q);
    return true;
  }
  if (word_is(w, wl, "expect")) return parse_expect(in, line, c, q, end);
  fail_span(in, line, "unknown step word", w, wl);
  return false;
}

/* What must hold of a whole case, once its lines are read. */
static void close_case(In *in, const ConfCase *c) {
  if (!c) return;
  if (!c->nsteps) {
    fail(in, c->line, "a case needs at least one step");
    return;
  }
  if (!c->split) return;
  int feeds = 0;
  size_t decoded = 0;
  for (int i = 0; i < c->nsteps; i++)
    if (c->steps[i].kind == CONF_FEED) {
      feeds++;
      decoded = span_decoded(c->steps[i].p, c->steps[i].n);
    }
  if (feeds != 1) {
    char why[80];
    snprintf(why, sizeof why, "a split case has one feed, this has %d", feeds);
    fail(in, c->line, why);
    return;
  }
  if (decoded > CONF_SPLIT_FEED_MAX) {
    char why[80];
    snprintf(why, sizeof why, "a split case's feed is at most %d bytes", CONF_SPLIT_FEED_MAX);
    fail(in, c->line, why);
  }
}

static bool begin_case(In *in, int line, Conformance *out, const char *name, size_t name_len) {
  if (out->ncases) close_case(in, &out->cases[out->ncases - 1]);
  if (in->bad) return false;
  for (int i = 0; i < out->ncases; i++)
    if (out->cases[i].name_len == name_len && !memcmp(out->cases[i].name, name, name_len)) {
      fail_span(in, line, "two cases named", name, name_len);
      return false;
    }
  if (out->ncases >= CONF_MAX_CASES) {
    char why[64];
    snprintf(why, sizeof why, "a table holds at most %d cases", CONF_MAX_CASES);
    fail(in, line, why);
    return false;
  }
  ConfCase *c = &out->cases[out->ncases++];
  memset(c, 0, sizeof *c);
  c->name = name;
  c->name_len = name_len;
  c->line = line;
  return true;
}

bool conformance_parse(const char *text, size_t len, Conformance *out, char *err, size_t err_cap) {
  In in = { err, err_cap, false };
  if (err_cap) err[0] = 0;
  out->ncases = 0;
  int lineno = 0;
  const char *p = text, *end = text + len;
  while (p < end && !in.bad) {
    const char *line_end = memchr(p, '\n', (size_t)(end - p));
    line_end = line_end ? line_end + 1 : end;
    const char *ce = line_end - (line_end[-1] == '\n' ? 1 : 0); /* the line without its \n */
    if (ce > p && ce[-1] == '\r') ce--;                          /* and without a Windows \r */
    lineno++;
    const char *ls = p;
    p = line_end;
    const char *q = ls;
    skip_ws(&q, ce);
    if (q >= ce || *q == '#') continue;
    if (q > ls) { /* indented: a step of the case at hand */
      if (!out->ncases) {
        fail(&in, lineno, "a step before any case");
        break;
      }
      if (!parse_step(&in, lineno, &out->cases[out->ncases - 1], q, ce)) break;
    } else { /* the left edge: a new case, or a mistake */
      size_t wl;
      const char *w = take_word(&q, ce, &wl);
      if (!word_is(w, wl, "case")) {
        fail(&in, lineno, "a step is indented; a case starts with 'case NAME'");
        break;
      }
      skip_ws(&q, ce);
      const char *name = q;
      while (ce > q && (ce[-1] == ' ' || ce[-1] == '\t')) ce--;
      if (q >= ce) {
        fail(&in, lineno, "a case needs a name");
        break;
      }
      size_t nl = (size_t)(ce - q);
      if (nl > CONF_NAME_MAX) {
        char why[64];
        snprintf(why, sizeof why, "a case name is at most %d bytes", CONF_NAME_MAX);
        fail(&in, lineno, why);
        break;
      }
      if (!begin_case(&in, lineno, out, name, nl)) break;
    }
  }
  if (!in.bad && out->ncases) close_case(&in, &out->cases[out->ncases - 1]);
  if (!in.bad && !out->ncases) fail(&in, lineno > 0 ? lineno : 1, "no cases in the table");
  return !in.bad;
}

/* ------------------------------------------------------------------ writing */
typedef struct {
  char *out;
  size_t cap, n;
  bool full;
} Out;

static void o_put(Out *o, const char *s, size_t n) {
  if (o->full) return;
  if (n > o->cap - o->n - 1) {
    o->full = true;
    return;
  }
  memcpy(o->out + o->n, s, n);
  o->n += n;
}

static void o_str(Out *o, const char *s) { o_put(o, s, strlen(s)); }

static void o_int(Out *o, int v) {
  char b[16];
  snprintf(b, sizeof b, "%d", v);
  o_str(o, b);
}

static void o_quoted(Out *o, const char *p, size_t n) {
  o_put(o, "\"", 1);
  o_put(o, p, n);
  o_put(o, "\"", 1);
}

static void o_color(Out *o, uint8_t kind, uint32_t v) {
  if (kind == 0) o_str(o, "default");
  else if (kind == 1) o_int(o, (int)v);
  else {
    char b[8];
    snprintf(b, sizeof b, "%06x", v);
    o_str(o, b);
  }
}

static void f_cell(Out *o, const ConfCell *cell) {
  for (size_t i = 0; i < sizeof FLAG_WORDS / sizeof FLAG_WORDS[0]; i++)
    if (cell->want & FLAG_WORDS[i].bit) {
      o_str(o, " ");
      o_str(o, FLAG_WORDS[i].name);
      o_str(o, "=on");
    } else if (cell->off & FLAG_WORDS[i].bit) {
      o_str(o, " ");
      o_str(o, FLAG_WORDS[i].name);
      o_str(o, "=off");
    }
  if (cell->underline >= 0) {
    o_str(o, " underline=");
    o_str(o, u_name(cell->underline));
  }
  if (cell->fg_check) {
    o_str(o, " fg=");
    o_color(o, cell->fg_kind, cell->fg);
  }
  if (cell->bg_check) {
    o_str(o, " bg=");
    o_color(o, cell->bg_kind, cell->bg);
  }
}

static void f_step(Out *o, const ConfStep *s) {
  o_str(o, "  ");
  switch (s->kind) {
    case CONF_FEED:
      o_str(o, "feed ");
      o_put(o, s->p, s->n);
      o_put(o, "\n", 1);
      break;
    case CONF_CURSOR:
      o_str(o, "expect cursor ");
      o_int(o, s->a);
      o_put(o, " ", 1);
      o_int(o, s->b);
      o_put(o, "\n", 1);
      break;
    case CONF_PENDING:
      o_str(o, s->on ? "expect pending wrap\n" : "expect pending nowrap\n");
      break;
    case CONF_VISIBLE:
      o_str(o, s->on ? "expect visible\n" : "expect hidden\n");
      break;
    case CONF_ROW:
      o_str(o, "expect row ");
      o_int(o, s->a);
      o_str(o, " ");
      o_quoted(o, s->p, s->n);
      o_put(o, "\n", 1);
      break;
    case CONF_WRAPPED:
      o_str(o, "expect wrapped ");
      o_int(o, s->a);
      o_str(o, s->on ? " on\n" : " off\n");
      break;
    case CONF_REPLY:
      o_str(o, "expect reply ");
      o_quoted(o, s->p, s->n);
      o_put(o, "\n", 1);
      break;
    case CONF_MODE:
      o_str(o, "expect mode ");
      o_str(o, mode_name(s->mode));
      o_str(o, s->on ? " on\n" : " off\n");
      break;
    case CONF_SCREEN:
      o_str(o, s->on ? "expect screen alternate\n" : "expect screen primary\n");
      break;
    case CONF_CELL:
      o_str(o, "expect cell ");
      o_int(o, s->a);
      o_put(o, " ", 1);
      o_int(o, s->b);
      f_cell(o, &s->cell);
      o_put(o, "\n", 1);
      break;
    case CONF_LINK:
      o_str(o, "expect link ");
      o_int(o, s->a);
      o_put(o, " ", 1);
      o_int(o, s->b);
      o_str(o, " ");
      o_quoted(o, s->p, s->n);
      o_put(o, "\n", 1);
      break;
    case CONF_TITLE:
      o_str(o, "expect title ");
      o_quoted(o, s->p, s->n);
      o_put(o, "\n", 1);
      break;
    case CONF_PWD:
      o_str(o, "expect pwd ");
      o_quoted(o, s->p, s->n);
      o_put(o, "\n", 1);
      break;
    case CONF_SCROLLBACK:
      o_str(o, "expect scrollback ");
      o_int(o, s->a);
      o_put(o, "\n", 1);
      break;
    case CONF_PROGRESS:
      o_str(o, "expect progress ");
      if (s->prog < 0) o_str(o, "none");
      else if (s->prog == 101) o_str(o, "indeterminate");
      else if (s->prog == 102) o_str(o, "error");
      else if (s->prog == 103) o_str(o, "pause");
      else o_int(o, s->prog);
      o_put(o, "\n", 1);
      break;
    case CONF_PROMPT:
      o_str(o, "expect prompt ");
      o_int(o, s->a);
      o_put(o, "\n", 1);
      break;
    case CONF_UNKNOWN:
      o_str(o, "expect unknown ");
      o_quoted(o, s->p, s->n);
      if (s->b == 0) o_str(o, " st");
      else if (s->b == 1) o_str(o, " bel");
      if (s->on) o_str(o, " truncated");
      o_put(o, "\n", 1);
      break;
  }
}

size_t conformance_format(const Conformance *t, char *out, size_t cap) {
  if (!cap) return 0;
  Out o = { out, cap, 0, false };
  for (int i = 0; i < t->ncases && !o.full; i++) {
    const ConfCase *c = &t->cases[i];
    o_str(&o, "case ");
    o_put(&o, c->name, c->name_len);
    o_put(&o, "\n", 1);
    if (c->cols) {
      o_str(&o, "  size ");
      o_int(&o, c->cols);
      o_put(&o, " ", 1);
      o_int(&o, c->rows);
      o_put(&o, "\n", 1);
    }
    if (c->split) o_str(&o, "  split\n");
    if (c->divergence) {
      o_str(&o, "  known-divergence ");
      o_put(&o, c->divergence, c->divergence_len);
      o_put(&o, "\n", 1);
    }
    for (int j = 0; j < c->nsteps && !o.full; j++) f_step(&o, &c->steps[j]);
  }
  if (o.full) return 0;
  out[o.n] = 0;
  return o.n;
}

/* ------------------------------------------------------------------ running
 * One case at a time: everything the runner needs lives in S. */
static struct {
  uint8_t span[CONF_MAX_TEXT]; /* the step's quoted string, decoded */
  size_t span_len;
  uint8_t reply[8192];         /* what the terminal answered since the feed began */
  size_t reply_len;            /* ...every byte it answered, counted */
  size_t reply_at;             /* ...and this many of them are stored */
  uint8_t uri[CONF_MAX_TEXT];
  uint32_t cells[TERM_MAX_COLS];
  int prog;                    /* the last progress report; -999 none, -1 removed, 0..100, 101..103 */
  uint8_t unknown[CONF_MAX_TEXT]; /* the last unknown sequence, the number included */
  size_t unknown_len;
  bool unknown_seen, unknown_truncated, unknown_bel;
  GhosttyTerminal t;
  ConfResult *r;
} S;

static void decode(const char *p, size_t n) {
  size_t k = 0;
  const char *end = p + n;
  while (p < end) {
    if (*p == '\\' && p + 1 < end) {
      p++;
      if (*p == 'x' && end - p >= 3) {
        S.span[k++] = (uint8_t)(hexval(p[1]) * 16 + hexval(p[2]));
        p += 3;
      } else if (*p == 'e') { S.span[k++] = 0x1b; p++; }
      else if (*p == 'a') { S.span[k++] = 0x07; p++; }
      else if (*p == 'b') { S.span[k++] = 0x08; p++; }
      else if (*p == 'f') { S.span[k++] = 0x0c; p++; }
      else if (*p == 'v') { S.span[k++] = 0x0b; p++; }
      else if (*p == 'r') { S.span[k++] = '\r'; p++; }
      else if (*p == 'n') { S.span[k++] = '\n'; p++; }
      else if (*p == 't') { S.span[k++] = '\t'; p++; }
      else S.span[k++] = (uint8_t)*p++; /* \\ and \" */
      continue;
    }
    S.span[k++] = (uint8_t)*p++;
  }
  S.span_len = k;
}

static void on_write_pty(GhosttyTerminal t, void *ud, const uint8_t *data, size_t len) {
  (void)t;
  (void)ud;
  S.reply_len += len;
  size_t room = sizeof S.reply - (S.reply_at > sizeof S.reply ? sizeof S.reply : S.reply_at);
  if (len > room) len = room;
  memcpy(S.reply + S.reply_at, data, len);
  S.reply_at += len;
}

/* What a program said that this terminal does not implement: kept whole, the
 * number included, so a table can check the library hands everything through. */
static void on_unknown(GhosttyTerminal t, void *ud, const GhosttyTerminalUnknownSequence *seq) {
  (void)t;
  (void)ud;
  if (seq->tag != GHOSTTY_TERMINAL_UNKNOWN_SEQUENCE_OSC) return;
  const GhosttyTerminalUnknownOscSequence *osc = &seq->value.osc;
  S.unknown_seen = true;
  S.unknown_truncated = osc->truncated;
  S.unknown_bel = osc->terminator == GHOSTTY_OSC_TERMINATOR_BEL;
  size_t len = osc->content.len;
  if (len > sizeof S.unknown) len = sizeof S.unknown;
  if (osc->content.ptr && len) memcpy(S.unknown, osc->content.ptr, len);
  S.unknown_len = len;
}

/* What berth itself would answer, so the tables state this terminal's rules. */
static GhosttyString on_xtversion(GhosttyTerminal t, void *ud) {
  (void)t;
  (void)ud;
  return (GhosttyString){ (const uint8_t *)"berth 0.1", 9 };
}

static void on_progress(GhosttyTerminal t, void *ud, const GhosttyTerminalProgressReport *r) {
  (void)t;
  (void)ud;
  S.prog = r->state == GHOSTTY_TERMINAL_PROGRESS_STATE_REMOVE ? -1
         : r->state == GHOSTTY_TERMINAL_PROGRESS_STATE_INDETERMINATE ? 101
         : r->state == GHOSTTY_TERMINAL_PROGRESS_STATE_ERROR ? 102
         : r->state == GHOSTTY_TERMINAL_PROGRESS_STATE_PAUSE ? 103
         : r->progress >= 0 && r->progress <= 100 ? r->progress : 101;
}

/* A terminal set up the way a pane's is: the defaults, the scrollback of the
 * default setting, and the callbacks a pane answers with. */
static GhosttyTerminal make(const ConfCase *c) {
  GhosttyTerminal t = NULL;
  Settings set;
  settings_defaults(&set);
  if (ghostty_terminal_new(NULL, &t, (uint16_t)(c->cols ? c->cols : 80),
                           (uint16_t)(c->rows ? c->rows : 24)) != GHOSTTY_SUCCESS)
    return NULL;
  term_apply_scrollback(t, &set);
  term_apply_settings(t, &set, true);
  ghostty_terminal_set(t, GHOSTTY_TERMINAL_OPT_USERDATA, &S);
  ghostty_terminal_set(t, GHOSTTY_TERMINAL_OPT_WRITE_PTY, (const void *)on_write_pty);
  ghostty_terminal_set(t, GHOSTTY_TERMINAL_OPT_XTVERSION, (const void *)on_xtversion);
  ghostty_terminal_set(t, GHOSTTY_TERMINAL_OPT_PROGRESS_REPORT, (const void *)on_progress);
  ghostty_terminal_set(t, GHOSTTY_TERMINAL_OPT_UNKNOWN_SEQUENCE, (const void *)on_unknown);
  size_t unknown_max = 4096; /* past the protocol's 2048, so long reports fit */
  ghostty_terminal_set(t, GHOSTTY_TERMINAL_OPT_UNKNOWN_MAX_BYTES, &unknown_max);
  return t;
}

/* Rows the viewport sits above: the scrollback of the screen that is showing,
 * none on the alternate screen. */
static size_t rows_behind(void) {
  GhosttyTerminalScreen screen = GHOSTTY_TERMINAL_SCREEN_PRIMARY;
  size_t behind = 0;
  if (ghostty_terminal_get(S.t, GHOSTTY_TERMINAL_DATA_ACTIVE_SCREEN, &screen) != GHOSTTY_SUCCESS)
    return 0;
  if (screen == GHOSTTY_TERMINAL_SCREEN_ALTERNATE) return 0;
  if (ghostty_terminal_get(S.t, GHOSTTY_TERMINAL_DATA_SCROLLBACK_ROWS, &behind) != GHOSTTY_SUCCESS)
    behind = 0;
  return behind;
}

static bool at_cell(int row, int col, GhosttyGridRef *ref) {
  GhosttyPoint pt = { .tag = GHOSTTY_POINT_TAG_VIEWPORT };
  pt.value.coordinate.x = (uint16_t)col;
  pt.value.coordinate.y = (uint32_t)row;
  return ghostty_terminal_grid_ref(S.t, pt, ref) == GHOSTTY_SUCCESS;
}

static size_t utf8_next(const uint8_t *p, size_t left, uint32_t *cp) {
  if (!left) return 0;
  uint8_t c = p[0];
  size_t k = c < 0x80 ? 1 : (c & 0xe0) == 0xc0 ? 2 : (c & 0xf0) == 0xe0 ? 3 : (c & 0xf8) == 0xf0 ? 4 : 0;
  if (!k || left < k) return 0;
  *cp = c < 0x80 ? c : (uint32_t)(c & (k == 2 ? 0x1f : k == 3 ? 0x0f : 0x07));
  for (size_t i = 1; i < k; i++)
    *cp = *cp << 6 | (p[i] & 0x3f);
  return k;
}

static bool ex_cursor(const ConfStep *s) {
  uint16_t x = 0, y = 0;
  if (ghostty_terminal_get(S.t, GHOSTTY_TERMINAL_DATA_CURSOR_X, &x) != GHOSTTY_SUCCESS ||
      ghostty_terminal_get(S.t, GHOSTTY_TERMINAL_DATA_CURSOR_Y, &y) != GHOSTTY_SUCCESS) {
    snprintf(S.r->detail, sizeof S.r->detail, "cursor: the terminal would not say");
    return false;
  }
  if (x != s->a || y != s->b) {
    snprintf(S.r->detail, sizeof S.r->detail, "cursor: want %d %d, got %u %u", s->a, s->b, x, y);
    return false;
  }
  return true;
}

static bool ex_pending(const ConfStep *s) {
  bool wrap = false;
  if (ghostty_terminal_get(S.t, GHOSTTY_TERMINAL_DATA_CURSOR_PENDING_WRAP, &wrap) != GHOSTTY_SUCCESS) {
    snprintf(S.r->detail, sizeof S.r->detail, "pending wrap: the terminal would not say");
    return false;
  }
  if (wrap != s->on) {
    snprintf(S.r->detail, sizeof S.r->detail, "pending wrap: want %s, got %s",
             s->on ? "wrap" : "nowrap", wrap ? "wrap" : "nowrap");
    return false;
  }
  return true;
}

static bool ex_visible(const ConfStep *s) {
  bool v = true;
  if (ghostty_terminal_get(S.t, GHOSTTY_TERMINAL_DATA_CURSOR_VISIBLE, &v) != GHOSTTY_SUCCESS) {
    snprintf(S.r->detail, sizeof S.r->detail, "the cursor's visibility: the terminal would not say");
    return false;
  }
  if (v != s->on) {
    snprintf(S.r->detail, sizeof S.r->detail, "the cursor: want %s, got %s",
             s->on ? "visible" : "hidden", v ? "visible" : "hidden");
    return false;
  }
  return true;
}

static bool ex_row(const ConfStep *s) {
  int n = term_row(S.t, (uint32_t)(rows_behind() + (size_t)s->a), S.cells, TERM_MAX_COLS, NULL, NULL);
  decode(s->p, s->n);
  size_t at = 0;
  int x = 0;
  while (at < S.span_len) {
    uint32_t cp = 0;
    size_t k = utf8_next(S.span + at, S.span_len - at, &cp);
    if (!k) {
      snprintf(S.r->detail, sizeof S.r->detail, "row %d: the expected text is not valid UTF-8", s->a);
      return false;
    }
    at += k;
    while (x < n && S.cells[x] == TERM_TAIL) x++; /* the second half of a wide character */
    if (x >= n) {
      snprintf(S.r->detail, sizeof S.r->detail, "row %d: the text runs past the end of the row", s->a);
      return false;
    }
    uint32_t have = S.cells[x];
    if (have == 0) have = ' '; /* a cleared cell matches a space */
    if (have != cp) {
      snprintf(S.r->detail, sizeof S.r->detail, "row %d, cell %d: want U+%04X, got U+%04X", s->a, x, cp, have);
      return false;
    }
    x++;
  }
  return true;
}

static bool row_flag(const ConfStep *s, GhosttyRowData what, bool *got) {
  GhosttyGridRef ref;
  if (!at_cell(s->a, 0, &ref)) {
    snprintf(S.r->detail, sizeof S.r->detail, "row %d: not on this screen", s->a);
    return false;
  }
  GhosttyRow row = 0;
  if (ghostty_grid_ref_row(&ref, &row) != GHOSTTY_SUCCESS ||
      ghostty_row_get(row, what, got) != GHOSTTY_SUCCESS) {
    snprintf(S.r->detail, sizeof S.r->detail, "row %d: the terminal would not say", s->a);
    return false;
  }
  return true;
}

static bool ex_wrapped(const ConfStep *s) {
  bool wraps = false;
  if (!row_flag(s, GHOSTTY_ROW_DATA_WRAP, &wraps)) return false;
  if (wraps != s->on) {
    snprintf(S.r->detail, sizeof S.r->detail, "row %d: want a wrap %s, got it %s", s->a,
             s->on ? "on" : "off", wraps ? "on" : "off");
    return false;
  }
  return true;
}

static bool ex_prompt(const ConfStep *s) {
  GhosttyGridRef ref;
  if (!at_cell(s->a, 0, &ref)) {
    snprintf(S.r->detail, sizeof S.r->detail, "row %d: not on this screen", s->a);
    return false;
  }
  GhosttyRow row = 0;
  GhosttyRowSemanticPrompt kind = 0;
  if (ghostty_grid_ref_row(&ref, &row) != GHOSTTY_SUCCESS ||
      ghostty_row_get(row, GHOSTTY_ROW_DATA_SEMANTIC_PROMPT, &kind) != GHOSTTY_SUCCESS) {
    snprintf(S.r->detail, sizeof S.r->detail, "row %d: the terminal would not say", s->a);
    return false;
  }
  if (kind != GHOSTTY_ROW_SEMANTIC_PROMPT) {
    snprintf(S.r->detail, sizeof S.r->detail, "row %d: not marked as a prompt", s->a);
    return false;
  }
  return true;
}

static bool ex_reply(const ConfStep *s) {
  decode(s->p, s->n);
  if (S.reply_len != S.span_len) {
    snprintf(S.r->detail, sizeof S.r->detail, "reply: want %llu bytes, got %llu",
             (unsigned long long)S.span_len, (unsigned long long)S.reply_len);
    return false;
  }
  for (size_t i = 0; i < S.span_len; i++)
    if (S.reply[i] != S.span[i]) {
      snprintf(S.r->detail, sizeof S.r->detail, "reply: byte %llu: want %02x, got %02x",
               (unsigned long long)i, S.span[i], S.reply[i]);
      return false;
    }
  return true;
}

static bool ex_mode(const ConfStep *s) {
  GhosttyTerminalModeConfig cfg = { s->mode, false };
  if (ghostty_terminal_get(S.t, GHOSTTY_TERMINAL_DATA_MODE, &cfg) != GHOSTTY_SUCCESS) {
    snprintf(S.r->detail, sizeof S.r->detail, "mode %s: this library does not know it", mode_name(s->mode));
    return false;
  }
  if (cfg.value != s->on) {
    snprintf(S.r->detail, sizeof S.r->detail, "mode %s: want %s, got %s", mode_name(s->mode),
             s->on ? "on" : "off", cfg.value ? "on" : "off");
    return false;
  }
  return true;
}

static bool ex_screen(const ConfStep *s) {
  GhosttyTerminalScreen screen = GHOSTTY_TERMINAL_SCREEN_PRIMARY;
  if (ghostty_terminal_get(S.t, GHOSTTY_TERMINAL_DATA_ACTIVE_SCREEN, &screen) != GHOSTTY_SUCCESS) {
    snprintf(S.r->detail, sizeof S.r->detail, "the screen: the terminal would not say");
    return false;
  }
  bool alt = screen == GHOSTTY_TERMINAL_SCREEN_ALTERNATE;
  if (alt != s->on) {
    snprintf(S.r->detail, sizeof S.r->detail, "the screen: want %s, got %s",
             s->on ? "alternate" : "primary", alt ? "alternate" : "primary");
    return false;
  }
  return true;
}

static const char *color_words(const GhosttyStyleColor *c, char *out, size_t cap) {
  if (c->tag == GHOSTTY_STYLE_COLOR_PALETTE)
    snprintf(out, cap, "palette %u", c->value.palette);
  else if (c->tag == GHOSTTY_STYLE_COLOR_RGB)
    snprintf(out, cap, "rgb %02x%02x%02x", c->value.rgb.r, c->value.rgb.g, c->value.rgb.b);
  else
    snprintf(out, cap, "default");
  return out;
}

static bool color_ok(const GhosttyStyleColor *c, uint8_t kind, uint32_t v) {
  if (kind == 0) return c->tag == GHOSTTY_STYLE_COLOR_NONE;
  if (kind == 1)
    return c->tag == GHOSTTY_STYLE_COLOR_PALETTE && c->value.palette == (GhosttyColorPaletteIndex)v;
  return c->tag == GHOSTTY_STYLE_COLOR_RGB && c->value.rgb.r == (uint8_t)(v >> 16) &&
         c->value.rgb.g == (uint8_t)(v >> 8) && c->value.rgb.b == (uint8_t)v;
}

static const char *want_words(uint8_t kind, uint32_t v, char *out, size_t cap) {
  if (kind == 0) snprintf(out, cap, "default");
  else if (kind == 1) snprintf(out, cap, "palette %u", v);
  else snprintf(out, cap, "rgb %06x", v);
  return out;
}

static bool ex_cell(const ConfStep *s) {
  GhosttyGridRef ref;
  if (!at_cell(s->a, s->b, &ref)) {
    snprintf(S.r->detail, sizeof S.r->detail, "cell %d %d: not on this screen", s->a, s->b);
    return false;
  }
  GhosttyStyle st;
  if (ghostty_grid_ref_style(&ref, &st) != GHOSTTY_SUCCESS) {
    snprintf(S.r->detail, sizeof S.r->detail, "cell %d %d: the terminal would not say", s->a, s->b);
    return false;
  }
  const ConfCell *want = &s->cell;
  char got[64], w[64];
  for (uint16_t bits = want->want; bits;) {
    uint16_t bit = bits & (uint16_t)-(uint16_t)bits; /* the lowest one asked for */
    bits = (uint16_t)(bits & ~bit);
    if (!(st.flags & bit)) {
      snprintf(S.r->detail, sizeof S.r->detail, "cell %d %d: %s is off, wanted on", s->a, s->b,
               flag_name(bit));
      return false;
    }
  }
  for (uint16_t bits = want->off; bits;) {
    uint16_t bit = bits & (uint16_t)-(uint16_t)bits;
    bits = (uint16_t)(bits & ~bit);
    if (st.flags & bit) {
      snprintf(S.r->detail, sizeof S.r->detail, "cell %d %d: %s is on, wanted off", s->a, s->b,
               flag_name(bit));
      return false;
    }
  }
  if (want->underline >= 0 && GHOSTTY_STYLE_UNDERLINE(st) != want->underline) {
    snprintf(S.r->detail, sizeof S.r->detail, "cell %d %d: underline is %s, wanted %s", s->a, s->b,
             u_name(GHOSTTY_STYLE_UNDERLINE(st)), u_name(want->underline));
    return false;
  }
  if (want->fg_check && !color_ok(&st.fg_color, want->fg_kind, want->fg)) {
    snprintf(S.r->detail, sizeof S.r->detail, "cell %d %d: fg is %s, wanted %s", s->a, s->b,
             color_words(&st.fg_color, got, sizeof got),
             want_words(want->fg_kind, want->fg, w, sizeof w));
    return false;
  }
  if (want->bg_check && !color_ok(&st.bg_color, want->bg_kind, want->bg)) {
    snprintf(S.r->detail, sizeof S.r->detail, "cell %d %d: bg is %s, wanted %s", s->a, s->b,
             color_words(&st.bg_color, got, sizeof got),
             want_words(want->bg_kind, want->bg, w, sizeof w));
    return false;
  }
  return true;
}

static bool ex_link(const ConfStep *s) {
  GhosttyGridRef ref;
  if (!at_cell(s->a, s->b, &ref)) {
    snprintf(S.r->detail, sizeof S.r->detail, "cell %d %d: not on this screen", s->a, s->b);
    return false;
  }
  size_t len = 0;
  GhosttyResult r = ghostty_grid_ref_hyperlink_uri(&ref, NULL, 0, &len);
  if (r == GHOSTTY_SUCCESS) len = 0; /* no link there */
  else if (r != GHOSTTY_OUT_OF_SPACE) {
    snprintf(S.r->detail, sizeof S.r->detail, "cell %d %d: the terminal would not say", s->a, s->b);
    return false;
  }
  decode(s->p, s->n);
  if (len != S.span_len) {
    snprintf(S.r->detail, sizeof S.r->detail, "cell %d %d: link: want %llu bytes, got %llu", s->a,
             s->b, (unsigned long long)S.span_len, (unsigned long long)len);
    return false;
  }
  if (len > sizeof S.uri) {
    snprintf(S.r->detail, sizeof S.r->detail, "cell %d %d: the link is longer than the table allows",
             s->a, s->b);
    return false;
  }
  if (len) {
    ghostty_grid_ref_hyperlink_uri(&ref, S.uri, len, &len);
    if (memcmp(S.uri, S.span, len)) {
      size_t at = 0;
      while (at < len && S.uri[at] == S.span[at]) at++;
      snprintf(S.r->detail, sizeof S.r->detail, "cell %d %d: link: byte %llu: want %02x, got %02x",
               s->a, s->b, (unsigned long long)at, S.span[at], S.uri[at]);
      return false;
    }
  }
  return true;
}

static bool ex_string(GhosttyTerminalData what, const ConfStep *s, const char *what_name) {
  GhosttyString str = { 0 };
  if (ghostty_terminal_get(S.t, what, &str) != GHOSTTY_SUCCESS) {
    snprintf(S.r->detail, sizeof S.r->detail, "%s: the terminal would not say", what_name);
    return false;
  }
  decode(s->p, s->n);
  if (str.len != S.span_len) {
    snprintf(S.r->detail, sizeof S.r->detail, "%s: want %llu bytes, got %llu", what_name,
             (unsigned long long)S.span_len, (unsigned long long)str.len);
    return false;
  }
  if (S.span_len && (!str.ptr || memcmp(str.ptr, S.span, S.span_len))) {
    size_t at = 0;
    if (str.ptr)
      while (at < str.len && str.ptr[at] == S.span[at]) at++;
    else
      at = 0; /* a NULL with a length can only differ at the first byte */
    snprintf(S.r->detail, sizeof S.r->detail, "%s: byte %llu: want %02x, got %02x", what_name,
             (unsigned long long)at, S.span[at], str.ptr ? str.ptr[at] : 0);
    return false;
  }
  return true;
}

static bool ex_scrollback(const ConfStep *s) {
  size_t behind = 0;
  if (ghostty_terminal_get(S.t, GHOSTTY_TERMINAL_DATA_SCROLLBACK_ROWS, &behind) != GHOSTTY_SUCCESS) {
    snprintf(S.r->detail, sizeof S.r->detail, "scrollback: the terminal would not say");
    return false;
  }
  if (behind != (size_t)s->a) {
    snprintf(S.r->detail, sizeof S.r->detail, "scrollback: want %d rows, got %llu", s->a,
             (unsigned long long)behind);
    return false;
  }
  return true;
}

static const char *prog_name(int p) {
  if (p == -999 || p == -1) return "none";
  if (p == 101) return "indeterminate";
  if (p == 102) return "error";
  if (p == 103) return "pause";
  static char b[16];
  snprintf(b, sizeof b, "%d", p);
  return b;
}

/* What the terminal handed to the unknown-sequence callback since the feed.
 * Empty expected content means nothing was handed through at all. */
static bool ex_unknown(const ConfStep *s) {
  decode(s->p, s->n);
  if (!S.unknown_seen && S.span_len) {
    snprintf(S.r->detail, sizeof S.r->detail, "unknown sequence: nothing was reported");
    return false;
  }
  if (!s->n && S.unknown_seen) {
    snprintf(S.r->detail, sizeof S.r->detail, "unknown sequence: something was reported");
    return false;
  }
  if (s->n) {
    if (S.unknown_len != S.span_len) {
      snprintf(S.r->detail, sizeof S.r->detail, "unknown sequence: want %llu bytes, got %llu",
               (unsigned long long)S.span_len, (unsigned long long)S.unknown_len);
      return false;
    }
    for (size_t i = 0; i < S.span_len; i++)
      if (S.unknown[i] != S.span[i]) {
        snprintf(S.r->detail, sizeof S.r->detail, "unknown sequence: byte %llu: want %02x, got %02x",
                 (unsigned long long)i, S.span[i], S.unknown[i]);
        return false;
      }
  }
  if (s->b >= 0 && s->b != (S.unknown_bel ? 1 : 0)) {
    snprintf(S.r->detail, sizeof S.r->detail, "unknown sequence: ended with %s, wanted %s",
             S.unknown_bel ? "bel" : "st", s->b ? "bel" : "st");
    return false;
  }
  if (s->on && !S.unknown_truncated) {
    snprintf(S.r->detail, sizeof S.r->detail, "unknown sequence: not truncated");
    return false;
  }
  return true;
}

static bool ex_progress(const ConfStep *s) {
  int want = s->prog;
  if (want == -1) { /* none: nothing was ever set, or it was removed */
    if (S.prog != -999 && S.prog != -1) {
      snprintf(S.r->detail, sizeof S.r->detail, "progress: want none, got %s", prog_name(S.prog));
      return false;
    }
    return true;
  }
  if (S.prog != want) {
    snprintf(S.r->detail, sizeof S.r->detail, "progress: want %s, got %s", prog_name(want),
             prog_name(S.prog));
    return false;
  }
  return true;
}

/* Runs every step of the case in order. cut < 0: as written. cut >= 0: the one
 * feed arrives as two writes, cut at that byte. Returns 0 all held, 1 an
 * expectation did not (detail says which), 2 the case cannot run. */
static int play(const ConfCase *c, int cut) {
  GhosttyTerminal t = make(c);
  S.t = t;
  if (!t) {
    snprintf(S.r->detail, sizeof S.r->detail, "the terminal would not start");
    return 2;
  }
  S.prog = -999;
  for (int i = 0; i < c->nsteps; i++) {
    const ConfStep *s = &c->steps[i];
    if (s->kind == CONF_FEED) {
      decode(s->p, s->n);
      S.reply_len = 0;
      S.reply_at = 0;
      S.unknown_seen = false;
      S.unknown_len = 0;
      if (cut < 0) ghostty_terminal_vt_write(t, S.span, S.span_len);
      else {
        ghostty_terminal_vt_write(t, S.span, (size_t)cut);
        ghostty_terminal_vt_write(t, S.span + cut, S.span_len - (size_t)cut);
      }
      continue;
    }
    bool ok = false;
    switch (s->kind) {
      case CONF_CURSOR: ok = ex_cursor(s); break;
      case CONF_PENDING: ok = ex_pending(s); break;
      case CONF_VISIBLE: ok = ex_visible(s); break;
      case CONF_ROW: ok = ex_row(s); break;
      case CONF_WRAPPED: ok = ex_wrapped(s); break;
      case CONF_REPLY: ok = ex_reply(s); break;
      case CONF_MODE: ok = ex_mode(s); break;
      case CONF_SCREEN: ok = ex_screen(s); break;
      case CONF_CELL: ok = ex_cell(s); break;
      case CONF_LINK: ok = ex_link(s); break;
      case CONF_TITLE: ok = ex_string(GHOSTTY_TERMINAL_DATA_TITLE, s, "title"); break;
      case CONF_PWD: ok = ex_string(GHOSTTY_TERMINAL_DATA_PWD, s, "pwd"); break;
      case CONF_SCROLLBACK: ok = ex_scrollback(s); break;
      case CONF_PROGRESS: ok = ex_progress(s); break;
      case CONF_PROMPT: ok = ex_prompt(s); break;
      case CONF_UNKNOWN: ok = ex_unknown(s); break;
      default: ok = false; break;
    }
    if (!ok) {
      S.r->step = i;
      ghostty_terminal_free(t);
      return 1;
    }
  }
  ghostty_terminal_free(t);
  return 0;
}

bool conformance_run(const ConfCase *c, ConfResult *out) {
  memset(out, 0, sizeof *out);
  out->step = -1;
  S.r = out;
  int bad = play(c, -1);
  if (bad == 2) {
    out->status = CONF_FAIL;
    return false;
  }
  out->variants = 1;
  if (c->split) {
    const ConfStep *feed = NULL;
    for (int i = 0; i < c->nsteps; i++)
      if (c->steps[i].kind == CONF_FEED) {
        feed = &c->steps[i];
        break;
      }
    /* the reader refuses a split case without exactly one feed; that promise
     * is invisible here, so a missing feed is the runner's own error */
    if (feed) {
      decode(feed->p, feed->n);
      size_t len = S.span_len; /* the feed's own length: every expectation that
                                * runs decodes into the same scratch, so this
                                * bound must not be read through it again */
      for (size_t cut = 1; cut < len && !bad; cut++) {
        out->variants++;
        bad = play(c, (int)cut);
        if (bad == 2) {
          out->status = CONF_FAIL;
          return false;
        }
        if (bad == 1) { /* say which cut broke it */
          char moved[CONF_DETAIL_MAX];
          snprintf(moved, sizeof moved, "cut at %llu: %s", (unsigned long long)cut, out->detail);
          snprintf(out->detail, sizeof out->detail, "%s", moved);
        }
      }
    }
  }
  if (bad) {
    out->status = c->divergence ? CONF_DIVERGES : CONF_FAIL;
    return true;
  }
  out->status = c->divergence ? CONF_RESOLVED : CONF_PASS;
  return true;
}
