/* palette.c - Ctrl+Shift+P: every command and every setting in one list.
 * Settings change live with Left/Right so you can look before deciding. */
#include "palette.h"
#include "app.h"
#include "board.h"
#include "client.h"
#include <stdio.h>
#include <string.h>

typedef struct { Action act; const wchar_t *name, *direct, *leader; } Command;

static const Command commands[] = {
  { ACT_DEMO_AGENT, L"Demo: fake coding agent in a split", NULL, NULL },
  { ACT_DEMO_TEXT, L"Demo: colors, styles and symbols", NULL, NULL },
  { ACT_FLIP_LAST, L"Flip last changed setting back and forth", L"Ctrl+Shift+B", NULL },
  { ACT_SAVE, L"Save settings", L"Ctrl+Shift+S", NULL },
  { ACT_RELOAD, L"Reload settings from file", NULL, NULL },
  { ACT_OPEN_CONFIG, L"Open settings file in Notepad", NULL, NULL },
  { ACT_RESET_SETTINGS, L"Reset all settings to defaults", NULL, NULL },
  { ACT_FIND, L"Search scrollback", L"Ctrl+Shift+F", L"leader /" },
  { ACT_COPY_MODE, L"Copy mode (select with the keyboard)", L"Ctrl+Shift+X", L"leader [" },
  { ACT_NEW_TAB, L"New tab", L"Ctrl+Shift+T", L"leader c" },
  { ACT_SPLIT_RIGHT, L"Split right", L"Ctrl+Shift+D", L"leader v" },
  { ACT_SPLIT_DOWN, L"Split down", L"Ctrl+Shift+E", L"leader s" },
  { ACT_CLOSE_PANE, L"Close pane", L"Ctrl+Shift+W", L"leader x" },
  { ACT_UNDO_CLOSE, L"Undo closing a pane (10 seconds)", L"Ctrl+Shift+U", L"leader u" },
  { ACT_ZOOM, L"Zoom pane", L"Ctrl+Shift+Z", L"leader z" },
  { ACT_RENAME_TAB, L"Rename tab", L"Ctrl+Shift+R", L"leader ," },
  { ACT_NEXT_TAB, L"Next tab", L"Ctrl+Tab", L"leader n" },
  { ACT_PREV_TAB, L"Previous tab", L"Ctrl+Shift+Tab", L"leader p" },
  { ACT_PROMPT_PREV, L"Scroll to the previous shell prompt", L"Ctrl+Shift+Up", L"leader {" },
  { ACT_PROMPT_NEXT, L"Scroll to the next shell prompt", L"Ctrl+Shift+Down", L"leader }" },
  { ACT_FOCUS_BACK, L"Back to the previous pane", L"Ctrl+Alt+Left", L"leader <" },
  { ACT_FOCUS_FORWARD, L"Forward to the next pane", L"Ctrl+Alt+Right", L"leader >" },
  { ACT_ATTENTION, L"Jump to pane that needs you", L"Ctrl+Shift+J", L"leader a" },
  { ACT_TASKS, L"Tasks: what is running where, and what can start", L"Ctrl+Shift+K", L"leader t" },
  { ACT_COPY, L"Copy", L"Ctrl+Shift+C", NULL },
  { ACT_PASTE, L"Paste", L"Ctrl+Shift+V", NULL },
  { ACT_FULLSCREEN, L"Full screen", L"F11", NULL },
  { ACT_FONT_BIGGER, L"Bigger font", L"Ctrl+=", NULL },
  { ACT_FONT_SMALLER, L"Smaller font", L"Ctrl+-", NULL },
  { ACT_FONT_RESET, L"Default font size", L"Ctrl+0", NULL },
  /* no shortcut: it cannot be undone */
  { ACT_QUIT_AND_END, L"Quit and end every program in this window", NULL, NULL },
};
#define NCOMMANDS ((int)(sizeof commands / sizeof commands[0]))

const wchar_t *palette_hint(Action a) {
  for (int i = 0; i < NCOMMANDS; i++) {
    if (commands[i].act != a) continue;
    if (app.set.keys != KEYS_DIRECT && commands[i].leader) return commands[i].leader;
    if (app.set.keys != KEYS_DIRECT && commands[i].direct &&
        (a == ACT_NEW_TAB || a == ACT_SPLIT_RIGHT || a == ACT_SPLIT_DOWN)) return L"";
    return commands[i].direct ? commands[i].direct : L"";
  }
  return L"";
}

