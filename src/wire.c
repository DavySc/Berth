#include "wire.h"
#include <string.h>

/* One table drives both directions: the fixed fields each type carries.
 *   i id   p protocol   v value (u32)   b value (u8)   n next id
 *   s cols rows cell_w cell_h           e exited      o folder length
 *   control: t tag (u32)  r revision (u64)  h host id (u64)  a arg (u32)  k kind (u8)  g flags (u8)
 * and whether free-form data may follow. */
typedef struct {
  uint8_t type;
  const char *fields;
  bool data;
} Shape;

static const Shape shapes[] = {
  { MSG_HELLO, "pb", false },   { MSG_CONFIG, "", true },       { MSG_NEW, "iso", true },
  { MSG_INPUT, "i", true },     { MSG_RESIZE, "is", false },    { MSG_KILL, "i", false },
  { MSG_LAYOUT, "", true },     { MSG_BUSY, "", false },        { MSG_SHUTDOWN, "", false },
  { MSG_WELCOME, "pbn", false },{ MSG_PANE, "isev", true },     { MSG_SNAPSHOT, "i", true },
  { MSG_END, "", false },       { MSG_DATA, "i", true },        { MSG_EXITED, "iv", false },
  { MSG_FAILED, "i", false },   { MSG_BUSY_REPLY, "v", false }, { MSG_RESIZED, "is", false },
  /* control */
  { MSG_CTL_LIST, "t", false },       { MSG_CTL_CAPTURE, "tikga", false }, { MSG_CTL_SEND, "ti", true },
  { MSG_CTL_KEY, "tiakg", false },    { MSG_CTL_PASTE, "ti", true },       { MSG_CTL_WAIT, "tia", false },
  { MSG_CTL_KILL, "ti", false },      { MSG_CTL_WATCH, "ta", false },      { MSG_CTL_UNWATCH, "t", false },
  { MSG_CTL_LISTED, "trh", true },     { MSG_CTL_DATA, "t", true },         { MSG_CTL_DATA_END, "ta", false },
  { MSG_CTL_WAITED, "tikv", false },  { MSG_CTL_EVENT, "rkiv", false },    { MSG_CTL_RESULT, "tk", false },
};

static const Shape *shape_of(uint8_t type) {
  for (size_t i = 0; i < sizeof shapes / sizeof shapes[0]; i++)
    if (shapes[i].type == type) return &shapes[i];
  return NULL;
}

bool wire_is_control(uint8_t type) {
  switch (type) {
    case MSG_CTL_LIST: case MSG_CTL_CAPTURE: case MSG_CTL_SEND: case MSG_CTL_KEY: case MSG_CTL_PASTE:
    case MSG_CTL_WAIT: case MSG_CTL_KILL: case MSG_CTL_WATCH: case MSG_CTL_UNWATCH: case MSG_CTL_LISTED:
    case MSG_CTL_DATA: case MSG_CTL_DATA_END: case MSG_CTL_WAITED: case MSG_CTL_EVENT: case MSG_CTL_RESULT:
      return true;
    default: return false;
  }
}

static uint8_t *put16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; return p + 2; }
static uint8_t *put32(uint8_t *p, uint32_t v) { return put16(put16(p, (uint16_t)(v >> 16)), (uint16_t)v); }
static uint8_t *put64(uint8_t *p, uint64_t v) { return put32(put32(p, (uint32_t)(v >> 32)), (uint32_t)v); }
static uint16_t get16(const uint8_t *p) { return (uint16_t)((p[0] << 8) | p[1]); }
static uint32_t get32(const uint8_t *p) { return ((uint32_t)get16(p) << 16) | get16(p + 2); }
static uint64_t get64(const uint8_t *p) { return ((uint64_t)get32(p) << 32) | get32(p + 4); }

void wire_header(uint8_t out[WIRE_HEADER], uint8_t type, uint32_t len) {
  out[0] = type;
  put32(out + 1, len);
}

void wire_read_header(const uint8_t in[WIRE_HEADER], uint8_t *type, uint32_t *len) {
  *type = in[0];
  *len = get32(in + 1);
}

