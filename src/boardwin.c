/* boardwin.c - see boardwin.h. */
#include "boardwin.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "agents.h"
#include "app.h"
#include "board.h"
#include "boardcols.h"
#include "client.h"
#include "importer.h"
#include "mouse.h"
#include "render.h"

#define DRAG_PX 6

/* ------------------------------------------------------------------ the log */
static BoardTask tasks[BOARD_MAX];
static CardState state[BOARD_MAX];
static Columns cols;
static int ntasks = -2; /* -2 not read yet, -1 no log */
static ULONGLONG read_at, sweep_at;
static ULONGLONG log_sig; /* what the log file looked like at the last read: a change is noticed in 100 ms, not 1.5 s */
static bool guessed;      /* the cards show a move lb has not answered yet: no read replaces it until lb is done */
static int64_t now_s;

static int first[COL_N];
static int sel_col = COL_CAN, sel_k;
static int64_t sel_id;
static wchar_t detail[1100]; /* what the selected card's last checks said, shown in the drawer */
static int64_t detail_id;
static ULONGLONG detail_at = (ULONGLONG)-1;
static bool drawer_open, filtering;
static wchar_t filter[64];
static int nfilter;
static BoardGeom geom;

/* which agent a start uses (A cycles), and the box for a new idea (N) */
static Agents agents;
static int agent_i;
static bool adding;
static wchar_t title[161];
static int ntitle;

/* a press that may become a drag */
static bool pressed;
static int press_x, press_y;
static int64_t press_id; /* by id: a reload in the middle of a drag may reorder the array */
static bool dragging;
static int drag_x, drag_y, drag_col = -1, drag_tab = -1;
static BoardOp drag_op;
static const wchar_t *drag_why;
static bool drag_ok;
static int drag_insert = -1; /* a drop in the card's own column: the gap it would go to, or -1 */
static char reorder_args[4][24];
static int reorder_n;
static ULONGLONG click_at;
static int64_t click_id;

/* a release that asked first */
static BoardOp pending_op;
static int64_t pending_id;
static int pending_pane; /* the claim the question was about */
static wchar_t note[160];

/* starting by themselves: a task is tried once per run of Berth (a crashing agent is not started again in a loop; a person pressing R
 * on it, or starting it, makes it a new decision), one at a time until the last one has claimed its task */
static int64_t tried[64];
static int ntried;
static int64_t auto_pending_id;
static ULONGLONG auto_pending_at;
static int auto_failed; /* starts in a row that never claimed their task */
static bool auto_paused;
static int auto_last_setting;
static HANDLE auto_mutex; /* one window at a time picks: the others skip */

static void forget_tried(int64_t id) {
  for (int i = 0; i < ntried; i++)
    if (tried[i] == id) {
      memmove(tried + i, tried + i + 1, (size_t)(ntried - i - 1) * sizeof tried[0]);
      ntried--;
      break;
    }
  auto_paused = false; /* a person looked at the cards: try again */
  auto_failed = 0;
}

static HANDLE ed_proc, ed_out; /* `lb edit N --open` / `lb add --open`: an editor can stay open for hours, so it is not the lb above, which gives way after seconds */
static ULONGLONG ed_started;
static char ed_text[256];
static DWORD ed_len;
static HANDLE lb_proc, lb_out;
static ULONGLONG lb_started, lb_limit = 10000; /* ms: a move is quick, an import waits for gh or az */
static char lb_text[256]; /* what it has said so far */
static DWORD lb_len;

static bool log_path(char *out, size_t cap) {
  wchar_t w[MAX_PATH];
  DWORD n = GetEnvironmentVariableW(L"LB_DB", w, MAX_PATH);
  if (!n || n >= MAX_PATH) {
    wchar_t dir[MAX_PATH];
    n = GetEnvironmentVariableW(L"LOCALAPPDATA", dir, MAX_PATH);
    if (!n || n >= MAX_PATH || _snwprintf_s(w, MAX_PATH, _TRUNCATE, L"%ls\\Berth\\logbook.db", dir) < 0) return false;
  }
  return WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, w, -1, out, (int)cap, NULL, NULL) > 0;
}

static bool lb_path(wchar_t *exe, size_t cap) {
  DWORD n = GetModuleFileNameW(NULL, exe, (DWORD)cap);
  wchar_t *slash = n && n < cap ? wcsrchr(exe, L'\\') : NULL;
  if (!slash || (size_t)(slash + 8 - exe) > cap) return false;
  wcscpy_s(slash + 1, 8, L"lb.exe");
  return true;
}

/* The environment lb.exe gets: ours without BERTH_PANE and the others, so that it acts as a person (--force counts
 * only then) even if berth was started from one of its own panes. */
static wchar_t *person_env(void) {
  wchar_t *all = GetEnvironmentStringsW();
  if (!all) return NULL;
  size_t len = 0;
  while (all[len]) len += wcslen(all + len) + 1;
  wchar_t *out = calloc(len + 2, sizeof *out); /* zeroed: the double NUL at the end is already there */
  if (out) {
    size_t at = 0;
    for (const wchar_t *e = all; *e; e += wcslen(e) + 1) {
      if (!_wcsnicmp(e, L"BERTH_PANE=", 11) || !_wcsnicmp(e, L"BERTH_HOST=", 11) || !_wcsnicmp(e, L"BERTH_SESSION=", 14)) continue;
      size_t n = wcslen(e) + 1;
      memcpy(out + at, e, n * sizeof *out);
      at += n;
    }
  }
  FreeEnvironmentStringsW(all);
  return out;
}

