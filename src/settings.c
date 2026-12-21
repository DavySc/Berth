#include "settings.h"
#include "theme.h"
#include <stdio.h>
#include <string.h>

#define LIST(name, ...) static const char *const name[] = { __VA_ARGS__ }
#define COUNT(a) ((int)(sizeof(a) / sizeof((a)[0])))

LIST(c_aa, "cleartype", "grayscale", "none");
LIST(c_bold, "bold-font", "bright-color", "both");
LIST(c_box, "builtin", "font");
LIST(c_chrome, "uniform", "shaded");
LIST(c_style, "soft", "flat");
LIST(c_line, "off", "on", "card");
LIST(c_titlebar, "match-theme", "dark", "system");
LIST(c_cursor, "block", "bar", "underline", "hollow");
LIST(c_onoff, "off", "on");
LIST(c_tabbar, "top", "bottom", "left");
LIST(c_single, "show", "hide");
LIST(c_label, "title", "number-title", "number");
LIST(c_divider, "line", "thick", "gap");
LIST(c_dim, "off", "subtle", "strong");
LIST(c_keys, "direct", "leader-ctrl-b", "leader-ctrl-a", "leader-ctrl-space");
LIST(c_rclick, "paste", "copy-or-paste", "menu");
LIST(c_pwarn, "when-unsafe", "never");
LIST(c_sbar, "when-scrolled", "always", "off");
LIST(c_shell, "pwsh", "powershell", "cmd", "wsl", "nu", "zap");
LIST(c_exit, "close-pane", "keep-open");
LIST(c_close, "keep-running", "end-programs");
LIST(c_scrollback, "1000", "10000", "100000", "off");
LIST(c_conpty, "bundled", "system");
LIST(c_newdir, "current-folder", "home");
LIST(c_sstyle, "dot", "glyph", "word");
LIST(c_swhere, "tab", "tab+border", "tab+statusbar", "everywhere");
LIST(c_flash, "on-blocked", "on-blocked+done", "off");
LIST(c_bell, "visual", "sound", "taskbar", "off");
LIST(c_clip, "deny", "allow");
LIST(c_control, "on", "off");
LIST(c_auto, "off", "1", "2", "3", "4", "6", "8"); /* agents at once; index = position, see auto_limit() */

#define MAX_FONTS 64
static const char *c_fonts[MAX_FONTS] = { "Consolas" };

