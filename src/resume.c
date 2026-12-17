#include "resume.h"
#include "sha256.h"
#include <stdio.h>
#include <string.h>

/* ------------------------------------------------------------------ the value grammar */
static bool is_digit(char c) { return c >= '0' && c <= '9'; }
static bool is_lower(char c) { return c >= 'a' && c <= 'z'; }
static bool is_hex(char c) { return is_digit(c) || (c >= 'a' && c <= 'f'); }

/* The protocol's value characters: everything printable except the separators
 * (":" and ";"), so no escaping is ever needed. */
static bool is_value(char c) {
  static const bool ok[256] = {
    ['A'] = true, ['B'] = true, ['C'] = true, ['D'] = true, ['E'] = true, ['F'] = true, ['G'] = true,
    ['H'] = true, ['I'] = true, ['J'] = true, ['K'] = true, ['L'] = true, ['M'] = true, ['N'] = true,
    ['O'] = true, ['P'] = true, ['Q'] = true, ['R'] = true, ['S'] = true, ['T'] = true, ['U'] = true,
    ['V'] = true, ['W'] = true, ['X'] = true, ['Y'] = true, ['Z'] = true,
    ['a'] = true, ['b'] = true, ['c'] = true, ['d'] = true, ['e'] = true, ['f'] = true, ['g'] = true,
    ['h'] = true, ['i'] = true, ['j'] = true, ['k'] = true, ['l'] = true, ['m'] = true, ['n'] = true,
    ['o'] = true, ['p'] = true, ['q'] = true, ['r'] = true, ['s'] = true, ['t'] = true, ['u'] = true,
    ['v'] = true, ['w'] = true, ['x'] = true, ['y'] = true, ['z'] = true,
    ['0'] = true, ['1'] = true, ['2'] = true, ['3'] = true, ['4'] = true,
    ['5'] = true, ['6'] = true, ['7'] = true, ['8'] = true, ['9'] = true,
    ['_'] = true, ['.'] = true, [','] = true, ['+'] = true, ['/'] = true, ['='] = true, ['-'] = true,
  };
  return ok[(unsigned char)c];
}

/* ------------------------------------------------------------------ base64 */
static int b64_val(char c) {
  if (c >= 'A' && c <= 'Z') return c - 'A';
  if (c >= 'a' && c <= 'z') return c - 'a' + 26;
  if (c >= '0' && c <= '9') return c - '0' + 52;
  if (c == '+') return 62;
  if (c == '/') return 63;
  return -1;
}

/* Standard base64, padding optional. Decoded into out (cap bytes, not counting
 * the terminator); longer than that is a rejection. Returns the decoded
 * length, or -1. An empty value decodes to an empty string. With padding the
 * group ends in one or two '='; unpadded values simply stop. */
static int b64_decode(const char *s, size_t n, char *out, size_t cap) {
  uint32_t bits = 0;
  int have = 0, len = 0;
  size_t at = 0;
  bool padded = false;
  while (at < n) {
    char c = s[at++];
    if (c == '=') { /* padding ends the value */
      padded = true;
      break;
    }
    int v = b64_val(c);
    if (v < 0) return -1;
    bits = bits << 6 | (uint32_t)v;
    if (++have == 4) {
      if (len + 3 > (int)cap) return -1;
      out[len++] = (char)(bits >> 16);
      out[len++] = (char)(bits >> 8);
      out[len++] = (char)bits;
      have = 0;
    }
  }
  if (padded) {
    size_t pad = 1;
    while (at < n) { /* nothing but '=' may follow the first one */
      if (s[at++] != '=') return -1;
      pad++;
    }
    if (pad != (size_t)(4 - have)) return -1; /* a group ends in one or two, no more */
  } else if (have == 1) {
    return -1; /* a lone six-bit group is nothing */
  }
  if (have) {
    if (len + have - 1 > (int)cap) return -1;
    bits <<= 6 * (4 - have);
    out[len++] = (char)(bits >> 16);
    if (have == 3) out[len++] = (char)(bits >> 8);
  }
  out[len] = 0;
  return len;
}

/* Decoded text: valid UTF-8, and none of the characters the protocol forbids
 * (the C0 controls, DEL, and the C1 range, however they are written). */