/* Runs lb.exe with the arguments, alone: the window never waits for it. Its first line comes back through
 * tasks_tick. wait: false for the sweep, which says nothing. */
static bool run_lb(const wchar_t *args, bool wait, ULONGLONG limit_ms) {
  if (lb_proc) return false;
  wchar_t exe[MAX_PATH + 16], cmd[MAX_PATH + 800];
  if (!lb_path(exe, MAX_PATH + 16) || _snwprintf_s(cmd, _countof(cmd), _TRUNCATE, L"\"%ls\" %ls", exe, args) < 0) return false;
  SECURITY_ATTRIBUTES sa = { sizeof sa, NULL, TRUE };
  HANDLE rd = NULL, wr = NULL;
  STARTUPINFOW si = { .cb = sizeof si };
  if (wait) {
    if (!CreatePipe(&rd, &wr, &sa, 0)) return false;
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = si.hStdError = wr;
    si.hStdInput = INVALID_HANDLE_VALUE;
  }
  wchar_t *env = person_env();
  PROCESS_INFORMATION pi;
  bool ok = CreateProcessW(NULL, cmd, NULL, NULL, wait, CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT, env, NULL, &si, &pi) != 0;
  free(env);
  if (wr) CloseHandle(wr);
  if (!ok) {
    if (rd) CloseHandle(rd);
    return false;
  }
  CloseHandle(pi.hThread);
  if (wait) {
    lb_proc = pi.hProcess;
    lb_out = rd;
    lb_started = GetTickCount64();
    lb_limit = limit_ms;
    lb_len = 0;
  } else {
    CloseHandle(pi.hProcess);
  }
  return true;
}

/* The document in the person's editor (lb waits for it, then applies it); the board stays usable. Its first line comes back through tasks_tick. */
static bool run_editor(const wchar_t *args) {
  if (ed_proc) { app_toast(L"An editor is already open for a task"); return false; }
  wchar_t exe[MAX_PATH + 16], cmd[MAX_PATH + 200];
  if (!lb_path(exe, MAX_PATH + 16) || _snwprintf_s(cmd, _countof(cmd), _TRUNCATE, L"\"%ls\" %ls", exe, args) < 0) return false;
  SECURITY_ATTRIBUTES sa = { sizeof sa, NULL, TRUE };
  HANDLE rd = NULL, wr = NULL;
  if (!CreatePipe(&rd, &wr, &sa, 0)) return false;
  SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
  STARTUPINFOW si = { .cb = sizeof si, .dwFlags = STARTF_USESTDHANDLES, .hStdOutput = wr, .hStdError = wr, .hStdInput = INVALID_HANDLE_VALUE };
  wchar_t *env = person_env();
  PROCESS_INFORMATION pi;
  bool ok = CreateProcessW(NULL, cmd, NULL, NULL, TRUE, CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT, env, NULL, &si, &pi) != 0;
  free(env);
  CloseHandle(wr);
  if (!ok) { CloseHandle(rd); return false; }
  CloseHandle(pi.hThread);
  ed_proc = pi.hProcess;
  ed_out = rd;
  ed_started = GetTickCount64();
  ed_len = 0;
  return true;
}

static void rebuild(void) {
  char me[40] = "";
  const wchar_t *ws = client_session();
  if (ws) WideCharToMultiByte(CP_UTF8, 0, ws, -1, me, sizeof me, NULL, NULL);
  FILETIME ft; /* seconds since 1970, the log's clock */
  GetSystemTimeAsFileTime(&ft);
  now_s = (int64_t)((((uint64_t)ft.dwHighDateTime << 32 | ft.dwLowDateTime) - 116444736000000000ull) / 10000000ull);
  for (int i = 0; i < ntasks; i++) {
    const BoardTask *t = &tasks[i];
    bool here = t->claim_pane && !strcmp(t->session, me) && app_has_pane(t->claim_pane);
    state[i] = board_state(t, me, here, now_s);
  }
  board_split(tasks, state, ntasks > 0 ? ntasks : 0, filter, &cols);
  board_reselect(&cols, tasks, sel_id, &sel_col, &sel_k);
  for (int c = 0; c < COL_N; c++)
    if (first[c] > cols.col[c].n) first[c] = 0;
}

/* The size and time of the log and its write-ahead file, from the file itself (a directory entry can lag behind on NTFS). */
static ULONGLONG file_sig(const wchar_t *path) {
  HANDLE h = CreateFileW(path, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);
  if (h == INVALID_HANDLE_VALUE) return 0;
  BY_HANDLE_FILE_INFORMATION i;
  ULONGLONG sig = 0;
  /* an empty file counts as none: a read-only reader makes an empty -wal, and lb deletes it when it closes */
  if (GetFileInformationByHandle(h, &i) && (i.nFileSizeHigh || i.nFileSizeLow))
    sig = ((ULONGLONG)i.ftLastWriteTime.dwHighDateTime << 32 | i.ftLastWriteTime.dwLowDateTime) * 31 + ((ULONGLONG)i.nFileSizeHigh << 32 | i.nFileSizeLow);
  CloseHandle(h);
  return sig;
}

