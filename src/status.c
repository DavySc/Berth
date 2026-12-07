#include "status.h"
#include <string.h>

/* Copies at most cap-1 bytes without splitting a UTF-8 sequence. */
static void copy_str(char *dst, size_t cap, StatusStr s) {
  size_t n = s.p ? s.n : 0;
  if (n > cap - 1) {
    n = cap - 1;
    while (n > 0 && ((unsigned char)s.p[n] & 0xC0) == 0x80) n--;
  }
  if (n) memcpy(dst, s.p, n);
  dst[n] = 0;
}

static bool under(const char *id, const char *parent) {
  size_t n = strlen(parent);
  if (n == 0) return true;
  return strncmp(id, parent, n) == 0 && (id[n] == 0 || id[n] == '/');
}

static bool needs_attention(StatusState st) {
  return st == ST_BLOCKED || st == ST_DONE || st == ST_ERROR;
}

static void refresh_unseen(StatusSet *s) {
  for (int i = 0; i < s->count; i++)
    if (needs_attention(s->rec[i].state)) return;
  s->unseen = false;
}

void status_apply(StatusSet *s, const StatusReport *r) {
  char id[sizeof s->rec[0].id] = { 0 }; /* all of it goes into the record */
  /* An id too long to store would be truncated into a different record: ignore it. */
  if (r->id.n >= sizeof id) return;
  copy_str(id, sizeof id, r->id);

  if (r->state == ST_NONE) {
    int kept = 0;
    for (int i = 0; i < s->count; i++)
      if (!under(s->rec[i].id, id)) s->rec[kept++] = s->rec[i];
    s->count = kept;
    refresh_unseen(s);
    return;
  }

  StatusRecord *rec = NULL;
  for (int i = 0; i < s->count; i++)
    if (strcmp(s->rec[i].id, id) == 0) { rec = &s->rec[i]; break; }
  if (!rec) {
    if (s->count >= STATUS_MAX_RECORDS) return;
    rec = &s->rec[s->count++];
    memset(rec, 0, sizeof *rec);
    memcpy(rec->id, id, sizeof id);
  }
  rec->state = r->state;
  rec->kind = r->state == ST_BLOCKED ? r->kind : SK_NONE;
  rec->progress = (r->state == ST_WORKING || r->state == ST_BLOCKED) &&
                          r->progress >= 0 && r->progress <= 100 ? r->progress : -1;
  copy_str(rec->app, sizeof rec->app, r->app);
  copy_str(rec->title, sizeof rec->title, r->title);
  copy_str(rec->msg, sizeof rec->msg, r->msg);
  if (needs_attention(r->state)) s->unseen = true;
  else refresh_unseen(s);
}

void status_end_of_program(StatusSet *s) {
  int kept = 0;
  for (int i = 0; i < s->count; i++)
    if (s->rec[i].state != ST_WORKING && s->rec[i].state != ST_BLOCKED)
      s->rec[kept++] = s->rec[i];
  s->count = kept;
  refresh_unseen(s);
}

void status_seen(StatusSet *s) { s->unseen = false; }

const StatusRecord *status_top(const StatusSet *s) {
  const StatusRecord *best = NULL;
  for (int i = 0; i < s->count; i++)
    if (!best || s->rec[i].state > best->state) best = &s->rec[i];
  return best;
}

const char *status_name(StatusState st) {
  static const char *names[] = { "", "idle", "done", "working", "error", "blocked" };
  return (unsigned)st < 6u ? names[st] : "";
}

void pane_meta_end(PaneMeta *m) {
  status_end_of_program(&m->status);
  m->progress = -1;
}
