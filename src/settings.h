/* settings.h - every preference the prototype lets you try. Pure C, unit tested.
 *
 * One table drives everything: the in-app palette, the config file and the
 * defaults. To add a preference: add a field to Settings and a row to the table
 * in settings.c, then read the field wherever it matters.
 *
 * Thread: any, but the tables are not constant: init_theme_choices and
 * settings_set_fonts fill them in on first use, so two threads making a first
 * call at once would race.  Locks: none.  Owns: nothing. */
#ifndef BERTH_SETTINGS_H
#define BERTH_SETTINGS_H

#include <stdbool.h>
#include <stddef.h>

typedef struct {
  /* look */
  int theme, font, font_size, line_height, letter_spacing, antialias, bold_style, box_drawing;
  int padding, opacity, titlebar, chrome, ui_style;
  /* cursor */
  int cursor_style, cursor_blink;
  /* layout */
  int tab_bar, tab_single, tab_label, tab_line, tab_close, divider, inactive_dim, focus_border, status_bar;
  /* input */
  int keys, vim_panes, copy_on_select, right_click, ctrl_c, ctrl_v, paste_warn, scroll_lines;
  int scrollbar, focus_mouse, hide_mouse, confirm_close;
  /* shell */
  int shell, on_exit, on_close, scrollback, conpty, new_dir, plain_links;
  /* agents and notifications */
  int status_style, status_where, flash, bell, clipboard_write, control, auto_pickup;
} Settings;

/* Indexes into the choice lists; keep in step with settings.c. */
enum { AA_CLEARTYPE, AA_GRAYSCALE, AA_NONE };
enum { CONPTY_BUNDLED, CONPTY_SYSTEM };
enum { NEWDIR_CURRENT, NEWDIR_HOME };
enum { BOLD_FONT, BOLD_BRIGHT, BOLD_BOTH };
enum { BOX_BUILTIN, BOX_FONT };
enum { TITLE_THEME, TITLE_DARK, TITLE_SYSTEM };
enum { CHROME_UNIFORM, CHROME_SHADED };
enum { STYLE_SOFT, STYLE_FLAT };
enum { CUR_BLOCK, CUR_BAR, CUR_UNDERLINE, CUR_HOLLOW };
enum { TABS_TOP, TABS_BOTTOM, TABS_LEFT };
enum { SINGLE_SHOW, SINGLE_HIDE };
enum { LINE_OFF, LINE_ON, LINE_CARD };
enum { LABEL_TITLE, LABEL_NUMBER_TITLE, LABEL_NUMBER };
enum { DIVIDER_LINE, DIVIDER_THICK, DIVIDER_GAP };
enum { DIM_OFF, DIM_SUBTLE, DIM_STRONG };
enum { KEYS_DIRECT, KEYS_LEADER_B, KEYS_LEADER_A, KEYS_LEADER_SPACE };
enum { RCLICK_PASTE, RCLICK_COPY_PASTE, RCLICK_MENU };
enum { PASTE_WARN_UNSAFE, PASTE_WARN_NEVER };
enum { SCROLLBAR_AUTO, SCROLLBAR_ALWAYS, SCROLLBAR_OFF };
enum { SHELL_PWSH, SHELL_POWERSHELL, SHELL_CMD, SHELL_WSL, SHELL_NU, SHELL_ZAP };
enum { EXIT_CLOSE, EXIT_KEEP };
enum { CLOSE_KEEP, CLOSE_END };
enum { SSTYLE_DOT, SSTYLE_GLYPH, SSTYLE_WORD };
enum { SWHERE_TAB, SWHERE_TAB_BORDER, SWHERE_TAB_STATUS, SWHERE_ALL };
enum { FLASH_BLOCKED, FLASH_BLOCKED_DONE, FLASH_OFF };
enum { BELL_VISUAL, BELL_SOUND, BELL_TASKBAR, BELL_OFF };

typedef struct {
  const char *key;    /* config file name */
  const char *group;
  const char *label;
  const char *const *choices; /* NULL for a plain number */
  int nchoices;
  int min, max, step;         /* numbers only */
  int def;
  size_t offset;
} SettingDef;

int settings_count(void);
const SettingDef *settings_def(int i);
int settings_find(const char *key);

/* The font list is only known at run time. `names` must outlive the settings. */
void settings_set_fonts(const char *const *names, int count);

void settings_defaults(Settings *s);
int settings_get(const Settings *s, int i);
/* Clamps numbers to their range and ignores out-of-range choices. */
void settings_put(Settings *s, int i, int value);
/* One step left or right, wrapping around for choices. */
void settings_step(Settings *s, int i, int dir);
void settings_value_text(const Settings *s, int i, char *out, size_t cap);
/* Parses "name" or a number. Returns false (and changes nothing) if invalid. */
bool settings_parse_value(Settings *s, int i, const char *text, size_t len);

/* Config text is "key = value" lines; '#' starts a comment line.
 * Unknown keys and bad values are skipped and counted. */
int settings_parse(Settings *s, const char *text, size_t len);
/* Returns the number of bytes written (excluding NUL), or 0 if cap is too small. */
size_t settings_format(const Settings *s, char *out, size_t cap);

/* Bundles of settings that imitate a style, to compare quickly. */
int settings_preset_count(void);
const char *settings_preset_name(int i);
void settings_preset_apply(Settings *s, int i);

#endif
