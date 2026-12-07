#include "wire.h"
#include <string.h>

/* One table drives both directions: the fixed fields each type carries.
 *   i id   p protocol   v value (u32)   b value (u8)   n next id
 *   s cols rows cell_w cell_h           e exited
 * and whether free-form data may follow. */
typedef struct {
  uint8_t type;
  const char *fields;
  bool data;
} Shape;

static const Shape shapes[] = {
  { MSG_HELLO, "pb", false },   { MSG_CONFIG, "", true },       { MSG_NEW, "is", true },
  { MSG_INPUT, "i", true },     { MSG_RESIZE, "is", false },    { MSG_KILL, "i", false },
  { MSG_LAYOUT, "", true },     { MSG_BUSY, "", false },        { MSG_SHUTDOWN, "", false },
  { MSG_WELCOME, "pbn", false },{ MSG_PANE, "isev", true },     { MSG_SNAPSHOT, "i", true },
  { MSG_END, "", false },       { MSG_DATA, "i", true },        { MSG_EXITED, "iv", false },
  { MSG_FAILED, "i", false },   { MSG_BUSY_REPLY, "v", false },
};

static const Shape *shape_of(uint8_t type) {
  for (size_t i = 0; i < sizeof shapes / sizeof shapes[0]; i++)
    if (shapes[i].type == type) return &shapes[i];
  return NULL;
}

static uint8_t *put16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; return p + 2; }
static uint8_t *put32(uint8_t *p, uint32_t v) { return put16(put16(p, (uint16_t)(v >> 16)), (uint16_t)v); }
static uint16_t get16(const uint8_t *p) { return (uint16_t)((p[0] << 8) | p[1]); }
static uint32_t get32(const uint8_t *p) { return ((uint32_t)get16(p) << 16) | get16(p + 2); }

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
      case 's':
        p = put16(put16(put16(put16(p, m->cols), m->rows), m->cell_w), m->cell_h);
        break;
    }
  }
  return (size_t)(p - out);
}

bool wire_parse(uint8_t type, const uint8_t *p, size_t n, WireMsg *m) {
  const Shape *s = shape_of(type);
  memset(m, 0, sizeof *m);
  if (!s || (n && !p)) return false;
  m->type = type;
  size_t at = 0;
  for (const char *f = s->fields; *f; f++) {
    size_t need = *f == 'b' || *f == 'e' ? 1 : *f == 's' ? 8 : 4;
    if (n - at < need) return false;
    const uint8_t *q = p + at;
    switch (*f) {
      case 'i': m->id = get32(q); break;
      case 'p': m->protocol = get32(q); break;
      case 'v': m->value = get32(q); break;
      case 'b': m->value = q[0]; break;
      case 'n': m->next_id = get32(q); break;
      case 'e': m->exited = q[0] != 0; break;
      case 's':
        m->cols = get16(q);
        m->rows = get16(q + 2);
        m->cell_w = get16(q + 4);
        m->cell_h = get16(q + 6);
        /* a terminal this size is the most the window will ever ask for */
        if (m->cols < 1 || m->cols > 1000 || m->rows < 1 || m->rows > 500 ||
            m->cell_w < 1 || m->cell_w > 512 || m->cell_h < 1 || m->cell_h > 512)
          return false;
        break;
    }
    at += need;
  }
  if (!s->data) return at == n;
  m->len = n - at;
  m->data = m->len ? p + at : NULL;
  if (type == MSG_NEW && (m->len < 2 || m->len % 2 || m->len / 2 > WIRE_MAX_CMDLINE)) return false;
  return true;
}

static bool terminated(const char *s, size_t cap) { return memchr(s, 0, cap) != NULL; }

bool wire_state(const uint8_t *p, size_t n, PaneState *out) {
  if (!p || n != sizeof *out) return false;
  memcpy(out, p, sizeof *out);
  /* anything but 0 or 1 in a bool is undefined behaviour: normalise it first */
  unsigned char *unseen = (unsigned char *)&out->status.unseen;
  if (*unseen > 1) *unseen = 1;
  out->title[255] = 0;
  if (out->progress < -1 || out->progress > 101) return false;
  if (out->status.count < 0 || out->status.count > STATUS_MAX_RECORDS) return false;
  for (int i = 0; i < out->status.count; i++) {
    const StatusRecord *r = &out->status.rec[i];
    int state, kind;
    memcpy(&state, &r->state, sizeof state);
    memcpy(&kind, &r->kind, sizeof kind);
    if (state <= ST_NONE || state > ST_BLOCKED || kind < SK_NONE || kind > SK_AUTH) return false;
    if (r->progress < -1 || r->progress > 100) return false;
    if (!terminated(r->id, sizeof r->id) || !terminated(r->app, sizeof r->app) ||
        !terminated(r->title, sizeof r->title) || !terminated(r->msg, sizeof r->msg))
      return false;
  }
  return true;
}