static ULONGLONG log_signature(void) {
  char db[1024];
  wchar_t w[1100];
  if (!log_path(db, sizeof db) || !MultiByteToWideChar(CP_UTF8, 0, db, -1, w, 1000)) return 0;
  ULONGLONG a = file_sig(w);
  wcscat_s(w, 1100, L"-wal");
  return a * 1000003 + file_sig(w);
}

/* Read again. Returns whether anything shown changed. */
static bool reload(void) {
  log_sig = log_signature();
  static BoardTask fresh[BOARD_MAX];
  char db[1024];
  int n = log_path(db, sizeof db) ? board_load(db, fresh, BOARD_MAX) : -1;
  read_at = GetTickCount64();
  bool same = n == ntasks && (n <= 0 || !memcmp(fresh, tasks, (size_t)n * sizeof *fresh));
  if (n > 0) memcpy(tasks, fresh, (size_t)n * sizeof *fresh);
  ntasks = n;
  /* A claim whose pane is gone is only released when lb runs (the board writes nothing of its own), so while the
   * board is open lb ls runs now and then. */
  bool shown = app.palette.open && app.palette.tasks;
  if (n >= 0 && (!sweep_at || read_at - sweep_at >= (shown ? 5000u : 30000u))) { /* closed (starting by themselves): less often, and never for a log that is not there */
    sweep_at = read_at;
    run_lb(L"ls", false, 0);
  }
  rebuild(); /* also moves time on: quiet claims turn idle, panes that closed stop being "here" */
  (void)same;
  return true;
}

static int index_of(int64_t id) {
  for (int i = 0; i < ntasks; i++)
    if (tasks[i].id == id) return i;
  return -1;
}

/* ------------------------------------------------------------------ agents */
static bool agents_path(wchar_t *out, size_t cap) {
  DWORD n = GetEnvironmentVariableW(L"LB_AGENTS", out, (DWORD)cap);
  if (n && n < cap) return true;
  n = GetEnvironmentVariableW(L"LB_DB", out, (DWORD)cap);
  if (!n || n >= cap) {
    wchar_t dir[MAX_PATH];
    n = GetEnvironmentVariableW(L"LOCALAPPDATA", dir, MAX_PATH);
    if (!n || n >= MAX_PATH) return false;
    return _snwprintf_s(out, cap, _TRUNCATE, L"%ls\\Berth\\agents.txt", dir) >= 0;
  }
  wchar_t *cut = wcsrchr(out, L'\\');
  if (!cut || (size_t)(cut - out) + 12 >= cap) return false;
  wcscpy_s(cut + 1, 11, L"agents.txt");
  return true;
}

static void load_agents(void) {
  static char text[AGENTS_FILE_MAX + 2];
  agents_defaults(&agents);
  wchar_t path[MAX_PATH];
  FILE *f = agents_path(path, MAX_PATH) ? _wfopen(path, L"rb") : NULL;
  if (f) {
    size_t n = fread(text, 1, sizeof text - 1, f);
    fclose(f);
    text[n] = 0;
    char why[160];
    int line = n > AGENTS_FILE_MAX ? 1 : agents_parse(text, &agents, why, sizeof why);
    if (n > AGENTS_FILE_MAX) snprintf(why, sizeof why, "the file is too big");
    if (line) {
      agents_defaults(&agents);
      app_toast(L"agents.txt, line %d: %hs. lb refuses to start anything until it is fixed", line, why);
    }
  }
  agent_i = 0;
  for (int i = 0; i < agents.n; i++)
    if (!strcmp(agents.a[i].name, agents.def)) agent_i = i;
}

/* ------------------------------------------------------------------ open and close */
void tasks_open(void) {
  mouse_end_drag();
  app.palette.open = true;
  app.palette.tasks = true;
  filtering = false;
  filter[0] = 0;
  nfilter = 0;
  drawer_open = false;
  pressed = dragging = false;
  pending_op = OP_NONE;
  adding = false;
  load_agents();
  note[0] = 0;
  memset(first, 0, sizeof first);
  sel_id = 0;
  ntasks = -2;
  sweep_at = 0;
  board_geom(&geom, app_pane_area(), (int)app.dpi, false);
  reload();
  rebuild();
  if (!cols.col[sel_col].n) board_step(&cols, &sel_col, &sel_k, 1, 0);
  if (cols.col[sel_col].n) sel_id = tasks[cols.col[sel_col].idx[sel_k]].id;
  app_redraw();
}

void tasks_close(void) {
  dragging = pressed = false;
  ReleaseCapture();
  app.palette.open = false;
  app.palette.tasks = false;
  app_redraw();
}

/* ------------------------------------------------------------------ doing things */
static const BoardTask *selected(CardState *st) {
  const ColList *c = &cols.col[sel_col];
  if (sel_k < 0 || sel_k >= c->n) return NULL;
  if (st) *st = state[c->idx[sel_k]];
  return &tasks[c->idx[sel_k]];
}

