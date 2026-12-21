/* boardcols.c - see boardcols.h. */
#include "boardcols.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#define QUIET_SECS (30 * 60) /* a claim whose pane has been silent this long shows as idle */

BoardCol board_col_of(CardState s) {
  switch (s) {
    case CS_IDEA: return COL_IDEAS;
    case CS_CAN: case CS_WAITING: return COL_CAN;
    case CS_HERE: case CS_ELSEWHERE: case CS_IDLE: return COL_DOING;
    default: return COL_DONE;
  }
}

CardState board_state(const BoardTask *t, const char *my_session, bool pane_here, int64_t now) {
  if (!strcmp(t->status, "done")) return CS_DONE;
  if (!strcmp(t->status, "proposed")) return CS_IDEA;
  if (!strcmp(t->status, "ready")) return t->blockers ? CS_WAITING : CS_CAN;
  if (t->last_seen && now - t->last_seen >= QUIET_SECS) return CS_IDLE;
  return !strcmp(t->session, my_session) && pane_here ? CS_HERE : CS_ELSEWHERE;
}

static wchar_t lower(wchar_t c) { return c >= L'A' && c <= L'Z' ? (wchar_t)(c + 32) : c; }

static bool holds(const wchar_t *hay, const wchar_t *needle) {
  if (!*needle) return true;
  for (; *hay; hay++) {
    const wchar_t *h = hay, *n = needle;
    while (*h && *n && lower(*h) == lower(*n)) h++, n++;
    if (!*n) return true;
  }
  return false;
}

static void widen(const char *s, wchar_t *out, int cap) {
  int n = 0;
  for (const unsigned char *p = (const unsigned char *)s; *p && n < cap - 1;) { /* UTF-8 to UTF-16 */
    uint32_t cp = *p < 0x80 ? *p : (*p >> 5) == 6 ? *p & 31 : (*p >> 4) == 14 ? *p & 15 : *p & 7;
    int more = *p < 0x80 ? 0 : (*p >> 5) == 6 ? 1 : (*p >> 4) == 14 ? 2 : 3;
    p++;
    for (int i = 0; i < more && (*p & 0xC0) == 0x80; i++, p++) cp = cp << 6 | (*p & 63);
    if (cp >= 0x10000) {
      if (n + 2 >= cap) break;
      cp -= 0x10000;
      out[n++] = (wchar_t)(0xD800 + (cp >> 10));
      out[n++] = (wchar_t)(0xDC00 + (cp & 1023));
    } else {
      out[n++] = (wchar_t)cp;
    }
  }
  out[n] = 0;
}

void board_title(const BoardTask *t, wchar_t *out, int cap) {
  char name[260];
  snprintf(name, sizeof name, "#%lld %s", (long long)t->id, t->title);
  widen(name, out, cap);
}

void board_result(const BoardTask *t, wchar_t *out, int cap) { widen(t->result, out, cap); }

void board_split(const BoardTask *t, const CardState *state, int n, const wchar_t *filter, Columns *out) {
  memset(out, 0, sizeof *out);
  for (int i = 0; i < n && i < BOARD_MAX; i++) {
    if (filter && *filter) {
      wchar_t title[240];
      board_title(&t[i], title, 240);
      if (!holds(title, filter)) continue;
    }
    ColList *c = &out->col[board_col_of(state[i])];
    c->idx[c->n++] = i;
  }
}

static void ago(int64_t secs, wchar_t *out, int cap) {
  if (secs < 3600) _snwprintf(out, (size_t)cap, L"%dm", (int)(secs / 60));
  else if (secs < 86400) _snwprintf(out, (size_t)cap, L"%dh", (int)(secs / 3600));
  else _snwprintf(out, (size_t)cap, L"%dd", (int)(secs / 86400));
  out[cap - 1] = 0;
}