/* One row: a preset, a command or a setting. */
typedef struct {
  int setting; /* index, or -1 */
  Action act;
  wchar_t name[96];
  wchar_t group[16];
  /* the task board: what the row says on the right, and what Enter does */
  wchar_t value[128];
  uint8_t tone;
  BoardDo todo;
  int64_t task;
  int pane;
} Item;

#define MAX_ITEMS 128
static Item items[MAX_ITEMS];
static int nitems;
static PaletteLayout at; /* where the panel was last drawn */

static bool matches(const Item *it) {
  if (!app.palette.qlen) return true;
  wchar_t hay[128];
  _snwprintf_s(hay, 128, _TRUNCATE, L"%ls %ls", it->group, it->name);
  CharLowerW(hay);
  /* every space-separated word must appear somewhere */
  wchar_t q[64];
  wcsncpy_s(q, 64, app.palette.query, _TRUNCATE);
  CharLowerW(q);
  wchar_t *ctx = NULL;
  for (wchar_t *w = wcstok_s(q, L" ", &ctx); w; w = wcstok_s(NULL, L" ", &ctx))
    if (!wcsstr(hay, w)) return false;
  return true;
}

static void add(int setting, Action act, const wchar_t *group, const wchar_t *name) {
  if (nitems >= MAX_ITEMS) return;
  Item *it = &items[nitems];
  memset(it, 0, sizeof *it); /* the board leaves its marks in a row it used */
  it->setting = setting;
  it->act = act;
  wcsncpy_s(it->group, 16, group, _TRUNCATE);
  wcsncpy_s(it->name, 96, name, _TRUNCATE);
  if (matches(it)) nitems++;
}

/* ------------------------------------------------------------------ the task board */
static BoardTask board_tasks[BOARD_MAX];
static int board_n = -2; /* -2 not read yet, -1 no log */
static ULONGLONG board_at;

static bool board_path(char *out, size_t cap) {
  wchar_t w[MAX_PATH];
  DWORD n = GetEnvironmentVariableW(L"LB_DB", w, MAX_PATH);
  if (!n || n >= MAX_PATH) {
    wchar_t dir[MAX_PATH];
    n = GetEnvironmentVariableW(L"LOCALAPPDATA", dir, MAX_PATH);
    if (!n || n >= MAX_PATH || _snwprintf_s(w, MAX_PATH, _TRUNCATE, L"%ls\\Berth\\logbook.db", dir) < 0) return false;
  }
  return WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, w, -1, out, (int)cap, NULL, NULL) > 0;
}

/* A claim whose pane is gone is only released when lb runs (the board writes nothing), so while the board is
 * open lb is started now and then to sweep. It runs on its own: the window never waits for it. */