static void select_at(int col, int k) {
  sel_col = col;
  sel_k = k;
  const BoardTask *t = selected(NULL);
  if (t) sel_id = t->id;
  board_scroll_to(&geom, sel_k, cols.col[col].n, &first[col]);
}

static bool run_args(char a[4][24], int n) {
  if (!n) return false;
  wchar_t args[96] = L"";
  for (int i = 0; i < n; i++) {
    wchar_t w[24];
    MultiByteToWideChar(CP_UTF8, 0, a[i], -1, w, 24);
    wcscat_s(args, 96, i ? L" " : L"");
    wcscat_s(args, 96, w);
  }
  if (lb_proc) { app_toast(L"Still busy with the last move"); return false; }
  if (!run_lb(args, true, 10000)) {
    app_toast(L"Could not start lb.exe. Is it next to berth.exe?");
    return false;
  }
  return true;
}

/* A move shows at once: the cards are rearranged as lb will most likely leave them, and when lb has answered the log is read again,
 * which keeps the guess or, if lb refused, takes it back (its first line is in a toast). */
static void do_move(BoardOp op, int64_t id) {
  char a[4][24];
  if (run_args(a, board_op_args(op, id, a))) {
    board_apply_op(tasks, ntasks, id, op);
    guessed = true;
    rebuild();
  }
}

static void ask_release(const BoardTask *t) {
  pending_op = OP_RELEASE;
  pending_id = t->id;
  pending_pane = t->claim_pane;
  _snwprintf_s(note, 160, _TRUNCATE, L"Take #%lld back from pane %d? The agent there keeps running.    Enter yes    Esc no", (long long)t->id, t->claim_pane);
}

static void try_move(int ti, BoardCol to) {
  const wchar_t *why;
  BoardOp op = board_move(state[ti], to, &why);
  if (why) app_toast(L"%ls", why);
  if (op == OP_RELEASE) ask_release(&tasks[ti]);
  else if (op != OP_NONE) {
    if (op == OP_READY) forget_tried(tasks[ti].id); /* a new decision */
    do_move(op, tasks[ti].id);
  }
}

/* A new tab in the task's own folder, with the task's own agent if it names one that agents.txt has. */
static void start_task(int64_t id, bool background) {
  char db[1024], ag[AGENT_NAME] = "", dir[300] = "";
  if (!agents.n) load_agents(); /* the board may never have been opened in this run */
  if (log_path(db, sizeof db)) board_launch_info(db, id, ag, sizeof ag, dir, sizeof dir);
  /* the task's own agent; else, started by hand, the one picked with A; else none is named and lb run takes the default */
  const char *name = ag[0] && agents_find(&agents, ag) ? ag : !background && agents.n ? agents.a[agent_i].name : NULL;
  char label[120] = "";
  for (int i = 0; i < ntasks; i++)
    if (tasks[i].id == id) snprintf(label, sizeof label, "#%lld %s", (long long)id, tasks[i].title);
  app_start_task_dir(id, name, dir, label, background);
}

static void act_on(const BoardTask *t, CardState st) {
  switch (st) {
    case CS_HERE:
      tasks_close();
      app_focus_pane(t->claim_pane);
      break;
    case CS_CAN:
      tasks_close();
      forget_tried(t->id);
      start_task(t->id, false);
      break;
    case CS_ELSEWHERE: case CS_IDLE: app_toast(L"That task runs in window %hs, pane %d", t->session[0] ? t->session : "?", t->claim_pane); break;
    case CS_IDEA: app_toast(L"R makes it ready to start"); break;
    case CS_WAITING: app_toast(L"It waits for other tasks"); break;
    default: drawer_open = !drawer_open; break;
  }
}

/* One argument as CreateProcess wants it. */
static void quote_arg(wchar_t *out, size_t cap, const wchar_t *s) {
  size_t k = 0;
  if (k + 1 < cap) out[k++] = L'"';
  for (size_t i = 0;; i++) {
    size_t slashes = 0;
    while (s[i] == L'\\') { slashes++; i++; }
    if (!s[i]) {
      for (size_t j = 0; j < slashes * 2 && k + 1 < cap; j++) out[k++] = L'\\';
      break;
    }
    size_t n = s[i] == L'"' ? slashes * 2 + 1 : slashes;
    for (size_t j = 0; j < n && k + 1 < cap; j++) out[k++] = L'\\';
    if (k + 1 < cap) out[k++] = s[i];
  }
  if (k + 1 < cap) out[k++] = L'"';
  out[k] = 0;
}

/* Ctrl+V into the box: the first line of what is on the clipboard. */
static void paste_into_title(void) {
  if (!OpenClipboard(app.hwnd)) return;
  HANDLE h = GetClipboardData(CF_UNICODETEXT);
  const wchar_t *w = h ? GlobalLock(h) : NULL;
  if (w) {
    while (*w == L' ' || *w == L'\t' || *w == L'\r' || *w == L'\n') w++;
    for (; *w && *w != L'\r' && *w != L'\n' && ntitle < 160; w++) {
      if (*w < 0x20 || *w == 0x7F || (IS_LOW_SURROGATE(*w) && !(ntitle && IS_HIGH_SURROGATE(title[ntitle - 1])))) continue;
      title[ntitle++] = *w;
      title[ntitle] = 0;
      if (WideCharToMultiByte(CP_UTF8, 0, title, -1, NULL, 0, NULL, NULL) > 201) { title[--ntitle] = 0; break; }
    }
    if (ntitle && IS_HIGH_SURROGATE(title[ntitle - 1])) title[--ntitle] = 0;
    GlobalUnlock(h);
  }
  CloseClipboard();
}