size_t wire_fixed(const WireMsg *m, uint8_t out[WIRE_MAX_PAYLOAD_FIXED]) {
  const Shape *s = shape_of(m->type);
  uint8_t *p = out;
  for (const char *f = s ? s->fields : ""; *f; f++) {
    switch (*f) {
      case 'i': p = put32(p, m->id); break;
      case 'p': p = put32(p, m->protocol); break;
      case 'v': p = put32(p, m->value); break;
      case 'b': *p++ = (uint8_t)m->value; break;
      case 'n': p = put32(p, m->next_id); break;
      case 'e': *p++ = m->exited ? 1 : 0; break;
      case 'o': p = put16(p, m->folder_len); break;
      case 't': p = put32(p, m->tag); break;
      case 'r': p = put64(p, m->revision); break;
      case 'h': p = put64(p, m->host); break;
      case 'a': p = put32(p, m->arg); break;
      case 'k': *p++ = m->kind; break;
      case 'g': *p++ = m->flags; break;
      case 's':
        p = put16(put16(put16(put16(p, m->cols), m->rows), m->cell_w), m->cell_h);
        break;
    }
  }
  return (size_t)(p - out);
}

/* What a control message may hold. Anything else is refused here, so that what
 * parses always encodes back to the same bytes and the host never sees a value
 * the enumerations do not name. */
static bool control_ok(const WireMsg *m) {
  switch (m->type) {
    case MSG_CTL_CAPTURE: return m->kind <= CTLCAP_HTML && !(m->flags & ~(CTLCAPF_TRIM | CTLCAPF_SCROLLBACK));
    case MSG_CTL_KEY:
      return m->kind <= CTLKEY_RELEASE && !(m->flags & ~(CTLMOD_SHIFT | CTLMOD_ALT | CTLMOD_CTRL | CTLMOD_SUPER));
    case MSG_CTL_WATCH: return !(m->arg & ~((1u << CTLEV_COUNT) - 1));
    case MSG_CTL_WAITED: return m->kind <= CTLWAIT_GONE && (m->kind == CTLWAIT_EXITED || !m->value);
    case MSG_CTL_LISTED: return m->host != 0;
    case MSG_CTL_EVENT: return m->revision >= 1 && m->kind < CTLEV_COUNT;
    case MSG_CTL_RESULT: return m->kind < CTL_STATUS_COUNT;
    default: return true;
  }
}

static bool control_data_ok(const WireMsg *m) {
  switch (m->type) {
    case MSG_CTL_SEND:
    case MSG_CTL_PASTE: return m->len >= 1 && m->len <= WIRE_CTL_SEND_MAX;
    case MSG_CTL_DATA: return m->len >= 1 && m->len <= WIRE_CTL_CHUNK;
    case MSG_CTL_LISTED: return wire_ctl_panes(m->data, m->len, NULL, 0, &(size_t){ 0 });
    default: return true;
  }
}

bool wire_parse(uint8_t type, const uint8_t *p, size_t n, WireMsg *m) {
  const Shape *s = shape_of(type);
  memset(m, 0, sizeof *m);
  if (!s || (n && !p)) return false;
  m->type = type;
  size_t at = 0;
  for (const char *f = s->fields; *f; f++) {
    size_t need = *f == 'b' || *f == 'e' || *f == 'k' || *f == 'g' ? 1 : *f == 'o' ? 2 : *f == 's' || *f == 'r' || *f == 'h' ? 8 : 4;
    if (n - at < need) return false;
    const uint8_t *q = p + at;
    switch (*f) {
      case 'i': m->id = get32(q); break;
      case 'p': m->protocol = get32(q); break;
      case 'v': m->value = get32(q); break;
      case 'b': m->value = q[0]; break;
      case 'n': m->next_id = get32(q); break;
      case 'e': m->exited = q[0] != 0; break;
      case 'o': m->folder_len = get16(q); break;
      case 't': m->tag = get32(q); break;
      case 'r': m->revision = get64(q); break;
      case 'h': m->host = get64(q); break;
      case 'a': m->arg = get32(q); break;
      case 'k': m->kind = q[0]; break;
      case 'g': m->flags = q[0]; break;
      case 's':
        m->cols = get16(q);
        m->rows = get16(q + 2);
        m->cell_w = get16(q + 4);
        m->cell_h = get16(q + 6);
        /* a terminal this size is the most the window will ever ask for */
        if (m->cols < 1 || m->cols > TERM_MAX_COLS || m->rows < 1 || m->rows > TERM_MAX_ROWS ||
            m->cell_w < 1 || m->cell_w > 512 || m->cell_h < 1 || m->cell_h > 512)
          return false;
        break;
    }
    at += need;
  }
  if (!s->data) return at == n && (!wire_is_control(type) || control_ok(m));
  m->len = n - at;
  m->data = m->len ? p + at : NULL;
  if (wire_is_control(type)) return control_ok(m) && control_data_ok(m);
  if (type == MSG_NEW) {
    if (m->folder_len > WIRE_MAX_FOLDER || m->folder_len > m->len) return false;
    if (m->folder_len && memchr(m->data, 0, m->folder_len)) return false;
    size_t command = m->len - m->folder_len;
    if (command < 2 || command % 2 || command / 2 > WIRE_MAX_CMDLINE) return false;
  }
  return true;
}

