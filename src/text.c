#include "text.h"
#include <string.h>

static uint32_t lower(uint32_t c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }

/* Characters an address is made of. Non-ASCII letters are allowed; spaces,
 * punctuation, arrows and box drawing (a TUI's border) are not. */
static bool url_char(uint32_t c) {
  if (c <= 0x20 || c == 0x7F) return false;
  if (c < 0x80) return !strchr("\"<>\\^`{|}", (int)c);
  if (c <= 0xA0) return false;
  if ((c >= 0x2000 && c <= 0x2BFF) || (c >= 0x3000 && c <= 0x303F)) return false;
  return !(c >= 0xD800 && c <= 0xF8FF) && !(c >= 0xFE00 && c <= 0xFFFF) && c <= 0x10FFFF;
}

/* Length of "http://" or "https://" at i, or 0. */
static int scheme_at(const uint32_t *cells, int n, int i) {
  static const char *const schemes[] = { "http://", "https://" };
  for (int s = 0; s < 2; s++) {
    int k = 0;
    while (schemes[s][k] && i + k < n && lower(cells[i + k]) == (uint32_t)schemes[s][k]) k++;
    if (!schemes[s][k]) return k;
  }
  return 0;
}

/* Drops what ends a sentence rather than an address, and a closing bracket that
 * was never opened inside it: "(see http://x/a_(b))." keeps "http://x/a_(b)". */
static int trim_url(const uint32_t *cells, int from, int end) {
  int round = 0, square = 0;
  for (int i = from; i < end; i++) {
    if (cells[i] == '(') round++;
    else if (cells[i] == ')') round--;
    else if (cells[i] == '[') square++;
    else if (cells[i] == ']') square--;
  }
  while (end > from) {
    uint32_t c = cells[end - 1];
    if (c == ')' && round < 0) round++;
    else if (c == ']' && square < 0) square++;
    else if (c != '.' && c != ',' && c != ';' && c != ':' && c != '!' && c != '?' && c != '\'') break;
    end--;
  }
  return end;
}

bool text_url_at(const uint32_t *cells, int n, int at, int *start, int *end) {
  if (!cells || at < 0 || at >= n) return false;
  for (int i = 0; i <= at;) {
    int head = scheme_at(cells, n, i);
    if (!head) { i++; continue; }
    int stop = i + head;
    /* a second address glued on (a redirect parameter) belongs to the first */
    while (stop < n && url_char(cells[stop])) stop++;
    int cut = trim_url(cells, i, stop);
    if (cut > i + head && at < cut) {
      *start = i;
      *end = cut;
      return true;
    }
    i = stop;
  }
  return false;
}

static int word_class(uint32_t c) {
  if (c == 0 || c == ' ' || c == '\t') return 0;
  if (c >= 0x80 || c == '_' || (c >= '0' && c <= '9') || (lower(c) >= 'a' && lower(c) <= 'z')) return 1;
  return 2; /* punctuation runs are words of their own */
}

int text_word(const uint32_t *cells, int n, int x, WordMove move) {
  if (!cells || n <= 0) return -1;
  if (x < -1) x = -1;
  if (x > n) x = n;
  if (move == WORD_NEXT) {
    int c = x >= 0 && x < n ? word_class(cells[x]) : 0;
    int i = x < 0 ? 0 : x;
    while (c && i < n && word_class(cells[i]) == c) i++;
    while (i < n && !word_class(cells[i])) i++;
    return i < n ? i : -1;
  }
  if (move == WORD_END) {
    int i = x + 1;
    while (i < n && !word_class(cells[i])) i++;
    if (i >= n) return -1;
    while (i + 1 < n && word_class(cells[i + 1]) == word_class(cells[i])) i++;
    return i;
  }
  int i = x - 1;
  if (i >= n) i = n - 1;
  while (i >= 0 && !word_class(cells[i])) i--;
  if (i < 0) return -1;
  while (i > 0 && word_class(cells[i - 1]) == word_class(cells[i])) i--;
  return i;
}