void board_sub(const BoardTask *t, CardState s, int64_t now, wchar_t *out, int cap) {
  wchar_t a[12] = L"";
  if (t->last_seen) ago(now - t->last_seen, a, 12);
  switch (s) {
    case CS_IDEA: wcsncpy(out, t->unseen ? L"new \x00B7 an idea from an import" : L"an idea", (size_t)cap); break;
    case CS_CAN: wcsncpy(out, L"ready to start", (size_t)cap); break;
    case CS_WAITING: _snwprintf(out, (size_t)cap, L"waits for %d other task%ls", t->blockers, t->blockers == 1 ? L"" : L"s"); break;
    case CS_HERE: _snwprintf(out, (size_t)cap, L"pane %d", t->claim_pane); break;
    case CS_IDLE: _snwprintf(out, (size_t)cap, L"pane %d \x00B7 quiet for %ls", t->claim_pane, a); break;
    case CS_ELSEWHERE: _snwprintf(out, (size_t)cap, L"window %hs, pane %d", t->session[0] ? t->session : "?", t->claim_pane); break;
    default:
      if (t->result[0]) { /* what it did, so a row of finished cards reads without opening each */
        wchar_t r[160];
        board_result(t, r, 160);
        _snwprintf(out, (size_t)cap, L"%ls", r);
      } else wcsncpy(out, L"finished", (size_t)cap);
      break;
  }
  out[cap - 1] = 0;
  if (t->check && s != CS_DONE) { /* how its checks last went */
    size_t used = wcslen(out);
    _snwprintf(out + used, (size_t)cap - used, t->check == 2 ? L" \x00B7 check failed" : L" \x00B7 checks passed");
    out[cap - 1] = 0;
  }
}

/* ------------------------------------------------------------------ moving */
BoardOp board_move(CardState s, BoardCol to, const wchar_t **why) {
  *why = NULL;
  BoardCol from = board_col_of(s);
  if (from == to) return OP_NONE;
  switch (s) {
    case CS_IDEA:
      if (to == COL_CAN) return OP_READY;
      break;
    case CS_CAN:
      if (to == COL_IDEAS) return OP_PROPOSE;
      break;
    case CS_WAITING:
      if (to == COL_IDEAS) return OP_PROPOSE;
      break;
    case CS_HERE: case CS_ELSEWHERE: case CS_IDLE:
      if (to == COL_CAN) return OP_RELEASE;
      if (to == COL_IDEAS) *why = L"Give it back first, then it can become an idea";
      else if (to == COL_DONE) *why = L"Finishing needs a result: the agent runs lb done";
      return OP_NONE;
    case CS_DONE:
      if (to == COL_CAN) return OP_REOPEN;
      *why = L"A finished task can only be reopened";
      return OP_NONE;
  }
  if (to == COL_DOING) *why = s == CS_CAN ? L"Start it in a pane: drop it on a tab" : s == CS_IDEA ? L"Make it ready first (R), then start it" : L"It waits for other tasks";
  else if (to == COL_DONE) *why = L"Finishing needs a result: the agent runs lb done";
  return OP_NONE;
}

int board_op_args(BoardOp op, int64_t id, char args[4][24]) {
  static const char *const verb[] = { "", "ready", "propose", "release", "reopen" };
  if (op == OP_NONE) return 0;
  snprintf(args[0], 24, "%s", verb[op]);
  snprintf(args[1], 24, "%lld", (long long)id);
  if (op == OP_RELEASE) { snprintf(args[2], 24, "--force"); return 3; }
  return 2;
}

bool board_can_start_on_tab(CardState s) { return s == CS_CAN; }

/* The group a task sorts in, as board_load's ORDER BY: doing, can start, waiting, ideas, finished. */
static int group_of(const BoardTask *t) {
  if (!strcmp(t->status, "doing")) return 0;
  if (!strcmp(t->status, "ready")) return t->blockers == 0 ? 1 : 2;
  if (!strcmp(t->status, "done")) return 4;
  return 3;
}

/* Takes element `from` out and puts it back so that it sits at index `to` of the array without it. */
static void move_element(BoardTask *t, int n, int from, int to) {
  BoardTask x = t[from];
  if (to > from) {
    for (int i = from; i < to; i++) t[i] = t[i + 1];
  } else {
    for (int i = from; i > to; i--) t[i] = t[i - 1];
  }
  t[to] = x;
  (void)n;
}