/* ------------------------------------------------------------------ PaneMeta
 *   u16 title length, that many u16 units
 *   u8  progress + 1        u8 unseen        u8 records
 *   each: u8 state, u8 kind, u8 progress + 1, then id, app, title, msg,
 *         each a u8 length and that many bytes */
static uint8_t *put_text(uint8_t *p, const char *s, size_t cap) {
  size_t n = strnlen(s, cap - 1);
  *p++ = (uint8_t)n;
  memcpy(p, s, n);
  return p + n;
}

size_t wire_state_put(const PaneMeta *s, uint8_t out[WIRE_MAX_STATE]) {
  uint16_t units = 0;
  while (units < 255 && s->title[units]) units++;
  uint8_t *p = put16(out, units);
  for (uint16_t i = 0; i < units; i++) p = put16(p, (uint16_t)s->title[i]);
  *p++ = (uint8_t)(s->progress + 1);
  *p++ = s->status.unseen ? 1 : 0;
  *p++ = (uint8_t)s->status.count;
  for (int i = 0; i < s->status.count && i < STATUS_MAX_RECORDS; i++) {
    const StatusRecord *r = &s->status.rec[i];
    *p++ = (uint8_t)r->state;
    *p++ = (uint8_t)r->kind;
    *p++ = (uint8_t)(r->progress + 1);
    p = put_text(p, r->id, sizeof r->id);
    p = put_text(p, r->app, sizeof r->app);
    p = put_text(p, r->title, sizeof r->title);
    p = put_text(p, r->msg, sizeof r->msg);
  }
  return (size_t)(p - out);
}

/* Reads from what is left; once it runs short, everything after fails too. */
typedef struct {
  const uint8_t *p;
  size_t left;
  bool ok;
} Reader;

static const uint8_t *take(Reader *r, size_t n) {
  static const uint8_t zeros[4] = { 0 };
  if (!r->ok || n > r->left) {
    r->ok = false;
    return zeros; /* readable for the up to four bytes a number takes */
  }
  const uint8_t *at = r->p;
  r->p += n;
  r->left -= n;
  return at;
}

static uint8_t take8(Reader *r) { return *take(r, 1); }

static void take_text(Reader *r, char *out, size_t cap) {
  size_t n = take8(r);
  if (n >= cap) r->ok = false;
  const uint8_t *s = take(r, n);
  if (!r->ok) n = 0;
  if (n && memchr(s, 0, n)) r->ok = false;
  memcpy(out, s, n);
  out[n] = 0;
}

bool wire_state(const uint8_t *p, size_t n, PaneMeta *out) {
  Reader r = { p, n, p != NULL };
  memset(out, 0, sizeof *out);
  uint16_t units = get16(take(&r, 2));
  if (units > 255) return false;
  for (uint16_t i = 0; i < units; i++)
    if (!(out->title[i] = get16(take(&r, 2)))) return false;
  out->progress = take8(&r) - 1;
  uint8_t unseen = take8(&r);
  out->status.unseen = unseen != 0;
  out->status.count = take8(&r);
  if (out->progress > 101 || unseen > 1 || out->status.count > STATUS_MAX_RECORDS) return false;
  for (int i = 0; i < out->status.count && r.ok; i++) {
    StatusRecord *rec = &out->status.rec[i];
    uint8_t state = take8(&r), kind = take8(&r);
    rec->progress = take8(&r) - 1;
    if (state <= ST_NONE || state > ST_BLOCKED || kind > SK_AUTH || rec->progress > 100) return false;
    rec->state = (StatusState)state;
    rec->kind = (StatusKind)kind;
    take_text(&r, rec->id, sizeof rec->id);
    take_text(&r, rec->app, sizeof rec->app);
    take_text(&r, rec->title, sizeof rec->title);
    take_text(&r, rec->msg, sizeof rec->msg);
  }
  return r.ok && !r.left;
}