static bool text_ok(const char *s, size_t n) {
  size_t i = 0;
  while (i < n) {
    unsigned char c = (unsigned char)s[i];
    if (c < 0x80) {
      if (c <= 0x1f || c == 0x7f) return false;
      i++;
      continue;
    }
    size_t k = (c & 0xe0) == 0xc0 ? 2 : (c & 0xf0) == 0xe0 ? 3 : (c & 0xf8) == 0xf0 && c <= 0xf4 ? 4 : 0;
    if (!k || n - i < k) return false;
    for (size_t j = 1; j < k; j++)
      if (((unsigned char)s[i + j] & 0xc0) != 0x80) return false;
    if (k == 2 && (c < 0xc2 || (c == 0xc2 && (unsigned char)s[i + 1] >= 0x80 && (unsigned char)s[i + 1] <= 0x9f)))
      return false; /* overlong two-byte form, or the C1 controls */
    if (k == 3 && c == 0xe0 && (unsigned char)s[i + 1] < 0xa0) return false;
    if (k == 3 && c == 0xed && (unsigned char)s[i + 1] > 0x9f) return false; /* surrogates */
    if (k == 4 && c == 0xf0 && (unsigned char)s[i + 1] < 0x90) return false;
    if (k == 4 && c == 0xf4 && (unsigned char)s[i + 1] > 0x8f) return false;
    i += k;
  }
  return true;
}

/* A path the terminal will act on: rooted (a drive, or a share), which also
 * takes the protocol's Unix spelling. */
static bool is_absolute(const char *s, size_t n) {
  if (n < 2) return false;
  if (s[0] == '\\' || s[0] == '/') return true;
  return (s[0] >= 'A' && s[0] <= 'Z' || s[0] >= 'a' && s[0] <= 'z') && s[1] == ':';
}

/* A bare command name: nothing a path separator or drive could hide in. */
static bool is_bare(const char *s, size_t n) {
  for (size_t i = 0; i < n; i++)
    if (s[i] == '/' || s[i] == '\\' || s[i] == ':') return false;
  return true;
}

/* The signature: SHA-256 of the body before the final ":mac=", one ":",
 * and the token. The last 64 hexadecimal digits are the mac. */
static const char *find_mac(const char *body, size_t len) {
  if (len < 5 + RESUME_MAC_HEX) return NULL;
  for (size_t i = len - (5 + RESUME_MAC_HEX);; i++) {
    if (body[i] == ':' && body[i + 1] == 'm' && body[i + 2] == 'a' && body[i + 3] == 'c' && body[i + 4] == '=')
      return body + i;
    if (i + 5 + RESUME_MAC_HEX == len) return NULL;
  }
}

/* mac: 64 hexadecimal digits. Compared a nibble at a time, all the way, so
 * a mismatch says nothing about where the two differed. */
static bool mac_matches(const char *mac, const uint8_t digest[SHA256_BYTES]) {
  uint8_t diff = 0;
  for (int i = 0; i < SHA256_BYTES; i++) {
    char hi = mac[i * 2], lo = mac[i * 2 + 1];
    int vh = is_digit(hi) ? hi - '0' : hi >= 'a' && hi <= 'f' ? hi - 'a' + 10 : -1;
    int vl = is_digit(lo) ? lo - '0' : lo >= 'a' && lo <= 'f' ? lo - 'a' + 10 : -1;
    diff |= vh < 0 || vl < 0 ? 1 : 0;
    diff |= (uint8_t)vh != (uint8_t)(digest[i] >> 4) ? 1 : 0;
    diff |= (uint8_t)vl != (uint8_t)(digest[i] & 15) ? 1 : 0;
  }
  return diff == 0;
}

bool resume_mac_ok(const char *body, size_t len, const char *token) {
  if (!token) return false;
  size_t tlen = strlen(token);
  if (tlen < RESUME_TOKEN_MIN || tlen > RESUME_TOKEN_MAX) return false;
  const char *at = find_mac(body, len);
  if (!at) return false;
  Sha256 s;
  sha256_init(&s);
  sha256_put(&s, body, (size_t)(at - body));
  sha256_put(&s, ":", 1);
  sha256_put(&s, token, tlen);
  uint8_t d[SHA256_BYTES];
  sha256_end(&s, d);
  return mac_matches(at + 5, d);
}

/* ------------------------------------------------------------------ the report */
typedef struct {
  const char *key;
  size_t klen;
  const char *value;
  size_t vlen;
} Pair;

static bool key_is(const Pair *p, const char *k) { return p->klen == strlen(k) && !memcmp(p->key, k, p->klen); }