void board_apply_op(BoardTask *t, int n, int64_t id, BoardOp op) {
  int k = -1;
  for (int i = 0; i < n; i++)
    if (t[i].id == id) k = i;
  if (k < 0 || op == OP_NONE) return;
  BoardTask *x = &t[k];
  if (op == OP_READY || op == OP_REOPEN) snprintf(x->status, sizeof x->status, "ready");
  else if (op == OP_PROPOSE) snprintf(x->status, sizeof x->status, "proposed");
  else if (op == OP_RELEASE) {
    snprintf(x->status, sizeof x->status, "ready");
    x->session[0] = 0;
    x->claim_pane = 0;
    x->last_seen = 0;
  }
  if (op == OP_REOPEN) x->check = 0;
  /* where lb sorts it: its group, then priority (high first), then pos, then number. A move changes none of those, so the card goes
   * where it already belongs by them; the others keep their order. */
  BoardTask moved = *x;
  for (int i = k; i < n - 1; i++) t[i] = t[i + 1]; /* out */
  n--;
  int at = 0;
  while (at < n) {
    const BoardTask *o = &t[at];
    int go = group_of(o), gm = group_of(&moved);
    if (go > gm || (go == gm && (o->prio < moved.prio || (o->prio == moved.prio && (o->pos > moved.pos || (o->pos == moved.pos && o->id > moved.id)))))) break;
    at++;
  }
  for (int i = n; i > at; i--) t[i] = t[i - 1]; /* in (the array has room for the one taken out) */
  t[at] = moved;
}

void board_apply_reorder(BoardTask *t, int n, char args[4][24], int nargs) {
  if (nargs < 3 || strcmp(args[0], "move")) return;
  int64_t id = atoll(args[1]);
  int k = -1;
  for (int i = 0; i < n; i++)
    if (t[i].id == id) k = i;
  if (k < 0) return;
  int g = group_of(&t[k]), first = -1, last = -1;
  for (int i = 0; i < n; i++)
    if (i != k && group_of(&t[i]) == g) {
      if (first < 0) first = i;
      last = i;
    }
  if (first < 0) return;
  int to; /* index in the array without the card */
  if (!strcmp(args[2], "--top")) to = first > k ? first - 1 : first;
  else if (!strcmp(args[2], "--bottom")) to = last > k ? last : last + 1;
  else if (!strcmp(args[2], "--before") && nargs == 4) {
    int m = -1;
    for (int i = 0; i < n; i++)
      if (t[i].id == atoll(args[3])) m = i;
    if (m < 0 || group_of(&t[m]) != g) return; /* lb would refuse it: leave the picture alone */
    to = m > k ? m - 1 : m;
  } else return;
  move_element(t, n, k, to);
}

bool board_reorderable(BoardCol col) { return col == COL_IDEAS || col == COL_CAN || col == COL_DOING; }

int board_reorder_args(const int64_t *ids, int n, int from, int at, char args[4][24]) {
  if (n < 2 || from < 0 || from >= n) return 0;
  if (at < 0) at = 0;
  if (at > n) at = n;
  if (at == from || at == from + 1) return 0; /* the gap right before or right after the card: nowhere to go */
  int k = at > from ? at - 1 : at; /* where it lands among the others: index into the list without it */
  snprintf(args[0], 24, "move");
  snprintf(args[1], 24, "%lld", (long long)ids[from]);
  if (k == 0) {
    snprintf(args[2], 24, "--top");
    return 3;
  }
  if (k == n - 1) {
    snprintf(args[2], 24, "--bottom");
    return 3;
  }
  snprintf(args[2], 24, "--before");
  snprintf(args[3], 24, "%lld", (long long)ids[at]); /* the card that stays in front of the drop point */
  return 4;
}

/* ------------------------------------------------------------------ keys */
void board_step(const Columns *c, int *col, int *k, int dx, int dy) {
  if (dx) {
    for (int step = 1; step < COL_N; step++) {
      int to = *col + dx * step;
      if (to < 0 || to >= COL_N) return;
      if (c->col[to].n) {
        *col = to;
        if (*k >= c->col[to].n) *k = c->col[to].n - 1;
        return;
      }
    }
    return;
  }
  int n = c->col[*col].n;
  if (!n) { *k = 0; return; }
  *k += dy;
  if (*k < 0) *k = 0;
  if (*k >= n) *k = n - 1;
}

void board_reselect(const Columns *c, const BoardTask *t, int64_t id, int *col, int *k) {
  for (int cc = 0; cc < COL_N; cc++)
    for (int i = 0; i < c->col[cc].n; i++)
      if (t[c->col[cc].idx[i]].id == id) { *col = cc; *k = i; return; }
  if (*col < 0 || *col >= COL_N) *col = COL_CAN;
  if (!c->col[*col].n) { /* the nearest column with cards */
    for (int d = 1; d < COL_N; d++) {
      int a = *col - d, b = *col + d;
      if (a >= 0 && c->col[a].n) { *col = a; break; }
      if (b < COL_N && c->col[b].n) { *col = b; break; }
    }
  }
  int n = c->col[*col].n;
  if (*k >= n) *k = n ? n - 1 : 0;
  if (*k < 0) *k = 0;
}