static void add_idea(void) {
  int a = 0;
  while (a < ntitle && title[a] == L' ') a++;
  if (a == ntitle) { adding = false; return; } /* nothing typed */
  if (lb_proc) { app_toast(L"Still busy with the last move"); return; }
  wchar_t q[400], args[480];
  while (ntitle > a && title[ntitle - 1] == L' ') title[--ntitle] = 0;
  bool link = false; /* only what parses as an issue or work item is imported: any other text is a title */
  char utf8[300];
  if (!wcsncmp(title + a, L"https://", 8) && !wcschr(title + a, L' ') &&
      WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, title + a, -1, utf8, sizeof utf8, NULL, NULL) > 0) {
    Source src;
    const char *why;
    link = import_parse_url(utf8, &src, &why);
  }
  quote_arg(q, 400, title + a);
  _snwprintf_s(args, 480, _TRUNCATE, link ? L"import %ls" : L"add --title %ls", q);
  if (!run_lb(args, true, link ? 45000 : 10000)) app_toast(L"Could not start lb.exe. Is it next to berth.exe?");
  adding = false;
}

/* ------------------------------------------------------------------ keys */
bool tasks_key(const KeyPress *k) {
  bool ctrl = (k->mods & GHOSTTY_MODS_CTRL) != 0, shift = (k->mods & GHOSTTY_MODS_SHIFT) != 0;
  bool alt = (k->mods & GHOSTTY_MODS_ALT) != 0;
  CardState st = CS_DONE;
  const BoardTask *t = selected(&st);
  if (ctrl && shift && k->vk == 'K') {
    tasks_close();
    return true;
  }
  if (ctrl && shift && k->vk == 'P') {
    tasks_close();
    palette_open();
    return true;
  }
  if (adding && k->vk != VK_ESCAPE) { /* the box for a new idea takes every key */
    if (k->vk == VK_RETURN) add_idea();
    else if (ctrl && k->vk == 'V') paste_into_title();
    else if (k->vk == VK_BACK) {
      if (ntitle) ntitle--;
      if (ntitle && IS_LOW_SURROGATE(title[ntitle])) ntitle--;
      title[ntitle] = 0;
    } else if (ctrl == alt && k->ntext && k->text[0] >= 0x20 && k->text[0] != 0x7F) {
      for (int i = 0; i < k->ntext && ntitle < 160; i++) {
        title[ntitle++] = k->text[i];
        title[ntitle] = 0;
        if (WideCharToMultiByte(CP_UTF8, 0, title, -1, NULL, 0, NULL, NULL) > 201) { title[--ntitle] = 0; break; } /* lb: 200 bytes */
      }
      if (ntitle && IS_HIGH_SURROGATE(title[ntitle - 1])) ntitle--;
      title[ntitle] = 0;
    }
    app_redraw();
    return true;
  }
  if (k->vk == VK_ESCAPE) {
    if (adding) adding = false;
    else if (dragging || pressed) { tasks_cancel_drag(); ReleaseCapture(); }
    else if (pending_op) { pending_op = OP_NONE; note[0] = 0; }
    else if (filtering || nfilter) { filtering = false; nfilter = 0; filter[0] = 0; rebuild(); }
    else tasks_close();
    app_redraw();
    return true;
  }
  if (pending_op) {
    if (k->vk == VK_RETURN) {
      int at = index_of(pending_id);
      if (at < 0 || tasks[at].claim_pane != pending_pane) app_toast(L"It changed meanwhile. Look again");
      else do_move(pending_op, pending_id);
      pending_op = OP_NONE;
      note[0] = 0;
    }
    app_redraw();
    return true;
  }
  if (k->vk == VK_LEFT) { board_step(&cols, &sel_col, &sel_k, -1, 0); select_at(sel_col, sel_k); }
  else if (k->vk == VK_RIGHT) { board_step(&cols, &sel_col, &sel_k, 1, 0); select_at(sel_col, sel_k); }
  else if (k->vk == VK_UP) { board_step(&cols, &sel_col, &sel_k, 0, -1); select_at(sel_col, sel_k); }
  else if (k->vk == VK_DOWN) { board_step(&cols, &sel_col, &sel_k, 0, 1); select_at(sel_col, sel_k); }
  else if (k->vk == VK_RETURN) {
    if (filtering) filtering = false;
    else if (t) act_on(t, st);
  } else if (k->vk == VK_BACK && filtering) {
    if (nfilter) nfilter--;
    if (nfilter && IS_LOW_SURROGATE(filter[nfilter])) nfilter--;
    filter[nfilter] = 0;
    rebuild();
  } else if (ctrl == alt && k->ntext && k->text[0] >= 0x20 && k->text[0] != 0x7F) {
    if (filtering) {
      for (int i = 0; i < k->ntext && nfilter < 60; i++) filter[nfilter++] = k->text[i];
      if (nfilter && IS_HIGH_SURROGATE(filter[nfilter - 1])) nfilter--;
      filter[nfilter] = 0;
      rebuild();
    } else if (k->text[0] == L'/') {
      filtering = true;
    } else if (k->text[0] == L' ') {
      drawer_open = !drawer_open;
    } else if (t && (k->text[0] == L'r' || k->text[0] == L'R')) {
      try_move(cols.col[sel_col].idx[sel_k], COL_CAN);
    } else if (t && (k->text[0] == L'p' || k->text[0] == L'P')) {
      try_move(cols.col[sel_col].idx[sel_k], COL_IDEAS);
    } else if (t && (k->text[0] == L'e' || k->text[0] == L'E')) {
      wchar_t args[64];
      _snwprintf_s(args, _countof(args), _TRUNCATE, L"edit %lld --open", (long long)t->id);
      if (run_editor(args)) app_toast(L"Edit #%lld in your editor; save and close it to apply", (long long)t->id);
      else if (!ed_proc) app_toast(L"Could not start lb.exe. Is it next to berth.exe?");
    } else if (shift && (k->text[0] == L'n' || k->text[0] == L'N')) {
      if (run_editor(L"add --open")) app_toast(L"Write the new task in your editor; save and close it to add it");
      else if (!ed_proc) app_toast(L"Could not start lb.exe. Is it next to berth.exe?");
    } else if (k->text[0] == L'n' || k->text[0] == L'N') {
      adding = true;
      ntitle = 0;
      title[0] = 0;
    } else if (k->text[0] == L'a' || k->text[0] == L'A') {
      agent_i = (agent_i + 1) % agents.n;
      app_toast(L"Start with %hs", agents.a[agent_i].name);
    }
  }
  app_redraw();
  return true;
}