static int hex(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  c = (char)lower((unsigned char)c);
  return c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

static bool same_name(const char *a, size_t n, const char *b) {
  if (strlen(b) != n) return false;
  for (size_t i = 0; i < n; i++)
    if (lower((unsigned char)a[i]) != lower((unsigned char)b[i])) return false;
  return true;
}

bool text_folder(const char *report, size_t len, const char *host, char *out, size_t cap) {
  if (!report || !out || cap < 4 || len > 4096) return false;
  const char *p = report, *end = report + len;
  bool uri = len >= 7 && same_name(report, 7, "file://");
  if (uri) {
    p += 7;
    const char *slash = memchr(p, '/', (size_t)(end - p));
    if (!slash) return false;
    size_t name = (size_t)(slash - p);
    if (name && !same_name(p, name, "localhost") && !(host && same_name(p, name, host))) return false;
    p = slash + 1; /* "/C:/..." */
  } else if (end - p >= 2 && p[0] == '"' && end[-1] == '"') {
    p++; /* Windows Terminal's documented prompt snippet quotes the path */
    end--;
  }

  size_t n = 0;
  while (p < end) {
    unsigned char c = (unsigned char)*p++;
    if (uri && c == '%') {
      if (end - p < 2) return false;
      int hi = hex(p[0]), lo = hex(p[1]);
      if (hi < 0 || lo < 0) return false;
      c = (unsigned char)(hi * 16 + lo);
      p += 2;
    }
    if (c < 0x20 || c == 0x7F || strchr("<>\"|?*", c)) return false;
    if (c == '/') c = '\\';
    if (n + 2 > cap) return false; /* leaves room for "C:" -> "C:\" */
    out[n++] = (char)c;
  }
  if (n < 2 || out[1] != ':' || lower((unsigned char)out[0]) < 'a' || lower((unsigned char)out[0]) > 'z') return false;
  if (n == 2) out[n++] = '\\';
  if (out[2] != '\\' || n + 1 > cap) return false;
  out[n] = 0;
  /* a second colon would name a stream or a device, never a folder */
  return !memchr(out + 2, ':', n - 2);
}

/* The codepoint starting at s, and how many bytes it takes; U+FFFD and 1 for
 * anything that is not the shortest form of a scalar value. */
static size_t decode(const uint8_t *s, size_t len, uint32_t *cp) {
  static const uint32_t least[5] = { 0, 0, 0x80, 0x800, 0x10000 };
  uint8_t b = s[0];
  size_t n = b < 0x80 ? 1 : (b & 0xE0) == 0xC0 ? 2 : (b & 0xF0) == 0xE0 ? 3 : (b & 0xF8) == 0xF0 ? 4 : 0;
  uint32_t v = n == 1 ? b : b & (0x7Fu >> n);
  bool ok = n && n <= len;
  for (size_t i = 1; ok && i < n; i++) {
    ok = (s[i] & 0xC0) == 0x80;
    v = (v << 6) | (s[i] & 0x3F);
  }
  ok = ok && v >= least[n] && v <= 0x10FFFF && (v < 0xD800 || v > 0xDFFF);
  *cp = ok ? v : 0xFFFD;
  return ok ? n : 1;
}

int text_utf16(const uint8_t *s, size_t len, uint16_t *out, int cap) {
  int n = 0;
  for (size_t at = 0; at < len;) {
    uint32_t cp;
    at += decode(s + at, len - at, &cp);
    int units = cp > 0xFFFF ? 2 : 1;
    if (n + units >= cap) break;
    if (units == 1) out[n++] = (uint16_t)cp;
    else {
      out[n++] = (uint16_t)(0xD800 + ((cp - 0x10000) >> 10));
      out[n++] = (uint16_t)(0xDC00 + ((cp - 0x10000) & 0x3FF));
    }
  }
  out[n] = 0;
  return n;
}

/* One code point as UTF-8; the number of bytes (1 to 4). */
size_t text_put_utf8(uint32_t cp, uint8_t out[4]) {
  if (cp < 0x80) { out[0] = (uint8_t)cp; return 1; }
  if (cp < 0x800) { out[0] = (uint8_t)(0xC0 | cp >> 6); out[1] = (uint8_t)(0x80 | (cp & 0x3F)); return 2; }
  if (cp < 0x10000) {
    out[0] = (uint8_t)(0xE0 | cp >> 12); out[1] = (uint8_t)(0x80 | ((cp >> 6) & 0x3F));
    out[2] = (uint8_t)(0x80 | (cp & 0x3F));
    return 3;
  }
  out[0] = (uint8_t)(0xF0 | cp >> 18); out[1] = (uint8_t)(0x80 | ((cp >> 12) & 0x3F));
  out[2] = (uint8_t)(0x80 | ((cp >> 6) & 0x3F)); out[3] = (uint8_t)(0x80 | (cp & 0x3F));
  return 4;
}

size_t text_utf8(const uint16_t *s, char *out, size_t cap) {
  size_t n = 0;
  for (size_t i = 0; s[i];) {
    uint32_t cp = s[i++];
    if (cp >= 0xD800 && cp <= 0xDBFF && s[i] >= 0xDC00 && s[i] <= 0xDFFF) {
      cp = 0x10000 + ((cp - 0xD800) << 10) + (s[i++] - 0xDC00u);
    } else if (cp >= 0xD800 && cp <= 0xDFFF) {
      cp = 0xFFFD; /* a half of a pair on its own */
    }
    uint8_t b[4];
    size_t k = text_put_utf8(cp, b);
    if (n + k >= cap) break;
    memcpy(out + n, b, k);
    n += k;
  }
  out[n] = 0;
  return n;
}

static bool one_of(uint16_t c, const char *set) {
  for (; *set; set++)
    if (c == (uint16_t)(unsigned char)*set) return true;
  return false;
}

/* PowerShell reads the typographic quotes as quotes too. */
static bool single_quote(uint16_t c) { return c == '\'' || (c >= 0x2018 && c <= 0x201B); }

bool text_quote_path(const uint16_t *path, uint16_t *out, size_t cap) {
  bool bare = true, expands = false, cmd_syntax = false;
  size_t n = 0, extra = 0;
  for (; path[n]; n++) {
    uint16_t c = path[n];
    if (c < 0x20 || c == '"') return false; /* not in a Windows file name */
    bool plain = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                 one_of(c, "\\/:._-~");
    bare = bare && plain;
    /* inside double quotes PowerShell still reads these */
    expands = expands || c == '$' || c == '`' || (c >= 0x201C && c <= 0x201E);
    cmd_syntax = cmd_syntax || one_of(c, "&|<>^"); /* cmd reads these inside single quotes */
    if (single_quote(c)) extra++;
  }
  if (!n || (expands && cmd_syntax)) return false;
  uint16_t quote = bare ? 0 : expands ? '\'' : '"';
  if (n + (quote ? 2 : 0) + (quote == '\'' ? extra : 0) + 1 > cap) return false;
  size_t w = 0;
  if (quote) out[w++] = quote;
  for (size_t i = 0; i < n; i++) {
    out[w++] = path[i];
    if (quote == '\'' && single_quote(path[i])) out[w++] = path[i]; /* twice means once */
  }
  if (quote) out[w++] = quote;
  out[w] = 0;
  return true;
}

const uint16_t *text_after_dashes(const uint16_t *line) {
  bool quoted = false, start = true;
  size_t slashes = 0;
  for (size_t i = 0; line[i]; i++) {
    uint16_t c = line[i];
    bool space = c == ' ' || c == '\t';
    if (!quoted && start && c == '-' && line[i + 1] == '-' &&
        (!line[i + 2] || line[i + 2] == ' ' || line[i + 2] == '\t')) {
      const uint16_t *rest = line + i + 2;
      while (*rest == ' ' || *rest == '\t') rest++;
      return *rest ? rest : NULL;
    }
    if (c == '"' && slashes % 2 == 0) quoted = !quoted; /* \" is a quote character */
    slashes = c == '\\' ? slashes + 1 : 0;
    start = !quoted && space;
  }
  return NULL;
}