static void say(char *err, size_t cap, const char *msg, const char *word, size_t n) {
  if (!cap) return;
  if (word) {
    size_t show = n < 30 ? n : 30;
    snprintf(err, cap, "%s '%.*s'", msg, (int)show, word);
  } else {
    snprintf(err, cap, "%s", msg);
  }
}

/* A number with no leading zero, within [lo hi]. */
static bool num_of(const char *s, size_t n, uint64_t lo, uint64_t hi, uint64_t *out) {
  if (!n || s[0] == '0') return false;
  uint64_t v = 0;
  for (size_t i = 0; i < n; i++) {
    if (!is_digit(s[i])) return false;
    v = v * 10 + (uint64_t)(s[i] - '0');
    if (v > hi) return false;
  }
  if (v < lo) return false;
  *out = v;
  return true;
}

ResumeVerdict resume_parse(const char *body, size_t len, const char *token, ResumeReport *out,
                           char *err, size_t err_cap) {
  static ResumeReport r; /* large; one report at a time, not on the stack */

  if (err_cap) err[0] = 0;
  if (!token) {
    say(err, err_cap, "no token: this pane does not offer resume", NULL, 0);
    return RESUME_REJECTED;
  }
  size_t tlen = strlen(token);
  if (tlen < RESUME_TOKEN_MIN || tlen > RESUME_TOKEN_MAX) {
    say(err, err_cap, "the token is not 22..64 characters", NULL, 0);
    return RESUME_REJECTED;
  }

  /* the reserved body: ignored, nothing changes */
  if (len == 1 && body[0] == '?') return RESUME_IGNORED;

  /* the signature is the last pair; without it the report does not count */
  const char *at = find_mac(body, len);
  if (!at) {
    say(err, err_cap, "no :mac= at the end", NULL, 0);
    return RESUME_IGNORED; /* a report not ending with mac is nothing at all */
  }
  size_t before = (size_t)(at - body);

  /* the check comes before anything else is decoded, as the protocol says */
  Sha256 s;
  sha256_init(&s);
  sha256_put(&s, body, before);
  sha256_put(&s, ":", 1);
  sha256_put(&s, token, tlen);
  uint8_t d[SHA256_BYTES];
  sha256_end(&s, d);
  if (!mac_matches(at + 5, d)) {
    say(err, err_cap, "the signature does not match", NULL, 0);
    return RESUME_IGNORED;
  }

  /* the pairs, now that the whole is trusted */
  Pair pairs[16];
  int npairs = 0;
  bool saw_pid = false, saw_time = false, saw_argv = false, saw_clear = false, saw_cwd = false;
  uint32_t pid = 0;
  uint64_t time = 0;
  int argc = 0;
  char cwd[RESUME_MAX_CWD + 1] = { 0 };

  size_t i = 0;
  while (i < before) {
    if (npairs == 16) {
      say(err, err_cap, "more pairs than the protocol allows", NULL, 0);
      return RESUME_REJECTED;
    }
    const char *start = body + i;
    const char *end = memchr(start, ':', before - i);
    end = end ? end : body + before;
    const char *eq = memchr(start, '=', (size_t)(end - start));
    if (!eq || eq == start) {
      say(err, err_cap, "a pair without a key or an =", start, (size_t)(end - start));
      return RESUME_REJECTED;
    }
    Pair p = { start, (size_t)(eq - start), eq + 1, (size_t)(end - eq - 1) };
    for (size_t k = 0; k < p.klen; k++)
      if (!is_lower(p.key[k])) {
        say(err, err_cap, "a key with something other than a..z", p.key, p.klen);
        return RESUME_REJECTED;
      }
    for (size_t v = 0; v < p.vlen; v++)
      if (!is_value(p.value[v])) {
        say(err, err_cap, "a value with a character outside the protocol's set", p.value, p.vlen);
        return RESUME_REJECTED;
      }
    for (int k = 0; k < npairs; k++)
      if (pairs[k].klen == p.klen && !memcmp(pairs[k].key, p.key, p.klen)) {
        say(err, err_cap, "the same key twice:", p.key, p.klen);
        return RESUME_REJECTED;
      }
    if (key_is(&p, "mac")) {
      say(err, err_cap, "mac only at the end", p.key, p.klen);
      return RESUME_REJECTED;
    }
    if (key_is(&p, "pid")) {
      uint64_t v = 0;
      if (!num_of(p.value, p.vlen, 1, 0xFFFFFFFFu, &v)) {
        say(err, err_cap, "pid is not a number from 1", p.value, p.vlen);
        return RESUME_REJECTED;
      }
      pid = (uint32_t)v;
      saw_pid = true;
    } else if (key_is(&p, "time")) {
      uint64_t v = 0;
      if (!num_of(p.value, p.vlen, 1, UINT64_MAX, &v)) {
        say(err, err_cap, "time is not a number from 1", p.value, p.vlen);
        return RESUME_REJECTED;
      }
      time = v;
      saw_time = true;
    } else if (key_is(&p, "clear")) {
      if (p.vlen != 1 || p.value[0] != '1') {
        say(err, err_cap, "clear is not 1", p.value, p.vlen);
        return RESUME_REJECTED;
      }
      saw_clear = true;
    } else if (key_is(&p, "need")) {
      /* the optional keys this terminal must also implement; argv and cwd
       * are both promises berth has made, so it may name no other */
      size_t at2 = 0;
      while (at2 < p.vlen) {
        const char *el = p.value + at2;
        const char *comma = memchr(el, ',', p.vlen - at2);
        size_t elen = comma ? (size_t)(comma - el) : p.vlen - at2;
        bool argv_key = elen == 4 && !memcmp(el, "argv", 4);
        bool cwd_key = elen == 3 && !memcmp(el, "cwd", 3);
        if (!elen || (!argv_key && !cwd_key)) {
          say(err, err_cap, "need asks for a key this terminal does not implement", el, elen);
          return RESUME_REJECTED;
        }
        if (!comma) break;
        at2 += elen + 1;
      }
    } else if (key_is(&p, "argv")) {
      /* base64 elements joined by commas; the first is never empty and is a
       * bare name or an absolute path; the rest may be empty */
      size_t at2 = 0;
      while (at2 <= p.vlen) {
        const char *el = p.value + at2;
        const char *comma = memchr(el, ',', p.vlen - at2);
        size_t elen = comma ? (size_t)(comma - el) : p.vlen - at2;
        if (argc == RESUME_MAX_ARGV) {
          say(err, err_cap, "more argv elements than the protocol allows", NULL, 0);
          return RESUME_REJECTED;
        }
        int n = b64_decode(el, elen, r.argv[argc], RESUME_MAX_ELEMENT);
        if (n < 0) {
          say(err, err_cap, "an argv element is not base64", el, elen);
          return RESUME_REJECTED;
        }
        if (argc == 0) {
          if (!n) {
            say(err, err_cap, "the first argv element is empty", NULL, 0);
            return RESUME_REJECTED;
          }
          if (!is_bare(r.argv[0], (size_t)n) && !is_absolute(r.argv[0], (size_t)n)) {
            say(err, err_cap, "the first argv element is not a bare name or an absolute path", NULL, 0);
            return RESUME_REJECTED;
          }
        }
        if (!text_ok(r.argv[argc], (size_t)n)) {
          say(err, err_cap, "an argv element has a forbidden character", NULL, 0);
          return RESUME_REJECTED;
        }
        argc++;
        if (!comma) break;
        at2 += elen + 1;
      }
      saw_argv = true;
    } else if (key_is(&p, "cwd")) {
      int n = b64_decode(p.value, p.vlen, cwd, RESUME_MAX_CWD);
      if (n < 0) {
        say(err, err_cap, "cwd is not base64", p.value, p.vlen);
        return RESUME_REJECTED;
      }
      if (!text_ok(cwd, (size_t)n) || !is_absolute(cwd, (size_t)n)) {
        say(err, err_cap, "cwd is not an absolute path", NULL, 0);
        return RESUME_REJECTED;
      }
      saw_cwd = true;
    }
    /* keys beyond the protocol's set are passed by: a program may be talking
     * to a terminal that knows more */
    pairs[npairs++] = p;
    i = (size_t)(end - body) + 1;
  }

  if (!saw_pid) {
    say(err, err_cap, "no pid", NULL, 0);
    return RESUME_REJECTED;
  }
  if (!saw_time) {
    say(err, err_cap, "no time", NULL, 0);
    return RESUME_REJECTED;
  }
  if (saw_argv == saw_clear) {
    say(err, err_cap, saw_argv ? "both argv and clear" : "neither argv nor clear", NULL, 0);
    return RESUME_REJECTED;
  }
  r.pid = pid;
  r.time = time;
  r.clear = saw_clear;
  r.has_cwd = saw_cwd;
  r.argc = argc;
  if (saw_cwd) {
    memcpy(r.cwd, cwd, strlen(cwd) + 1);
  } else {
    r.cwd[0] = 0;
  }
  *out = r;
  return RESUME_ACCEPTED;
}