/* ------------------------------------------------------------------ mouse */
static void drag_target(int x, int y) {
  drag_x = x;
  drag_y = y;
  drag_tab = -1;
  drag_col = -1;
  drag_op = OP_NONE;
  drag_why = NULL;
  drag_ok = false;
  drag_insert = -1;
  reorder_n = 0;
  int ti = index_of(press_id);
  if (ti < 0) { tasks_cancel_drag(); ReleaseCapture(); return; } /* it is gone from the log */
  int tab = render_tab_at(x, y);
  if (tab >= 0) {
    drag_tab = tab;
    drag_ok = board_can_start_on_tab(state[ti]);
    if (!drag_ok) drag_why = L"Only a task that can start goes on a tab";
    return;
  }
  int c = board_col_at(&geom, x);
  if (c < 0 || y < geom.col[c].y || y >= geom.col[c].y + geom.col[c].h) return;
  drag_col = c;
  drag_op = board_move(state[ti], (BoardCol)c, &drag_why);
  drag_ok = drag_op != OP_NONE;
  if (drag_op == OP_NONE && !drag_why && board_reorderable((BoardCol)c)) { /* the same column: put it in order */
    /* Can start holds two groups (waiting cards sort after the others, and lb orders them apart): only the dragged card's own group
     * is the list, and the gap is kept inside it */
    static int64_t ids[BOARD_MAX];
    const ColList *cl = &cols.col[c];
    bool mine_waiting = state[ti] == CS_WAITING;
    int from = -1, n = 0, lo = -1, hi = -1, at = board_insert_at(&geom, &cols, first, c, y);
    for (int k = 0; k < cl->n; k++) {
      if ((state[cl->idx[k]] == CS_WAITING) != mine_waiting) continue;
      if (lo < 0) lo = k;
      hi = k;
      ids[n] = tasks[cl->idx[k]].id;
      if (ids[n] == press_id) from = n;
      n++;
    }
    if (from >= 0) {
      if (at < lo) at = lo; /* the gap, inside the group */
      if (at > hi + 1) at = hi + 1;
      int at_group = 0;
      for (int k = 0; k < at; k++)
        if ((state[cl->idx[k]] == CS_WAITING) == mine_waiting) at_group++;
      reorder_n = board_reorder_args(ids, n, from, at_group, reorder_args);
      if (reorder_n) {
        drag_insert = at;
        drag_ok = true;
      }
    }
  }
}

bool tasks_down(int x, int y, bool right) {
  if (x < geom.area.x || x >= geom.area.x + geom.area.w || y < geom.area.y || y >= geom.area.y + geom.area.h) {
    tasks_close();
    return false;
  }
  if (right || pending_op) return true;
  int col;
  int k = board_card_at(&geom, &cols, first, x, y, &col);
  if (k < 0) {
    pressed = false;
    return true;
  }
  select_at(col, k);
  pressed = true;
  press_x = x;
  press_y = y;
  press_id = tasks[cols.col[col].idx[k]].id;
  SetCapture(app.hwnd);
  app_redraw();
  return true;
}

void tasks_move(int x, int y) {
  if (!pressed) return;
  if (!dragging) {
    int dx = x - press_x, dy = y - press_y;
    if (dx * dx + dy * dy < DRAG_PX * DRAG_PX) return;
    dragging = true;
  }
  drag_target(x, y);
  app_redraw();
}

void tasks_cancel_drag(void) {
  dragging = pressed = false;
  app_redraw();
}

