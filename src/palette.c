/* palette.c - Ctrl+Shift+P: every command and every setting in one list.
 * Settings change live with Left/Right so you can look before deciding. */
#include "palette.h"
#include "app.h"
#include "render.h"
#include "theme.h"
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
  { ACT_ZOOM, L"Zoom pane", L"Ctrl+Shift+Z", L"leader z" },
  { ACT_NEXT_TAB, L"Next tab", L"Ctrl+Tab", L"leader n" },
  { ACT_PREV_TAB, L"Previous tab", L"Ctrl+Shift+Tab", L"leader p" },
  { ACT_ATTENTION, L"Jump to pane that needs you", L"Ctrl+Shift+J", L"leader a" },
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
} Item;

#define MAX_ITEMS 128
static Item items[MAX_ITEMS];
static int nitems;
static Box list_box;
static int row_height = 24, visible_rows = 1;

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
  it->setting = setting;
  it->act = act;
  wcsncpy_s(it->group, 16, group, _TRUNCATE);
  wcsncpy_s(it->name, 96, name, _TRUNCATE);
  if (matches(it)) nitems++;
}

static void build(void) {
  nitems = 0;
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
  app.palette.qlen = 0;
  app.palette.query[0] = 0;
  build();
  app_redraw();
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
  else if (k->vk == VK_ESCAPE || (ctrl && shift && k->vk == 'P')) palette_close();
  else if (k->vk == VK_UP) move(-1);
  else if (k->vk == VK_DOWN) move(1);
  else if (k->vk == VK_PRIOR) move(-visible_rows < -app.palette.sel ? -visible_rows : -app.palette.sel);
  else if (k->vk == VK_NEXT) move(visible_rows < nitems - 1 - app.palette.sel ? visible_rows : nitems - 1 - app.palette.sel);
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
  if (x < list_box.x || x >= list_box.x + list_box.w || y < list_box.y || y >= list_box.y + list_box.h) {
    palette_close();
    return true;
  }
  int row = app.palette.top + (y - list_box.y) / row_height;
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

static COLORREF cref(uint32_t c) { return RGB((c >> 16) & 255, (c >> 8) & 255, c & 255); }
static COLORREF mix(COLORREF a, COLORREF b, int t) {
  return RGB((GetRValue(a) * (100 - t) + GetRValue(b) * t) / 100,
             (GetGValue(a) * (100 - t) + GetGValue(b) * t) / 100,
             (GetBValue(a) * (100 - t) + GetBValue(b) * t) / 100);
}
static void text(int x, int y, int w, int h, const wchar_t *s, COLORREF c, Align align) {
  draw_label((Box){ x, y, w, h }, s, false, c, align);
}

void palette_paint(int w, int h, int row_h) {
  build();
  const Theme *th = theme_get(app.set.theme);
  COLORREF bg = cref(th->bg), fg = cref(th->fg);
  COLORREF panel = mix(bg, fg, 9), muted = mix(fg, bg, 40), accent = cref(th->accent);
  int pad = app_scale(10);
  row_height = row_h > 0 ? row_h : 24;

  /* docked to the right, so the terminal stays visible while you try things */
  bool soft = app.set.ui_style == STYLE_SOFT;
  if (soft) panel = mix(bg, fg, 6);
  int width = app_scale(460);
  if (width > w - 2 * pad) width = w - 2 * pad;
  int x = w - width - pad, y = app_scale(soft ? 46 : 40);
  int header = row_height + pad, footer = row_height + (soft ? app_scale(4) : 0);
  visible_rows = (h - y - pad - header - footer) / row_height;
  if (visible_rows < 1) visible_rows = 1;
  if (visible_rows > nitems && nitems) visible_rows = nitems;
  int height = header + visible_rows * row_height + footer;

  if (app.palette.sel < app.palette.top) app.palette.top = app.palette.sel;
  if (app.palette.sel >= app.palette.top + visible_rows) app.palette.top = app.palette.sel - visible_rows + 1;
  if (app.palette.top > nitems - visible_rows) app.palette.top = nitems - visible_rows;
  if (app.palette.top < 0) app.palette.top = 0;

  Box frame = { x - 1, y - 1, width + 2, height + 2 };
  if (soft) {
    draw_shadow(frame, app_scale(12), app_scale(24), bg);
    draw_panel(frame, app_scale(12), panel, mix(bg, fg, 20));
  } else {
    draw_fill(frame.x, frame.y, frame.w, frame.h, mix(bg, accent, 55));
    draw_fill(x, y, width, height, panel);
  }
  wchar_t query[96];
  _snwprintf_s(query, 96, _TRUNCATE, L"%ls\x2502", app.palette.qlen ? app.palette.query : L"");
  text(x + pad, y + pad / 2, width - 2 * pad, row_height, query, fg, ALIGN_LEFT);
  if (!app.palette.qlen) text(x + pad * 2, y + pad / 2, width - 3 * pad, row_height, L"type to filter", muted, ALIGN_LEFT);
  draw_fill(x, y + header - 1, width, 1, mix(bg, fg, soft ? 14 : 20));

  list_box = (Box){ x, y + header, width, visible_rows * row_height };
  for (int i = 0; i < visible_rows && app.palette.top + i < nitems; i++) {
    const Item *it = &items[app.palette.top + i];
    int ry = list_box.y + i * row_height;
    bool selected = app.palette.top + i == app.palette.sel;
    COLORREF under = panel;
    if (selected && soft) {
      under = mix(panel, fg, 10);
      draw_round((Box){ x + app_scale(5), ry + app_scale(1), width - app_scale(10), row_height - app_scale(2) },
                 app_scale(7), under);
    } else if (selected) {
      draw_fill(x, ry, width, row_height, mix(panel, accent, 22));
      draw_fill(x, ry, app_scale(3), row_height, accent);
    }
    wchar_t value[128] = L"";
    if (it->setting >= 0) {
      char v[96];
      wchar_t wv[96];
      settings_value_text(&app.set, it->setting, v, sizeof v);
      MultiByteToWideChar(CP_UTF8, 0, v, -1, wv, 96);
      if (selected) _snwprintf_s(value, 128, _TRUNCATE, L"\x25C2  %ls  \x25B8", wv);
      else wcsncpy_s(value, 128, wv, _TRUNCATE);
    } else {
      wcsncpy_s(value, 128, palette_hint(it->act), _TRUNCATE);
    }
    text(x + pad, ry, app_scale(66), row_height, it->group, muted, ALIGN_LEFT);
    int name_x = x + pad + app_scale(72);
    text(name_x, ry, width - (name_x - x) - (value[0] ? app_scale(140) : pad), row_height, it->name, fg, ALIGN_LEFT);
    if (soft && it->setting < 0 && value[0])
      draw_keycap(x + width - pad, ry + row_height / 2, value, under, fg);
    else
      text(x + width - app_scale(140), ry, app_scale(140) - pad, row_height, value,
           it->setting >= 0 ? accent : muted, ALIGN_RIGHT);
  }
  text(x + pad, y + height - footer, width - 2 * pad, footer,
       L"\x2191\x2193 pick    \x2190\x2192 change    Ctrl+Shift+B flip    Ctrl+Shift+S save    Esc close", muted, ALIGN_LEFT);
}