static void board_sweep(void) {
  static ULONGLONG last;
  ULONGLONG now = GetTickCount64();
  if (last && now - last < 5000) return;
  last = now;
  wchar_t exe[MAX_PATH + 16];
  DWORD n = GetModuleFileNameW(NULL, exe, MAX_PATH);
  wchar_t *slash = n && n < MAX_PATH ? wcsrchr(exe, L'\\') : NULL;
  if (!slash) return;
  wcscpy_s(slash + 1, 8, L"lb.exe");
  wchar_t cmd[MAX_PATH + 24];
  if (_snwprintf_s(cmd, _countof(cmd), _TRUNCATE, L"\"%ls\" ls", exe) < 0) return;
  STARTUPINFOW si = { .cb = sizeof si };
  PROCESS_INFORMATION pi;
  if (CreateProcessW(NULL, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) {
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
  }
}

static void board_reload(void) {
  char db[1024];
  board_n = board_path(db, sizeof db) ? board_load(db, board_tasks, BOARD_MAX) : -1;
  board_at = GetTickCount64();
  board_sweep();
}

static void add_task_rows(void) {
  if (board_n == -2 || GetTickCount64() - board_at > 1500) board_reload();
  char session[40] = "";
  const wchar_t *ws = client_session();
  if (ws) WideCharToMultiByte(CP_UTF8, 0, ws, -1, session, sizeof session, NULL, NULL);
  FILETIME ft; /* seconds since 1970, the log's clock */
  GetSystemTimeAsFileTime(&ft);
  int64_t now = (int64_t)((((uint64_t)ft.dwHighDateTime << 32 | ft.dwLowDateTime) - 116444736000000000ull) / 10000000ull);
  for (int i = 0; i < board_n && nitems < MAX_ITEMS; i++) {
    const BoardTask *t = &board_tasks[i];
    BoardLine line;
    bool here = t->claim_pane && !strcmp(t->session, session) && app_has_pane(t->claim_pane);
    board_line(t, session, here, now, &line);
    Item *it = &items[nitems];
    memset(it, 0, sizeof *it);
    it->setting = -1;
    it->act = ACT_NONE;
    wcscpy_s(it->group, 16, line.group);
    wcscpy_s(it->name, 96, line.name);
    wcscpy_s(it->value, 128, line.value);
    it->tone = (uint8_t)(line.tone == TONE_ACCENT ? 1 : line.tone == TONE_GOOD ? 2 : 0);
    it->todo = line.act;
    it->task = t->id;
    it->pane = t->claim_pane;
    if (matches(it)) nitems++;
  }
  if (!nitems && !app.palette.qlen) {
    Item *it = &items[nitems++];
    memset(it, 0, sizeof *it);
    it->setting = -1;
    wcscpy_s(it->group, 16, L"Tasks");
    wcscpy_s(it->name, 96, board_n < 0 ? L"No task log yet: run lb add \"title\" --ready in a pane" : L"No tasks: lb add \"title\" --ready");
  }
}

static void build(void) {
  nitems = 0;
  if (app.palette.tasks) {
    add_task_rows();
    if (app.palette.sel >= nitems) app.palette.sel = nitems - 1;
    if (app.palette.sel < 0) app.palette.sel = 0;
    return;
  }
  if (app.palette.renaming) { /* one row that says what Enter will do */
    Item *it = &items[nitems++];
    memset(it, 0, sizeof *it);
    it->setting = -1;
    it->act = ACT_NONE;
    wcscpy_s(it->group, 16, L"Tab");
    wcscpy_s(it->name, 96, app.palette.qlen ? L"Enter: use this name" : L"Enter: follow the program's title");
    app.palette.sel = app.palette.top = 0;
    return;
  }
  for (int i = 0; i < settings_preset_count() && i < 8; i++) {
    wchar_t name[96];
    _snwprintf_s(name, 96, _TRUNCATE, L"Try preset: %hs", settings_preset_name(i));
    add(-1, (Action)(ACT_PRESET_1 + i), L"Presets", name);
  }
  for (int i = 0; i < settings_count(); i++) {
    const SettingDef *d = settings_def(i);
    wchar_t name[96], group[16];
    MultiByteToWideChar(CP_UTF8, 0, d->label, -1, name, 96);
    MultiByteToWideChar(CP_UTF8, 0, d->group, -1, group, 16);
    add(i, ACT_NONE, group, name);
  }
  for (int i = 0; i < NCOMMANDS; i++) add(-1, commands[i].act, L"Command", commands[i].name);
  if (app.palette.sel >= nitems) app.palette.sel = nitems - 1;
  if (app.palette.sel < 0) app.palette.sel = 0;
}

void palette_open(void) {
  app.palette.open = true;
  app.palette.tasks = false;
  app.palette.renaming = 0;
  app.palette.qlen = 0;
  app.palette.query[0] = 0;
  build();
  app_redraw();
}

void palette_open_tasks(void) {
  palette_open();
  app.palette.tasks = true;
  board_n = -2; /* read the log now */
  build();
}

void palette_rename(int pane, const wchar_t *now) {
  palette_open();
  app.palette.renaming = pane;
  wcsncpy_s(app.palette.query, 64, now, _TRUNCATE);
  app.palette.qlen = (int)wcslen(app.palette.query);
  build();
}

void palette_close(void) {
  app.palette.open = false;
  app_redraw();
}

static void move(int delta) {
  if (!nitems) return;
  app.palette.sel = (app.palette.sel + delta % nitems + nitems) % nitems;
}

static void activate(int dir) {
  if (app.palette.sel < 0 || app.palette.sel >= nitems) return;
  Item it = items[app.palette.sel];
  if (app.palette.tasks) {
    if (dir < 0) return; /* a right click is not a request to start or jump */
    if (it.todo == BOARD_JUMP) {
      palette_close();
      app_focus_pane(it.pane);
    } else if (it.todo == BOARD_START) {
      palette_close();
      app_start_task(it.task);
    }
    return;
  }
  if (app.palette.renaming) {
    palette_close();
    app_rename_tab(app.palette.renaming, app.palette.query);
    return;
  }
  if (it.setting >= 0) {
    app_change_setting(it.setting, dir);
    return;
  }
  bool stays = it.act >= ACT_PRESET_1 && it.act <= ACT_PRESET_LAST;
  stays = stays || it.act == ACT_FLIP_LAST || it.act == ACT_FONT_BIGGER || it.act == ACT_FONT_SMALLER;
  if (!stays) app.palette.open = false;
  action_run(it.act);
}

bool palette_key(const KeyPress *k) {
  bool ctrl = (k->mods & GHOSTTY_MODS_CTRL) != 0, shift = (k->mods & GHOSTTY_MODS_SHIFT) != 0;
  bool alt = (k->mods & GHOSTTY_MODS_ALT) != 0; /* AltGr arrives as Ctrl+Alt */
  if (ctrl && shift && k->vk == 'B') action_run(ACT_FLIP_LAST);
  else if (ctrl && shift && k->vk == 'S') action_run(ACT_SAVE);
  else if (ctrl && shift && k->vk == 'K' && !app.palette.tasks) palette_open_tasks();
  else if (k->vk == VK_ESCAPE || (ctrl && shift && (k->vk == 'P' || k->vk == 'K'))) palette_close();
  else if (k->vk == VK_UP) move(-1);
  else if (k->vk == VK_DOWN) move(1);
  else if (k->vk == VK_PRIOR) move(-at.visible < -app.palette.sel ? -at.visible : -app.palette.sel);
  else if (k->vk == VK_NEXT) move(at.visible < nitems - 1 - app.palette.sel ? at.visible : nitems - 1 - app.palette.sel);
  else if (k->vk == VK_LEFT) { if (app.palette.sel < nitems && items[app.palette.sel].setting >= 0) activate(-1); }
  else if (k->vk == VK_RIGHT) { if (app.palette.sel < nitems && items[app.palette.sel].setting >= 0) activate(1); }
  else if (k->vk == VK_RETURN) activate(1);
  else if (k->vk == VK_BACK) {
    if (app.palette.qlen) app.palette.qlen--;
    if (app.palette.qlen && IS_LOW_SURROGATE(app.palette.query[app.palette.qlen])) app.palette.qlen--;
    app.palette.query[app.palette.qlen] = 0;
    app.palette.sel = app.palette.top = 0;
    build();
  } else if (ctrl == alt && k->ntext && k->text[0] >= 0x20 && k->text[0] != 0x7F) {
    for (int i = 0; i < k->ntext && app.palette.qlen < 62; i++) app.palette.query[app.palette.qlen++] = k->text[i];
    if (app.palette.qlen && IS_HIGH_SURROGATE(app.palette.query[app.palette.qlen - 1])) app.palette.qlen--;
    app.palette.query[app.palette.qlen] = 0;
    app.palette.sel = app.palette.top = 0;
    build();
  }
  app_redraw();
  return true;
}

bool palette_click(int x, int y, bool right) {
  if (x < at.list.x || x >= at.list.x + at.list.w || y < at.list.y || y >= at.list.y + at.list.h) {
    palette_close();
    return true;
  }
  int row = app.palette.top + (y - at.list.y) / at.row_h;
  if (row < nitems) {
    app.palette.sel = row;
    activate(right ? -1 : 1);
  }
  app_redraw();
  return true;
}

void palette_wheel(int dir) {
  move(dir);
  app_redraw();
}

/* What the panel shows this frame. The list is rebuilt (settings may have
 * changed), and the scroll position follows the selection. */
void palette_view(PaletteView *v, int width, int height) {
  static PaletteRow rows[MAX_ITEMS];
  build();
  at = frame_palette_layout(&app.set, width, height, (int)app.dpi, nitems);
  if (app.palette.sel < app.palette.top) app.palette.top = app.palette.sel;
  if (app.palette.sel >= app.palette.top + at.visible) app.palette.top = app.palette.sel - at.visible + 1;
  if (app.palette.top > nitems - at.visible) app.palette.top = nitems - at.visible;
  if (app.palette.top < 0) app.palette.top = 0;

  int n = 0;
  for (; n < at.visible && app.palette.top + n < nitems; n++) {
    const Item *it = &items[app.palette.top + n];
    PaletteRow *row = &rows[n];
    row->setting = it->setting >= 0;
    wcscpy_s(row->group, 16, it->group);
    wcscpy_s(row->name, 96, it->name);
    row->value[0] = 0;
    row->tone = it->tone;
    if (app.palette.tasks) {
      wcsncpy_s(row->value, 128, it->value, _TRUNCATE);
    } else if (it->setting >= 0) {
      char value[96];
      settings_value_text(&app.set, it->setting, value, sizeof value);
      MultiByteToWideChar(CP_UTF8, 0, value, -1, row->value, 96);
    } else {
      wcsncpy_s(row->value, 128, palette_hint(it->act), _TRUNCATE);
    }
  }
  *v = (PaletteView){ .at = at, .query = app.palette.qlen ? app.palette.query : L"", .rows = rows, .nrows = n,
                      .selected = app.palette.sel - app.palette.top, .renaming = app.palette.renaming != 0,
                      .tasks = app.palette.tasks };
}