void tasks_up(int x, int y) {
  if (!pressed) return;
  int ti = index_of(press_id);
  bool was_drag = dragging;
  dragging = pressed = false;
  ReleaseCapture();
  if (ti < 0) return;
  if (was_drag) {
    pressed = true; /* drag_target reads the card it is about */
    drag_target(x, y);
    pressed = false;
    if (drag_tab >= 0 && drag_ok) {
      int64_t id = tasks[ti].id;
      int tab = drag_tab;
      tasks_close();
      app_start_task_in(tab, id, agents.a[agent_i].name);
    } else if (drag_col >= 0 && drag_insert >= 0 && reorder_n) {
      if (run_args(reorder_args, reorder_n)) {
        board_apply_reorder(tasks, ntasks, reorder_args, reorder_n);
        guessed = true;
        rebuild();
      }
    } else if (drag_col >= 0) {
      try_move(ti, (BoardCol)drag_col);
    }
  } else {
    ULONGLONG now = GetTickCount64();
    if (click_id == tasks[ti].id && now - click_at < GetDoubleClickTime()) {
      CardState st = state[ti];
      act_on(&tasks[ti], st);
      click_id = 0;
    } else {
      click_id = tasks[ti].id;
      click_at = now;
    }
  }
  app_redraw();
}

void tasks_wheel(int dir) {
  int c = board_col_at(&geom, app.hover.x);
  if (c < 0) c = sel_col;
  first[c] += dir;
  int most = cols.col[c].n - geom.visible;
  if (first[c] > most) first[c] = most;
  if (first[c] < 0) first[c] = 0;
  app_redraw();
}

/* ------------------------------------------------------------------ starting by themselves */
/* After a read of the log: if the setting is on and there is room, the first ready task that nothing waits for starts in a tab of its own,
 * in the background. One at a time: the next waits until this one has claimed its task (or 20 s have passed). */
static void autopick(void) {
  int setting = app.set.auto_pickup, limit = board_auto_limit(setting);
  if (setting != auto_last_setting) { /* turned on or changed: a fresh start */
    auto_last_setting = setting;
    auto_paused = false;
    auto_failed = 0;
  }
  if (!limit || ntasks <= 0 || auto_paused) return;
  if (!auto_mutex) { /* another window may be the one that picks */
    HANDLE h = CreateMutexW(NULL, FALSE, L"Local\\berth-autopick");
    if (!h) return;
    DWORD w = WaitForSingleObject(h, 0);
    if (w != WAIT_OBJECT_0 && w != WAIT_ABANDONED) { CloseHandle(h); return; }
    auto_mutex = h;
  }
  ULONGLONG now = GetTickCount64();
  if (auto_pending_id) {
    int i = index_of(auto_pending_id);
    if (i >= 0 && state[i] == CS_CAN) {
      if (now - auto_pending_at < 60000) return; /* it has not claimed yet */
      if (++auto_failed >= 3) { /* three in a row that never started: something is wrong, and a loop of tabs helps nobody */
        auto_paused = true;
        auto_pending_id = 0;
        app_toast(L"Auto pickup paused: 3 starts in a row did not claim a task. Check agents.txt, then press R on a card or switch it off and on");
        return;
      }
    } else auto_failed = 0;
    auto_pending_id = 0;
  }
  if (board_working(state, ntasks) >= limit) return;
  if (ntried == (int)(sizeof tried / sizeof tried[0])) { /* a full list is not made room in: it would start old failures again */
    auto_paused = true;
    app_toast(L"Auto pickup paused: it has tried %d tasks in this run. Press R on a card or switch it off and on", ntried);
    return;
  }
  int pick;
  if (!board_autopick(tasks, state, ntasks, tried, ntried, 1, &pick)) return;
  int64_t id = tasks[pick].id;
  tried[ntried++] = id;
  auto_pending_id = id;
  auto_pending_at = now;
  start_task(id, true);
  app_toast(L"Started #%lld on its own. Auto pickup is in the settings", (long long)id);
}