#define CH(field, group, label, list, def) \
  { #field, group, label, list, COUNT(list), 0, 0, 0, def, offsetof(Settings, field) }
#define NUM(field, group, label, min, max, step, def) \
  { #field, group, label, NULL, 0, min, max, step, def, offsetof(Settings, field) }

static SettingDef defs[] = {
  { "theme", "Look", "Color theme", NULL, 0, 0, 0, 0, 0, offsetof(Settings, theme) },
  { "font", "Look", "Font", c_fonts, 1, 0, 0, 0, 0, offsetof(Settings, font) },
  NUM(font_size, "Look", "Font size (pt)", 6, 32, 1, 11),
  NUM(line_height, "Look", "Line height (%)", 90, 180, 5, 110),
  NUM(letter_spacing, "Look", "Letter spacing (px)", -2, 4, 1, 0),
  CH(antialias, "Look", "Text smoothing", c_aa, AA_CLEARTYPE),
  CH(bold_style, "Look", "Bold text shows as", c_bold, BOLD_FONT),
  CH(box_drawing, "Look", "Box-drawing characters", c_box, BOX_BUILTIN),
  NUM(padding, "Look", "Padding (px)", 0, 48, 2, 8),
  NUM(opacity, "Look", "Window opacity (%)", 50, 100, 5, 100),
  CH(titlebar, "Look", "Title bar", c_titlebar, TITLE_THEME),
  CH(chrome, "Look", "Tab and status bar color", c_chrome, CHROME_UNIFORM),
  CH(ui_style, "Look", "Tabs and panels", c_style, STYLE_SOFT),

  CH(cursor_style, "Cursor", "Cursor shape", c_cursor, CUR_BLOCK),
  CH(cursor_blink, "Cursor", "Cursor blink", c_onoff, 0),

  CH(tab_bar, "Layout", "Tab bar position", c_tabbar, TABS_TOP),
  CH(tab_single, "Layout", "Tab bar with one tab", c_single, SINGLE_SHOW),
  CH(tab_label, "Layout", "Tab label", c_label, LABEL_NUMBER_TITLE),
  CH(tab_line, "Layout", "Line between tabs and terminal", c_line, LINE_ON),
  CH(tab_close, "Layout", "Close button on tabs", c_onoff, 1),
  CH(divider, "Layout", "Split divider", c_divider, DIVIDER_LINE),
  CH(inactive_dim, "Layout", "Dim unfocused panes", c_dim, DIM_SUBTLE),
  CH(focus_border, "Layout", "Border on focused pane", c_onoff, 0),
  CH(status_bar, "Layout", "Status bar", c_onoff, 1),

  CH(keys, "Input", "Keybinding style", c_keys, KEYS_DIRECT),
  CH(vim_panes, "Input", "Ctrl+W then h j k l switches pane", c_onoff, 1),
  CH(copy_on_select, "Input", "Copy on select", c_onoff, 0),
  CH(right_click, "Input", "Right click", c_rclick, RCLICK_COPY_PASTE),
  CH(ctrl_c, "Input", "Ctrl+C copies a selection", c_onoff, 1),
  CH(plain_links, "Input", "Middle click opens addresses in text", c_onoff, 1),
  CH(ctrl_v, "Input", "Ctrl+V pastes", c_onoff, 1),
  CH(paste_warn, "Input", "Confirm risky paste", c_pwarn, PASTE_WARN_UNSAFE),
  NUM(scroll_lines, "Input", "Lines per wheel notch", 1, 15, 1, 3),
  CH(scrollbar, "Input", "Scrollbar", c_sbar, SCROLLBAR_AUTO),
  CH(focus_mouse, "Input", "Focus follows mouse", c_onoff, 0),
  CH(hide_mouse, "Input", "Hide pointer while typing", c_onoff, 1),
  CH(confirm_close, "Input", "Confirm ending busy programs", c_onoff, 1),

  CH(shell, "Shell", "Shell for new panes", c_shell, SHELL_ZAP),
  CH(on_exit, "Shell", "When the shell exits", c_exit, EXIT_CLOSE),
  CH(on_close, "Shell", "When the window closes", c_close, CLOSE_KEEP),
  CH(scrollback, "Shell", "Scrollback lines (new panes)", c_scrollback, 1),
  CH(conpty, "Shell", "Console host (new panes)", c_conpty, CONPTY_BUNDLED),
  CH(new_dir, "Shell", "New tabs and splits open in", c_newdir, NEWDIR_CURRENT),

  CH(status_style, "Agents", "Agent status looks like", c_sstyle, SSTYLE_DOT),
  CH(status_where, "Agents", "Agent status shows in", c_swhere, SWHERE_ALL),
  CH(flash, "Agents", "Flash taskbar", c_flash, FLASH_BLOCKED),
  CH(bell, "Agents", "Terminal bell", c_bell, BELL_VISUAL),
  CH(clipboard_write, "Agents", "Programs may set clipboard", c_clip, 0),
  CH(control, "Agents", "Other programs may read and drive panes (berthctl)", c_control, 0),
  CH(auto_pickup, "Agents", "Start ready tasks by themselves, agents at once", c_auto, 0),
};

int settings_count(void) { return COUNT(defs); }

static void init_theme_choices(void) {
  static const char *names[32];
  if (defs[0].nchoices) return;
  int n = theme_count() < 32 ? theme_count() : 32;
  for (int i = 0; i < n; i++) names[i] = theme_get(i)->name;
  defs[0].choices = names;
  defs[0].nchoices = n;
}

const SettingDef *settings_def(int i) {
  init_theme_choices();
  return i >= 0 && i < COUNT(defs) ? &defs[i] : NULL;
}

int settings_find(const char *key) {
  for (int i = 0; i < COUNT(defs); i++)
    if (strcmp(defs[i].key, key) == 0) return i;
  return -1;
}

void settings_set_fonts(const char *const *names, int count) {
  if (count < 1) return;
  if (count > MAX_FONTS) count = MAX_FONTS;
  for (int i = 0; i < count; i++) c_fonts[i] = names[i];
  defs[settings_find("font")].nchoices = count;
}

static int *field(Settings *s, const SettingDef *d) { return (int *)((char *)s + d->offset); }

void settings_defaults(Settings *s) {
  for (int i = 0; i < COUNT(defs); i++) *field(s, &defs[i]) = defs[i].def;
}

int settings_get(const Settings *s, int i) {
  const SettingDef *d = settings_def(i);
  return d ? *(const int *)((const char *)s + d->offset) : 0;
}

void settings_put(Settings *s, int i, int value) {
  const SettingDef *d = settings_def(i);
  if (!d) return;
  if (d->choices) {
    if (value < 0 || value >= d->nchoices) return;
  } else {
    if (value < d->min) value = d->min;
    if (value > d->max) value = d->max;
  }
  *field(s, d) = value;
}

void settings_step(Settings *s, int i, int dir) {
  const SettingDef *d = settings_def(i);
  if (!d) return;
  int v = settings_get(s, i);
  if (d->choices) settings_put(s, i, (v + (dir < 0 ? d->nchoices - 1 : 1)) % d->nchoices);
  else settings_put(s, i, v + (dir < 0 ? -d->step : d->step));
}

void settings_value_text(const Settings *s, int i, char *out, size_t cap) {
  const SettingDef *d = settings_def(i);
  if (!cap) return;
  out[0] = 0;
  if (!d) return;
  int v = settings_get(s, i);
  if (d->choices) {
    if (v >= 0 && v < d->nchoices) snprintf(out, cap, "%s", d->choices[v]);
  } else {
    snprintf(out, cap, "%d", v);
  }
}

bool settings_parse_value(Settings *s, int i, const char *text, size_t len) {
  const SettingDef *d = settings_def(i);
  if (!d || !len) return false;
  if (d->choices) {
    for (int c = 0; c < d->nchoices; c++)
      if (strlen(d->choices[c]) == len && memcmp(d->choices[c], text, len) == 0) {
        settings_put(s, i, c);
        return true;
      }
    return false;
  }
  size_t k = 0;
  int sign = 1;
  if (text[0] == '-') { sign = -1; k = 1; }
  if (k == len) return false;
  int v = 0;
  for (; k < len; k++) {
    if (text[k] < '0' || text[k] > '9') return false;
    v = v * 10 + (text[k] - '0');
    if (v > 1000000) return false; /* far outside every range; stops overflow */
  }
  settings_put(s, i, sign * v);
  return true;
}

static bool is_blank(char c) { return c == ' ' || c == '\t' || c == '\r'; }

int settings_parse(Settings *s, const char *text, size_t len) {
  int bad = 0;
  size_t pos = 0;
  if (len >= 3 && memcmp(text, "\xEF\xBB\xBF", 3) == 0) pos = 3; /* Notepad's BOM */
  while (pos < len) {
    size_t end = pos;
    while (end < len && text[end] != '\n') end++;
    size_t a = pos, b = end;
    pos = end + 1;
    while (a < b && is_blank(text[a])) a++;
    while (b > a && is_blank(text[b - 1])) b--;
    if (a == b || text[a] == '#') continue;
    size_t eq = a;
    while (eq < b && text[eq] != '=') eq++;
    if (eq == b) { bad++; continue; }
    size_t kend = eq, vstart = eq + 1;
    while (kend > a && is_blank(text[kend - 1])) kend--;
    while (vstart < b && is_blank(text[vstart])) vstart++;
    char key[48];
    if (kend - a >= sizeof key) { bad++; continue; }
    memcpy(key, text + a, kend - a);
    key[kend - a] = 0;
    int i = settings_find(key);
    if (i < 0 || !settings_parse_value(s, i, text + vstart, b - vstart)) bad++;
  }
  return bad;
}

size_t settings_format(const Settings *s, char *out, size_t cap) {
  size_t n = 0;
  const char *group = "";
  int w = snprintf(out, cap, "# berth preferences. Edit and save: a running berth reloads it.\n");
  if (w < 0 || (size_t)w >= cap) return 0;
  n = (size_t)w;
  for (int i = 0; i < COUNT(defs); i++) {
    const SettingDef *d = settings_def(i);
    char value[96];
    settings_value_text(s, i, value, sizeof value);
    if (strcmp(group, d->group) != 0) {
      group = d->group;
      w = snprintf(out + n, cap - n, "\n# %s\n", group);
      if (w < 0 || (size_t)w >= cap - n) return 0;
      n += (size_t)w;
    }
    if (d->choices && d->nchoices <= 8 && d->choices != c_fonts && i != 0) {
      w = snprintf(out + n, cap - n, "#   %s:", d->label);
      if (w < 0 || (size_t)w >= cap - n) return 0;
      n += (size_t)w;
      for (int c = 0; c < d->nchoices; c++) {
        w = snprintf(out + n, cap - n, " %s", d->choices[c]);
        if (w < 0 || (size_t)w >= cap - n) return 0;
        n += (size_t)w;
      }
      w = snprintf(out + n, cap - n, "\n");
      if (w < 0 || (size_t)w >= cap - n) return 0;
      n += (size_t)w;
    }
    w = snprintf(out + n, cap - n, "%s = %s\n", d->key, value);
    if (w < 0 || (size_t)w >= cap - n) return 0;
    n += (size_t)w;
  }
  return n;
}

/* ------------------------------------------------------------------ presets */
typedef struct { const char *key, *value; } Pair;

static const Pair p_quiet[] = {
  { "theme", "ghostty-ish" }, { "padding", "14" }, { "tab_single", "hide" }, { "status_bar", "off" },
  { "inactive_dim", "subtle" }, { "cursor_style", "block" }, { "cursor_blink", "on" },
  { "scrollbar", "off" }, { "divider", "line" }, { "keys", "direct" }, { "line_height", "110" },
  { NULL, NULL } };
static const Pair p_wt[] = {
  { "theme", "campbell" }, { "padding", "8" }, { "tab_single", "show" }, { "status_bar", "off" },
  { "inactive_dim", "off" }, { "focus_border", "on" }, { "cursor_style", "bar" }, { "cursor_blink", "on" },
  { "scrollbar", "always" }, { "right_click", "copy-or-paste" }, { "tab_label", "title" },
  { "keys", "direct" }, { "line_height", "100" }, { NULL, NULL } };
static const Pair p_tmux[] = {
  { "theme", "gruvbox-dark" }, { "padding", "2" }, { "tab_bar", "bottom" }, { "tab_label", "number-title" },
  { "status_bar", "on" }, { "keys", "leader-ctrl-b" }, { "copy_on_select", "on" }, { "divider", "line" },
  { "ui_style", "flat" },
  { "inactive_dim", "off" }, { "focus_border", "on" }, { "cursor_blink", "off" }, { "scrollbar", "off" },
  { "line_height", "100" }, { NULL, NULL } };
static const Pair p_agents[] = {
  { "theme", "tokyo-night" }, { "tab_bar", "left" }, { "tab_single", "show" }, { "status_bar", "on" },
  { "status_style", "word" }, { "status_where", "everywhere" }, { "flash", "on-blocked+done" },
  { "inactive_dim", "off" }, { "divider", "thick" }, { "on_exit", "keep-open" }, { NULL, NULL } };

static const struct { const char *name; const Pair *pairs; } presets[] = {
  { "Quiet (Ghostty-like)", p_quiet },
  { "Familiar (Windows Terminal-like)", p_wt },
  { "Multiplexer (tmux-like)", p_tmux },
  { "Agent dashboard", p_agents },
};

int settings_preset_count(void) { return COUNT(presets); }
const char *settings_preset_name(int i) { return i >= 0 && i < COUNT(presets) ? presets[i].name : ""; }

void settings_preset_apply(Settings *s, int i) {
  if (i < 0 || i >= COUNT(presets)) return;
  int font = s->font, size = s->font_size, shell = s->shell;
  settings_defaults(s);
  s->font = font;
  s->font_size = size;
  s->shell = shell;
  for (const Pair *p = presets[i].pairs; p->key; p++)
    settings_parse_value(s, settings_find(p->key), p->value, strlen(p->value));
}