/* ------------------------------------------------------------------ where */
static int px(int v, int dpi) { return (v * dpi + 48) / 96; }

void board_geom(BoardGeom *g, Box area, int dpi, bool drawer) {
  memset(g, 0, sizeof *g);
  g->area = area;
  g->pad = px(16, dpi);
  g->gap = px(8, dpi);
  g->card_h = px(54, dpi);
  g->head_h = px(34, dpi);
  g->header = (Box){ area.x + g->pad, area.y + g->pad / 2, area.w - 2 * g->pad, px(34, dpi) };
  g->footer = (Box){ area.x + g->pad, area.y + area.h - px(30, dpi), area.w - 2 * g->pad, px(26, dpi) };
  int top = g->header.y + g->header.h + g->pad / 2;
  int bottom = g->footer.y - g->pad / 2;
  int right = area.x + area.w - g->pad;
  if (drawer) {
    int w = px(300, dpi);
    if (w > area.w / 2) w = area.w / 2;
    g->drawer = (Box){ right - w, top, w, bottom - top };
    right = g->drawer.x - g->pad / 2;
  }
  int cw = (right - (area.x + g->pad) - (COL_N - 1) * g->gap) / COL_N;
  if (cw < 1) cw = 1;
  for (int i = 0; i < COL_N; i++) g->col[i] = (Box){ area.x + g->pad + i * (cw + g->gap), top, cw, bottom - top > 1 ? bottom - top : 1 };
  g->visible = (g->col[0].h - g->head_h - g->gap) / (g->card_h + g->gap);
  if (g->visible < 1) g->visible = 1;
}

Box board_card_box(const BoardGeom *g, int col, int k, int first) {
  const Box *c = &g->col[col];
  int inset = g->gap;
  return (Box){ c->x + inset, c->y + g->head_h + (k - first) * (g->card_h + g->gap), c->w - 2 * inset, g->card_h };
}

int board_insert_at(const BoardGeom *g, const Columns *c, const int first[COL_N], int col, int y) {
  int n = c->col[col].n, at = 0;
  for (int k = 0; k < n; k++) {
    if (k < first[col]) { at++; continue; } /* scrolled out above: before the pointer */
    Box b = board_card_box(g, col, k, first[col]);
    if (y > b.y + b.h / 2) at++;
    else break;
  }
  return at;
}

int board_col_at(const BoardGeom *g, int x) {
  for (int i = 0; i < COL_N; i++)
    if (x >= g->col[i].x && x < g->col[i].x + g->col[i].w) return i;
  return -1;
}

int board_card_at(const BoardGeom *g, const Columns *c, const int first[COL_N], int x, int y, int *col) {
  *col = board_col_at(g, x);
  if (*col < 0 || y < g->col[*col].y || y >= g->col[*col].y + g->col[*col].h) { *col = -1; return -1; }
  for (int k = first[*col]; k < c->col[*col].n && k < first[*col] + g->visible; k++) {
    Box b = board_card_box(g, *col, k, first[*col]);
    if (y >= b.y && y < b.y + b.h) return k;
  }
  return -1;
}

void board_scroll_to(const BoardGeom *g, int k, int n, int *first) {
  if (k < *first) *first = k;
  if (k >= *first + g->visible) *first = k - g->visible + 1;
  if (*first > n - g->visible) *first = n - g->visible;
  if (*first < 0) *first = 0;
}

/* ------------------------------------------------------------------ starting by themselves */
int board_working(const CardState *state, int n) {
  int w = 0;
  for (int i = 0; i < n; i++)
    if (state[i] == CS_HERE || state[i] == CS_ELSEWHERE || state[i] == CS_IDLE) w++;
  return w;
}

int board_autopick(const BoardTask *t, const CardState *state, int n, const int64_t *tried, int ntried, int max, int *out) {
  int got = 0;
  for (int i = 0; i < n && got < max; i++) {
    if (state[i] != CS_CAN || t[i].blockers || t[i].unseen || t[i].claim_pane) continue;
    bool seen_before = false;
    for (int k = 0; k < ntried; k++)
      if (tried[k] == t[i].id) seen_before = true;
    if (!seen_before) out[got++] = i;
  }
  return got;
}

int board_auto_limit(int choice) {
  static const int limits[] = { 0, 1, 2, 3, 4, 6, 8 };
  return choice > 0 && choice < (int)(sizeof limits / sizeof limits[0]) ? limits[choice] : 0;
}