/* ------------------------------------------------------------------ time */
bool tasks_tick(void) {
  bool open = app.palette.open && app.palette.tasks;
  bool redraw = false;
  if (lb_proc) {
    DWORD avail = 0; /* drained as it comes, so a chatty lb never fills the pipe, and nothing here can block */
    while (lb_out && lb_len < sizeof lb_text - 1 && PeekNamedPipe(lb_out, NULL, 0, NULL, &avail, NULL) && avail) {
      DWORD got = 0;
      if (!ReadFile(lb_out, lb_text + lb_len, (DWORD)(sizeof lb_text - 1 - lb_len), &got, NULL) || !got) break;
      lb_len += got;
    }
    if (lb_len >= sizeof lb_text - 1 && lb_out) { /* the rest is of no use: stop reading, let it finish */
      CloseHandle(lb_out);
      lb_out = NULL;
    }
  }
  if (ed_proc) {
    DWORD avail = 0;
    while (ed_out && ed_len < sizeof ed_text - 1 && PeekNamedPipe(ed_out, NULL, 0, NULL, &avail, NULL) && avail) {
      DWORD got = 0;
      if (!ReadFile(ed_out, ed_text + ed_len, (DWORD)(sizeof ed_text - 1 - ed_len), &got, NULL) || !got) break;
      ed_len += got;
    }
    if (ed_len >= sizeof ed_text - 1 && ed_out) { CloseHandle(ed_out); ed_out = NULL; }
    if (GetTickCount64() - ed_started > 5 * 60 * 60 * 1000ull) TerminateProcess(ed_proc, 1);
    if (WaitForSingleObject(ed_proc, 0) == WAIT_OBJECT_0) {
      DWORD code = 0;
      GetExitCodeProcess(ed_proc, &code);
      char out[256];
      memcpy(out, ed_text, ed_len);
      out[ed_len] = 0;
      char *nl = strpbrk(out, "\r\n");
      if (nl) *nl = 0;
      CloseHandle(ed_proc);
      if (ed_out) CloseHandle(ed_out);
      ed_proc = ed_out = NULL;
      wchar_t w[256];
      if (MultiByteToWideChar(CP_UTF8, 0, out, -1, w, 256) <= 0) w[0] = 0; /* lb said nothing readable (C28199) */
      if (code) app_toast(L"%ls", w[0] ? w : L"The task was not saved (lb said nothing)");
      else if (w[0]) app_toast(L"%ls", w);
      if (open && !guessed) reload(); /* a move waiting for lb is not undone on the screen; the next tick reads it */
      redraw = true;
    }
  }
  if (lb_proc && GetTickCount64() - lb_started > lb_limit) TerminateProcess(lb_proc, 1); /* hung: the next tick reaps it */
  if (lb_proc && WaitForSingleObject(lb_proc, 0) == WAIT_OBJECT_0) {
    DWORD code = 0;
    GetExitCodeProcess(lb_proc, &code);
    char out[256];
    memcpy(out, lb_text, lb_len);
    out[lb_len] = 0;
    char *nl = strpbrk(out, "\r\n");
    if (nl) *nl = 0;
    CloseHandle(lb_proc);
    if (lb_out) CloseHandle(lb_out);
    lb_proc = lb_out = NULL;
    if (code && out[0]) {
      wchar_t w[256];
      MultiByteToWideChar(CP_UTF8, 0, out, -1, w, 256);
      app_toast(L"%ls", w);
    } else if (code) {
      app_toast(L"lb could not move it (exit %lu). Is lb.exe next to berth.exe?", (unsigned long)code);
    }
    guessed = false; /* lb has answered: what the log says now is the truth */
    if (open) {
      reload();
      redraw = true;
    }
  }
  /* the log file changing (an agent's `lb start`, a note, a move from another window) is seen within a tick; the clock still moves
   * the cards on (quiet claims turn idle) every few seconds */
  bool auto_on = board_auto_limit(app.set.auto_pickup) > 0; /* starting by themselves needs the log read even with the board closed */
  if ((open || auto_on) && !guessed && (log_signature() != log_sig || GetTickCount64() - read_at >= (open ? 5000u : 30000u))) redraw |= reload() && open;
  if (auto_on && !guessed) autopick();
  else if (auto_mutex && !auto_on) { ReleaseMutex(auto_mutex); CloseHandle(auto_mutex); auto_mutex = NULL; auto_pending_id = 0; }
  return redraw;
}

/* ------------------------------------------------------------------ view */
void tasks_view(BoardView *v, int width, int height) {
  Box area = app_pane_area();
  (void)width;
  (void)height;
  board_geom(&geom, area, (int)app.dpi, drawer_open);
  for (int c = 0; c < COL_N; c++) { /* a shorter list: no empty screen below its top */
    int most = cols.col[c].n - geom.visible;
    if (first[c] > most) first[c] = most > 0 ? most : 0;
  }
  if (!drawer_open || sel_col < 0 || sel_k >= cols.col[sel_col].n || !tasks[cols.col[sel_col].idx[sel_k]].check) detail[0] = 0, detail_at = (ULONGLONG)-1;
  else if (detail_id != sel_id || detail_at != read_at) { /* read again only for another card or a new reload */
    char db[1024], text[1024];
    detail_id = sel_id;
    detail_at = read_at;
    detail[0] = 0;
    if (log_path(db, sizeof db) && board_detail(db, sel_id, text, sizeof text))
      MultiByteToWideChar(CP_UTF8, 0, text, -1, detail, (int)(sizeof detail / sizeof *detail));
  }
  int dt = dragging ? index_of(press_id) : -1;
  wchar_t agent[AGENT_NAME];
  MultiByteToWideChar(CP_UTF8, 0, agents.a[agent_i].name, -1, agent, AGENT_NAME);
  *v = (BoardView){ .g = geom, .tasks = tasks, .state = state, .cols = &cols, .ntasks = ntasks, .sel_col = sel_col,
                    .sel_k = sel_k, .drawer = drawer_open, .filter = filter, .filtering = filtering, .now = now_s,
                    .note = note[0] ? note : NULL, .dragging = dt >= 0, .drag_task = dt, .drag_insert = drag_insert, .drag_x = drag_x,
                    .drag_y = drag_y, .drag_col = drag_col, .drag_tab = drag_tab, .drag_op = drag_op,
                    .drag_why = drag_why, .drag_ok = drag_ok, .adding = adding, .title = title, .detail = detail, .auto_n = board_auto_limit(app.set.auto_pickup) };
  wcscpy_s(v->agent, AGENT_NAME, agent);
  memcpy(v->first, first, sizeof first);
}