/* ------------------------------------------------------------ control panes
 *   u16 count, then each: u32 id, u16 cols, u16 rows, u8 exited, u32 exit code,
 *   u8 busy, u8 status, u16 title length, that many bytes of UTF-8 */
/* Strict: no NUL, no overlong form, no surrogate, nothing above U+10FFFF. */
static bool utf8_ok(const uint8_t *s, size_t n) {
  for (size_t i = 0; i < n;) {
    uint8_t b = s[i];
    size_t len = b < 0x80 ? 1 : b >= 0xC2 && b <= 0xDF ? 2 : b >= 0xE0 && b <= 0xEF ? 3 : b >= 0xF0 && b <= 0xF4 ? 4 : 0;
    if (!len || len > n - i || !b) return false;
    for (size_t k = 1; k < len; k++)
      if ((s[i + k] & 0xC0) != 0x80) return false;
    if (b == 0xE0 && s[i + 1] < 0xA0) return false;
    if (b == 0xED && s[i + 1] >= 0xA0) return false;
    if (b == 0xF0 && s[i + 1] < 0x90) return false;
    if (b == 0xF4 && s[i + 1] >= 0x90) return false;
    i += len;
  }
  return true;
}

size_t wire_ctl_panes_put(const CtlPane *p, size_t count, uint8_t out[WIRE_MAX_CTL_LIST]) {
  if (count > MAX_PANES) return 0;
  uint8_t *o = put16(out, (uint16_t)count);
  for (size_t i = 0; i < count; i++) {
    size_t n = strnlen(p[i].title, sizeof p[i].title);
    if (n > WIRE_CTL_TITLE_MAX || !utf8_ok((const uint8_t *)p[i].title, n)) return 0;
    if (p[i].cols < 1 || p[i].cols > TERM_MAX_COLS || p[i].rows < 1 || p[i].rows > TERM_MAX_ROWS ||
        p[i].status > ST_BLOCKED)
      return 0;
    o = put32(o, p[i].id);
    o = put16(put16(o, p[i].cols), p[i].rows);
    *o++ = p[i].exited ? 1 : 0;
    o = put32(o, p[i].exit_code);
    *o++ = p[i].busy ? 1 : 0;
    *o++ = p[i].status;
    o = put16(o, (uint16_t)n);
    memcpy(o, p[i].title, n);
    o += n;
  }
  return (size_t)(o - out);
}

bool wire_ctl_panes(const uint8_t *p, size_t n, CtlPane *out, size_t cap, size_t *count) {
  *count = 0;
  Reader r = { p, n, p != NULL };
  size_t want = get16(take(&r, 2));
  if (!r.ok || want > MAX_PANES || (out && want > cap)) return false;
  CtlPane scratch;
  for (size_t i = 0; i < want; i++) {
    CtlPane *c = out ? &out[i] : &scratch;
    memset(c, 0, sizeof *c);
    c->id = get32(take(&r, 4));
    c->cols = get16(take(&r, 2));
    c->rows = get16(take(&r, 2));
    uint8_t exited = take8(&r);
    c->exit_code = get32(take(&r, 4));
    uint8_t busy = take8(&r);
    c->status = take8(&r);
    size_t tl = get16(take(&r, 2));
    const uint8_t *t = take(&r, tl);
    if (!r.ok || tl > WIRE_CTL_TITLE_MAX || exited > 1 || busy > 1 || c->status > ST_BLOCKED ||
        c->cols < 1 || c->cols > TERM_MAX_COLS || c->rows < 1 || c->rows > TERM_MAX_ROWS ||
        !utf8_ok(t, tl))
      return false;
    c->exited = exited != 0;
    c->busy = busy != 0;
    memcpy(c->title, t, tl);
    c->title[tl] = 0;
  }
  if (!r.ok || r.left) return false;
  *count = want;
  return true;
}
