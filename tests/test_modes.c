/* test_modes.c - keys, copy mode, search, the mouse and links, asked of a real
 * libghostty terminal without a window. The scripts in tests\ui check the same
 * things end to end; here each takes microseconds, and the screen is exactly
 * what the test wrote. */
#include "../src/copymode.h"
#include "../src/keymap.h"
#include "../src/pointer.h"
#include "../src/search.h"
#include "../src/term.h"
#include "../src/urls.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int checks, failures;
#define CHECK(x) do { checks++; if (!(x)) { failures++; printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #x); } } while (0)

/* ------------------------------------------------------------------ a terminal */
static void print(GhosttyTerminal t, const char *s) {
  ghostty_terminal_vt_write(t, (const uint8_t *)s, strlen(s));
}

static GhosttyTerminal screen_of(int cols, int rows) {
  GhosttyTerminal t = NULL;
  Settings set;
  settings_defaults(&set);
  if (ghostty_terminal_new(NULL, &t, (uint16_t)cols, (uint16_t)rows) != GHOSTTY_SUCCESS) exit(2);
  term_apply_scrollback(t, &set);
  term_apply_settings(t, &set, true);
  return t;
}

/* What Copy would put on the clipboard (input.c asks the same way). */
static bool selection_is(GhosttyTerminal t, const char *want) {
  GhosttyFormatter f = NULL;
  GhosttySelection sel;
  uint8_t *text = NULL;
  size_t len = 0;
  if (ghostty_terminal_get(t, GHOSTTY_TERMINAL_DATA_SELECTION, &sel) != GHOSTTY_SUCCESS) return !want;
  if (ghostty_formatter_terminal_new(NULL, &f, t) != GHOSTTY_SUCCESS) return false;
  GhosttyFormatterFormat plain = GHOSTTY_FORMATTER_FORMAT_PLAIN;
  bool yes = true;
  ghostty_formatter_set(f, GHOSTTY_FORMATTER_OPT_EMIT, &plain);
  ghostty_formatter_set(f, GHOSTTY_FORMATTER_OPT_UNWRAP, &yes);
  ghostty_formatter_set(f, GHOSTTY_FORMATTER_OPT_TRIM, &yes);
  ghostty_formatter_set(f, GHOSTTY_FORMATTER_OPT_SELECTION, &sel);
  if (ghostty_formatter_format_alloc(f, NULL, &text, &len) != GHOSTTY_SUCCESS) text = NULL;
  ghostty_formatter_free(f);
  bool same = want && text && len == strlen(want) && !memcmp(text, want, len);
  if (!same) printf("  selected: \"%.*s\"\n", (int)(text ? len : 0), text ? (const char *)text : "");
  if (text) ghostty_free(NULL, text, len);
  return same;
}

/* ------------------------------------------------------------------ keys */
/* A character as the keyboard would send it. */
static KeyPress ch(wchar_t c) {
  KeyPress k = { 0 };
  if (c >= 'a' && c <= 'z') k.key = (GhosttyKey)(GHOSTTY_KEY_A + (c - 'a'));
  else if (c >= 'A' && c <= 'Z') { k.key = (GhosttyKey)(GHOSTTY_KEY_A + (c - 'A')); k.mods = GHOSTTY_MODS_SHIFT; }
  else if (c >= '0' && c <= '9') k.key = (GhosttyKey)(GHOSTTY_KEY_DIGIT_0 + (c - '0'));
  k.vk = (uint32_t)(c & 0xFF);
  k.text[0] = c;
  k.ntext = 1;
  return k;
}

static KeyPress key(GhosttyKey which, GhosttyMods mods) {
  KeyPress k = { .vk = (uint32_t)which & 0xFF, .key = which, .mods = mods };
  return k;
}

#define CTRL GHOSTTY_MODS_CTRL
#define SHIFT GHOSTTY_MODS_SHIFT
#define ALT GHOSTTY_MODS_ALT

static Action action(const Settings *s, KeyPress k, KeyContext at) {
  Keymap m = { 0 };
  KeyRoute r = keymap_route(&m, s, &k, at);
  return r.to == KEY_ACTION ? r.action : ACT_NONE;
}

static KeyTo goes_to(const Settings *s, KeyPress k, KeyContext at) {
  Keymap m = { 0 };
  return keymap_route(&m, s, &k, at).to;
}

static void keys(void) {
  Settings s;
  settings_defaults(&s);
  s.keys = KEYS_DIRECT;
  s.ctrl_c = 1;
  s.ctrl_v = 1;
  KeyContext one = { 0 }, split = { .split = true }, mode = { .in_mode = true }, palette = { .palette_open = true };

  CHECK(action(&s, key(GHOSTTY_KEY_T, CTRL | SHIFT), one) == ACT_NEW_TAB);
  CHECK(action(&s, key(GHOSTTY_KEY_K, CTRL | SHIFT), one) == ACT_TASKS);
  CHECK(action(&s, key(GHOSTTY_KEY_TAB, CTRL), one) == ACT_NEXT_TAB);
  CHECK(action(&s, key(GHOSTTY_KEY_TAB, CTRL | SHIFT), one) == ACT_PREV_TAB);
  CHECK(action(&s, key(GHOSTTY_KEY_F11, 0), one) == ACT_FULLSCREEN);
  CHECK(action(&s, key(GHOSTTY_KEY_R, CTRL | SHIFT), one) == ACT_RENAME_TAB);
  CHECK(action(&s, key(GHOSTTY_KEY_DIGIT_3, ALT), one) == ACT_TAB_1 + 2);
  /* Alt+arrows belong to the shell until the tab is split */
  CHECK(goes_to(&s, key(GHOSTTY_KEY_ARROW_LEFT, ALT), one) == KEY_PROGRAM);
  CHECK(action(&s, key(GHOSTTY_KEY_ARROW_LEFT, ALT), split) == ACT_FOCUS_LEFT);
  CHECK(action(&s, key(GHOSTTY_KEY_ARROW_DOWN, ALT | SHIFT), split) == ACT_RESIZE_DOWN);
  /* prompts and focus history */
  KeyPress up_key = key(GHOSTTY_KEY_ARROW_UP, CTRL | SHIFT);
  Keymap up_map = { 0 };
  CHECK(keymap_route(&up_map, &s, &up_key, one).needs_primary); /* a full-screen program may want it */
  CHECK(action(&s, key(GHOSTTY_KEY_ARROW_UP, CTRL | SHIFT), one) == ACT_PROMPT_PREV);
  CHECK(action(&s, key(GHOSTTY_KEY_ARROW_DOWN, CTRL | SHIFT), one) == ACT_PROMPT_NEXT);
  CHECK(action(&s, key(GHOSTTY_KEY_U, CTRL | SHIFT), one) == ACT_UNDO_CLOSE);
  CHECK(action(&s, key(GHOSTTY_KEY_ARROW_LEFT, CTRL | ALT), one) == ACT_FOCUS_BACK);
  CHECK(action(&s, key(GHOSTTY_KEY_ARROW_RIGHT, CTRL | ALT), one) == ACT_FOCUS_FORWARD);
  CHECK(goes_to(&s, ch('x'), one) == KEY_PROGRAM);
  CHECK(goes_to(&s, ch('x'), mode) == KEY_MODE);
  CHECK(goes_to(&s, key(GHOSTTY_KEY_T, CTRL | SHIFT), palette) == KEY_PALETTE);

  /* Ctrl+C copies only a selection; otherwise it is the program's interrupt */
  KeyPress interrupt = key(GHOSTTY_KEY_C, CTRL);
  Keymap m = { 0 };
  KeyRoute r = keymap_route(&m, &s, &interrupt, one);
  CHECK(r.to == KEY_ACTION && r.action == ACT_COPY && r.needs_selection);
  s.ctrl_c = 0;
  CHECK(goes_to(&s, interrupt, one) == KEY_PROGRAM);

  /* a release goes where its press went */
  KeyPress press = key(GHOSTTY_KEY_T, CTRL | SHIFT), release = press;
  release.release = true;
  memset(&m, 0, sizeof m);
  CHECK(keymap_route(&m, &s, &press, one).to == KEY_ACTION);
  CHECK(keymap_route(&m, &s, &release, one).to == KEY_DROP);
  press = ch('a');
  release = press;
  release.release = true;
  CHECK(keymap_route(&m, &s, &press, one).to == KEY_PROGRAM);
  keymap_sent(&m, &press);
  CHECK(keymap_route(&m, &s, &release, one).to == KEY_PROGRAM);
  CHECK(keymap_route(&m, &s, &release, mode).to == KEY_DROP);

  /* the leader style */
  s.keys = KEYS_LEADER_B;
  KeyPress leader = key(GHOSTTY_KEY_B, CTRL), shift = key(GHOSTTY_KEY_SHIFT_LEFT, SHIFT), next = ch('%');
  CHECK(goes_to(&s, key(GHOSTTY_KEY_T, CTRL | SHIFT), one) == KEY_PROGRAM); /* not a shortcut here */
  memset(&m, 0, sizeof m);
  CHECK(keymap_route(&m, &s, &leader, one).to == KEY_DROP && m.leader_pending);
  CHECK(keymap_route(&m, &s, &shift, one).to == KEY_DROP && m.leader_pending);
  r = keymap_route(&m, &s, &next, one);
  CHECK(r.to == KEY_ACTION && r.action == ACT_SPLIT_RIGHT && !m.leader_pending);
  keymap_route(&m, &s, &leader, one);
  CHECK(keymap_route(&m, &s, &leader, one).to == KEY_PROGRAM && !m.leader_pending); /* twice: sent through */
  keymap_route(&m, &s, &leader, one);
  CHECK(keymap_route(&m, &s, &leader, mode).to == KEY_DROP);
  keymap_route(&m, &s, &leader, one);
  KeyPress dead = key(GHOSTTY_KEY_QUOTE, SHIFT); /* US-International: no text */
  CHECK(keymap_route(&m, &s, &dead, one).action == ACT_SPLIT_DOWN);
  const struct { wchar_t c; Action a; } after_leader[] = {
    { L'u', ACT_UNDO_CLOSE }, { L'{', ACT_PROMPT_PREV }, { L'}', ACT_PROMPT_NEXT }, { L'<', ACT_FOCUS_BACK }, { L'>', ACT_FOCUS_FORWARD } };
  for (int i = 0; i < 5; i++) {
    KeyPress c = ch(after_leader[i].c);
    keymap_route(&m, &s, &leader, one);
    r = keymap_route(&m, &s, &c, one);
    CHECK(r.to == KEY_ACTION && r.action == after_leader[i].a);
  }
}

/* Ctrl+W h j k l, vim style. */
static void window_keys(void) {
  Settings s;
  settings_defaults(&s);
  KeyContext one = { 0 }, split = { .split = true }, palette = { .split = true, .palette_open = true };
  KeyPress w = key(GHOSTTY_KEY_W, CTRL), up = w, ctrl = key(GHOSTTY_KEY_CONTROL_LEFT, CTRL);
  up.release = true;
  Keymap m = { 0 };
  /* one pane: the program's own Ctrl+W */
  CHECK(keymap_route(&m, &s, &w, one).to == KEY_PROGRAM && !m.window_pending);

  static const struct { char letter; GhosttyKey key; Action want; } moves[] = {
    { 'h', GHOSTTY_KEY_H, ACT_FOCUS_LEFT }, { 'j', GHOSTTY_KEY_J, ACT_FOCUS_DOWN },
    { 'k', GHOSTTY_KEY_K, ACT_FOCUS_UP }, { 'l', GHOSTTY_KEY_L, ACT_FOCUS_RIGHT } };
  for (int i = 0; i < 4; i++) {
    KeyPress plain = ch(moves[i].letter), held = key(moves[i].key, CTRL);
    memset(&m, 0, sizeof m);
    CHECK(keymap_route(&m, &s, &w, split).to == KEY_DROP && m.window_pending);
    CHECK(keymap_route(&m, &s, &up, split).to == KEY_DROP);
    KeyRoute r = keymap_route(&m, &s, &plain, split);
    CHECK(r.to == KEY_ACTION && r.action == moves[i].want && !m.window_pending);
    keymap_route(&m, &s, &w, split);
    CHECK(keymap_route(&m, &s, &ctrl, split).to == KEY_DROP && m.window_pending);
    CHECK(keymap_route(&m, &s, &held, split).action == moves[i].want);
  }

  /* anything else: the program gets the Ctrl+W it was owed, then the key */
  KeyPress v = ch('v');
  memset(&m, 0, sizeof m);
  keymap_route(&m, &s, &w, split);
  KeyRoute r = keymap_route(&m, &s, &v, split);
  CHECK(r.to == KEY_PROGRAM && r.held_first && !m.window_released && m.window.key == GHOSTTY_KEY_W);
  keymap_route(&m, &s, &w, split);
  keymap_route(&m, &s, &up, split);
  r = keymap_route(&m, &s, &v, split);
  CHECK(r.held_first && m.window_released);
  /* twice: exactly one is sent */
  keymap_route(&m, &s, &w, split);
  r = keymap_route(&m, &s, &w, split);
  CHECK(r.to == KEY_PROGRAM && !r.held_first && !m.window_pending);
  /* the palette opened meanwhile: the held key is forgotten */
  keymap_route(&m, &s, &w, split);
  CHECK(keymap_route(&m, &s, &v, palette).to == KEY_PALETTE && !m.window_pending);
  /* switched off */
  s.vim_panes = 0;
  CHECK(keymap_route(&m, &s, &w, split).to == KEY_PROGRAM && !m.window_pending);
}

/* ------------------------------------------------------------------ copy mode and search */
/* 300 lines of scrollback, then a prompt: what tests\ui\copymode.txt types. */
static GhosttyTerminal needles(void) {
  GhosttyTerminal t = screen_of(100, 30);
  char line[64];
  for (int i = 1; i <= 300; i++) {
    snprintf(line, sizeof line, "line %d needle%d\r\n", i, i);
    print(t, line);
  }
  print(t, "alpha beta.gamma delta\r\n\r\nC:\\work>");
  return t;
}

static void search_all(Search *s) {
  for (SearchState st = search_state(s); st == SEARCH_RUNNING || st == SEARCH_HUNGRY; st = search_state(s))
    if (!(st == SEARCH_RUNNING ? search_tick(s) : search_feed(s))) break;
  search_progress(s);
}

static void look_for(Search *s, GhosttyTerminal t, const wchar_t *text, uint32_t seq) {
  search_type(s, text, (int)wcslen(text));
  search_restart(s, seq);
  search_all(s);
  if (s->want_select && s->total) search_step(s, t, seq, true);
}

static bool shows(const Search *s, const wchar_t *want) {
  wchar_t needle[SEARCH_NEEDLE_MAX + 1], count[48];
  search_describe(s, needle, SEARCH_NEEDLE_MAX + 1, count, 48);
  if (wcscmp(count, want)) printf("  count: %ls\n", count);
  return !wcscmp(count, want);
}

/* Presses the characters of `s` in copy mode and returns the last answer. */
static CopyDo type(CopyMode *c, GhosttyTerminal t, const char *s) {
  CopyDo what = COPY_DONE;
  for (; *s; s++) {
    KeyPress k = ch((wchar_t)*s);
    what = copymode_key(c, t, &k);
  }
  return what;
}

static CopyDo press(CopyMode *c, GhosttyTerminal t, GhosttyKey which, GhosttyMods mods) {
  KeyPress k = key(which, mods);
  return copymode_key(c, t, &k);
}

static void copying(void) {
  GhosttyTerminal t = needles();
  CopyMode c = { 0 };

  CHECK(copymode_start(&c, t, 0));
  CHECK(type(&c, t, "kk0wve") == COPY_DONE);
  CHECK(type(&c, t, "y") == COPY_YANK && selection_is(t, "beta"));
  copymode_free(&c);

  CHECK(copymode_start(&c, t, 0));
  CHECK(type(&c, t, "y") == COPY_NOTHING_SELECTED);
  CHECK(type(&c, t, "kkVy") == COPY_YANK && selection_is(t, "alpha beta.gamma delta"));
  /* Escape drops the selection, a second one leaves */
  CHECK(press(&c, t, GHOSTTY_KEY_ESCAPE, 0) == COPY_DONE && selection_is(t, NULL));
  CHECK(press(&c, t, GHOSTTY_KEY_ESCAPE, 0) == COPY_LEAVE);
  copymode_free(&c);

  CHECK(copymode_start(&c, t, 0));
  CHECK(type(&c, t, "gvey") == COPY_YANK && selection_is(t, "line"));
  Span at[2];
  CHECK(copymode_spans(&c, t, at, 2) == 1 && at[0].row == 0 && at[0].x0 == 3 && at[0].kind == SPAN_CURSOR);
  CHECK(press(&c, t, GHOSTTY_KEY_D, CTRL) == COPY_DONE);
  CHECK(press(&c, t, GHOSTTY_KEY_P, CTRL | SHIFT) == COPY_NOT_MINE);
  CHECK(press(&c, t, GHOSTTY_KEY_Z, ALT) == COPY_NOT_MINE);
  CHECK(type(&c, t, "/") == COPY_SEARCH);
  CHECK(type(&c, t, "n") == COPY_NEXT_MATCH);
  CHECK(type(&c, t, "q") == COPY_LEAVE);
  copymode_free(&c);
  CHECK(!c.at && !copymode_valid(&c, t));

  /* search from copy mode, then select the match */
  Search s;
  CHECK(copymode_start(&c, t, 0));
  CHECK(search_open(&s, t, true));
  look_for(&s, t, L"needle250", 0);
  CHECK(shows(&s, L"1/1"));
  KeyPress enter = key(GHOSTTY_KEY_ENTER, 0);
  CHECK(search_key(&s, &enter) == SEARCH_TO_COPY);
  GhosttyGridRef ref;
  CHECK(search_current(&s, &ref));
  copymode_goto(&c, t, &ref);
  CHECK(type(&c, t, "v$y") == COPY_YANK && selection_is(t, "needle250"));
  search_close(&s);
  copymode_free(&c);
  ghostty_terminal_free(t);
}

/* New output must not carry the cursor out of view, and what is selected stays
 * the same text. A full-screen program ends copy mode. */
static void copying_during_output(void) {
  GhosttyTerminal t = needles();
  CopyMode c = { 0 };
  CHECK(copymode_start(&c, t, 0));
  type(&c, t, "kk0ve");
  CHECK(selection_is(t, "alpha"));
  for (int i = 0; i < 3000; i++) print(t, "more output\r\n");
  copymode_follow(&c, t, 1);
  CHECK(selection_is(t, "alpha"));
  Span at[2];
  CHECK(copymode_spans(&c, t, at, 2) == 1);
  CHECK(copymode_valid(&c, t));
  print(t, "\x1b[?1049h");
  CHECK(!copymode_valid(&c, t));
  CHECK(copymode_spans(&c, t, at, 2) == 0);
  copymode_free(&c);
  ghostty_terminal_free(t);
}

static void wide_characters(void) {
  GhosttyTerminal t = screen_of(40, 5);
  print(t, "ab \xE4\xB8\xAD\xE6\x96\x87 cd\r\nPS x>");
  CopyMode c = { 0 };
  CHECK(copymode_start(&c, t, 0));
  CHECK(type(&c, t, "g0wvly") == COPY_YANK && selection_is(t, "\xE4\xB8\xAD\xE6\x96\x87"));
  press(&c, t, GHOSTTY_KEY_ESCAPE, 0);
  type(&c, t, "g0");
  press(&c, t, GHOSTTY_KEY_V, CTRL);
  CHECK(type(&c, t, "jly") == COPY_YANK && selection_is(t, "ab\nPS"));
  copymode_free(&c);

  Search s;
  CHECK(search_open(&s, t, false));
  look_for(&s, t, L"\x6587", 0);
  CHECK(shows(&s, L"1/1"));
  search_close(&s);
  ghostty_terminal_free(t);
}

static void searching(void) {
  GhosttyTerminal t = needles();
  Search s;
  CHECK(search_open(&s, t, false));
  look_for(&s, t, L"needle1", 0); /* needle1, 10-19 and 100-199 */
  CHECK(shows(&s, L"1/111"));
  search_step(&s, t, 0, true);
  search_step(&s, t, 0, true);
  CHECK(shows(&s, L"3/111"));
  search_step(&s, t, 0, false);
  CHECK(shows(&s, L"2/111"));
  search_step(&s, t, 0, false);
  search_step(&s, t, 0, false); /* past the newest: round to the oldest */
  CHECK(shows(&s, L"111/111"));
  search_step(&s, t, 0, true);
  CHECK(shows(&s, L"1/111"));

  /* the current match is marked as such, and only it */
  Span spans[64];
  int n = search_spans(&s, t, 0, spans, 64), current = 0;
  for (int i = 0; i < n; i++) current += spans[i].kind == SPAN_CURRENT;
  CHECK(n > 1 && current == 1);

  /* new matches arrive: the one we are on gets a higher number */
  print(t, "\r\nneedle1000\r\nneedle1001\r\n");
  search_output(&s, t, 1);
  search_all(&s);
  CHECK(search_recount_due(&s, 1000));
  search_recount(&s, t, 1, 1000);
  CHECK(shows(&s, L"3/113"));
  CHECK(!search_recount_due(&s, 1000));

  /* typing and erasing */
  KeyPress z = ch('z'), back = key(GHOSTTY_KEY_BACKSPACE, 0);
  for (int i = 0; i < 3; i++) CHECK(search_key(&s, &z) == SEARCH_EDITED);
  search_restart(&s, 1);
  search_all(&s);
  CHECK(shows(&s, L"no match"));
  for (int i = 0; i < 3; i++) CHECK(search_key(&s, &back) == SEARCH_EDITED);
  search_restart(&s, 1);
  search_all(&s);
  if (s.want_select) search_step(&s, t, 1, true);
  CHECK(shows(&s, L"1/113"));

  KeyPress k = key(GHOSTTY_KEY_ESCAPE, 0);
  CHECK(search_key(&s, &k) == SEARCH_CLOSE);
  k = key(GHOSTTY_KEY_ENTER, SHIFT);
  CHECK(search_key(&s, &k) == SEARCH_NEWER);
  k = key(GHOSTTY_KEY_V, CTRL);
  CHECK(search_key(&s, &k) == SEARCH_PASTE);
  k = key(GHOSTTY_KEY_T, CTRL | SHIFT);
  CHECK(search_key(&s, &k) == SEARCH_NOT_MINE);
  k = key(GHOSTTY_KEY_F5, 0);
  CHECK(search_key(&s, &k) == SEARCH_TAKEN);

  /* pasting stops at a line break, and the needle has a limit that never cuts
   * a character in half */
  k = key(GHOSTTY_KEY_BACKSPACE, CTRL);
  CHECK(search_key(&s, &k) == SEARCH_EDITED && s.len == 0);
  search_type(&s, L"one\r\ntwo", 8);
  CHECK(s.len == 3);
  for (int i = 0; i < SEARCH_NEEDLE_MAX - 4; i++) search_type(&s, L"x", 1);
  search_type(&s, L"\xD83D\xDE00", 2);
  CHECK(s.len == SEARCH_NEEDLE_MAX - 1);
  search_close(&s);
  ghostty_terminal_free(t);
}

/* Random keys, output, screen switches and resizes against both: whatever
 * happens, nothing breaks and every highlight is on the screen. */
static void chaos(void) {
  static const char *const output[] = {
    "line needle\r\n", "\xE4\xB8\xAD needle \xE6\x96\x87", "\x1b[?1049h", "\x1b[?1049l", "\x1b[2J\x1b[H",
    "\x1b[3J", "needleneedleneedleneedleneedleneedleneedleneedleneedleneedle", "\r\n\r\n\r\n",
  };
  static const char letters[] = "hjklwbe0^$gGHMLvVyq/nN";
  srand(1);
  int bad = 0;
  for (int run = 0; run < 40; run++) {
    GhosttyTerminal t = screen_of(20 + rand() % 60, 4 + rand() % 20);
    CopyMode c = { 0 };
    Search s = { 0 };
    uint32_t seq = 0;
    for (int step = 0; step < 300; step++) {
      uint16_t cols = 0, rows = 0;
      ghostty_terminal_get(t, GHOSTTY_TERMINAL_DATA_COLS, &cols);
      ghostty_terminal_get(t, GHOSTTY_TERMINAL_DATA_ROWS, &rows);
      switch (rand() % 8) {
        case 0: case 1: print(t, output[rand() % 8]); seq++; break;
        case 2:
          ghostty_terminal_resize(t, (uint16_t)(2 + rand() % 70), (uint16_t)(1 + rand() % 24), 8, 16);
          break;
        case 3:
          if (!c.at) copymode_start(&c, t, seq);
          else if (!copymode_valid(&c, t)) copymode_free(&c);
          break;
        case 4: case 5: {
          KeyPress k = ch((wchar_t)letters[rand() % (sizeof letters - 1)]);
          if (c.at && copymode_key(&c, t, &k) == COPY_LEAVE) copymode_free(&c);
          copymode_follow(&c, t, seq);
          break;
        }
        case 6:
          if (!s.lib) {
            if (search_open(&s, t, false)) look_for(&s, t, (rand() % 2) ? L"needle" : L"e", seq);
          } else if (rand() % 20 == 0) search_close(&s);
          else search_step(&s, t, seq, rand() % 2 != 0);
          break;
        default:
          if (s.lib) {
            if (seq != s.seen) search_output(&s, t, seq);
            search_all(&s);
            if (search_recount_due(&s, (uint64_t)step * 100)) search_recount(&s, t, seq, (uint64_t)step * 100);
            GhosttyGridRef ref;
            if (c.at && search_current(&s, &ref)) copymode_goto(&c, t, &ref);
          }
          break;
      }
      ghostty_terminal_get(t, GHOSTTY_TERMINAL_DATA_COLS, &cols);
      ghostty_terminal_get(t, GHOSTTY_TERMINAL_DATA_ROWS, &rows);
      Span spans[256];
      int n = copymode_spans(&c, t, spans, 256);
      if (s.lib) n += search_spans(&s, t, seq, spans + n, 256 - n);
      for (int i = 0; i < n; i++)
        bad += spans[i].row < 0 || spans[i].row >= rows || spans[i].x0 < 0 || spans[i].x1 >= cols;
    }
    search_close(&s);
    copymode_free(&c);
    ghostty_terminal_free(t);
  }
  CHECK(bad == 0);
}

/* ------------------------------------------------------------------ the mouse */
static GhosttyPoint cell(int x, int y) {
  GhosttyPoint pt = { .tag = GHOSTTY_POINT_TAG_VIEWPORT };
  pt.value.coordinate.x = (uint16_t)x;
  pt.value.coordinate.y = (uint32_t)y;
  return pt;
}

static void mouse(void) {
  Box grid = { 10, 20, 400, 200 };
  GhosttyPoint pt = pointer_cell(grid, 8, 16, 50, 12, 10 + 8 * 3 + 7, 20 + 16 * 2);
  CHECK(pt.value.coordinate.x == 3 && pt.value.coordinate.y == 2);
  pt = pointer_cell(grid, 8, 16, 50, 12, -500, 5000);
  CHECK(pt.value.coordinate.x == 0 && pt.value.coordinate.y == 11);

  Clicks clicks = { 0 };
  CHECK(pointer_click(&clicks, 100, 100, 1000, 500, 8, 16) == 1);
  CHECK(pointer_click(&clicks, 101, 100, 1200, 500, 8, 16) == 2);
  CHECK(pointer_click(&clicks, 101, 101, 1400, 500, 8, 16) == 3);
  CHECK(pointer_click(&clicks, 101, 101, 1600, 500, 8, 16) == 1);
  CHECK(pointer_click(&clicks, 101, 101, 2200, 500, 8, 16) == 1); /* too slow */
  CHECK(pointer_click(&clicks, 140, 101, 2300, 500, 8, 16) == 1); /* too far */

  GhosttyTerminal t = screen_of(40, 5);
  print(t, "PRIMARY TEXT HERE\r\nsecond line");
  GhosttyTrackedGridRef anchor = NULL;
  GhosttyTerminalScreen screen;
  select_begin(t, cell(9, 0), 2, &anchor, &screen);
  CHECK(selection_is(t, "TEXT") && !anchor);
  select_begin(t, cell(9, 0), 3, &anchor, &screen);
  CHECK(selection_is(t, "PRIMARY TEXT HERE"));
  select_begin(t, cell(0, 0), 1, &anchor, &screen);
  CHECK(!select_any(t) && anchor);
  select_extend(t, cell(6, 0), false, &anchor, screen);
  CHECK(selection_is(t, "PRIMARY"));
  select_extend(t, cell(2, 1), true, &anchor, screen);
  CHECK(selection_is(t, "PRI\nsec"));
  print(t, "\x1b[?1049h\x1b[Halt");
  select_extend(t, cell(8, 0), false, &anchor, screen);
  CHECK(!select_any(t) && !anchor); /* the drag does not survive the other screen */

  Wheel w = pointer_wheel(t, 1, 3);
  CHECK(w.what == WHEEL_ARROWS && w.lines == 3 && !memcmp(w.arrow, "\x1b[A", 3));
  print(t, "\x1b[?1h");
  w = pointer_wheel(t, -2, 3);
  CHECK(w.what == WHEEL_ARROWS && w.lines == 6 && !memcmp(w.arrow, "\x1bOB", 3));
  print(t, "\x1b[?1007l");
  CHECK(pointer_wheel(t, 1, 3).what == WHEEL_NOTHING);
  print(t, "\x1b[?1049l");
  w = pointer_wheel(t, 1, 3);
  CHECK(w.what == WHEEL_SCROLL && w.lines == -3);
  CHECK(pointer_wheel(t, -100, 3).lines == 30); /* a runaway wheel is limited */
  ghostty_terminal_free(t);

  /* two buttons down, released in the order they went */
  Buttons b = { 0 };
  buttons_press(&b, GHOSTTY_MOUSE_BUTTON_LEFT);
  buttons_press(&b, GHOSTTY_MOUSE_BUTTON_RIGHT);
  CHECK(b.motion == GHOSTTY_MOUSE_BUTTON_LEFT);
  CHECK(!buttons_release(&b, GHOSTTY_MOUSE_BUTTON_MIDDLE));
  CHECK(buttons_release(&b, GHOSTTY_MOUSE_BUTTON_LEFT) && b.motion == GHOSTTY_MOUSE_BUTTON_RIGHT);
  CHECK(buttons_release(&b, GHOSTTY_MOUSE_BUTTON_RIGHT) && !b.held);
  /* the mouse is taken away */
  buttons_press(&b, GHOSTTY_MOUSE_BUTTON_RIGHT);
  buttons_press(&b, GHOSTTY_MOUSE_BUTTON_LEFT);
  GhosttyMouseButton gone;
  CHECK(buttons_drop(&b, &gone) && gone == GHOSTTY_MOUSE_BUTTON_LEFT && b.held);
  CHECK(buttons_drop(&b, &gone) && gone == GHOSTTY_MOUSE_BUTTON_RIGHT && !b.held);
  CHECK(!buttons_drop(&b, &gone));
}

/* ------------------------------------------------------------------ links */
static bool opens(GhosttyTerminal t, int x, int y, bool plain, UrlDo want, const wchar_t *address) {
  static wchar_t url[URL_UNITS];
  url[0] = 0;
  UrlDo got = url_click(t, cell(x, y), plain, url);
  bool ok = got == want && (want != URL_OPEN || !wcscmp(url, address));
  if (!ok) printf("  at %d,%d: %d \"%ls\"\n", x, y, (int)got, url);
  return ok;
}

static void links(void) {
  GhosttyTerminal t = screen_of(80, 10);
  print(t, "see (https://example.com/a_(b)). or http://two.example/x, ok\r\n");
  CHECK(opens(t, 12, 0, true, URL_OPEN, L"https://example.com/a_(b)"));
  CHECK(opens(t, 44, 0, true, URL_OPEN, L"http://two.example/x"));
  CHECK(opens(t, 58, 0, true, URL_NONE, L""));
  CHECK(opens(t, 12, 0, false, URL_NONE, L""));
  CHECK(url_under(t, cell(12, 0), true) && !url_under(t, cell(0, 0), true) && !url_under(t, cell(12, 0), false));

  /* across a wrapped line: one address, underlined on both rows */
  char address[181] = "https://long.example/";
  memset(address + strlen(address), 'p', 160 - strlen(address));
  strcat_s(address, sizeof address, "/end?q=1");
  wchar_t wide[181];
  for (int i = 0; i <= (int)strlen(address); i++) wide[i] = (wchar_t)address[i];
  print(t, "\x1b[2J\x1b[H");
  print(t, address);
  CHECK(opens(t, 20, 1, true, URL_OPEN, wide));
  Span spans[8];
  wchar_t url[URL_UNITS];
  int n = 0;
  CHECK(url_written(t, 20, 1, url, spans, 8, &n));
  CHECK(n == 3 && spans[0].row == 0 && spans[0].x1 == 79 && spans[2].row == 2 && spans[2].kind == SPAN_LINK);

  /* a link the program names (OSC 8), which goes before the text it covers */
  print(t, "\x1b[2J\x1b[H\x1b]8;;https://osc8.example/target\x1b\\http://shown.example/\x1b]8;;\x1b\\\r\n");
  CHECK(opens(t, 2, 0, true, URL_OPEN, L"https://osc8.example/target"));
  CHECK(opens(t, 2, 0, false, URL_OPEN, L"https://osc8.example/target"));
  CHECK(url_under(t, cell(2, 0), false));
  /* anything but the web is refused, however it is spelled */
  static const char *const refused[] = {
    "file:///C:/Windows/System32/calc.exe", "ms-msdt:/id", "javascript:alert(1)", "HTTPS://upper.example/",
    "http:/one-slash", "\\\\server\\share",
  };
  for (int i = 0; i < 6; i++) {
    char link[256];
    snprintf(link, sizeof link, "\x1b[2J\x1b[H\x1b]8;;%s\x1b\\http://shown.example/\x1b]8;;\x1b\\", refused[i]);
    print(t, link);
    CHECK(opens(t, 2, 0, true, URL_REFUSED, L""));
  }
  ghostty_terminal_free(t);
}

/* ------------------------------------------------------------------ prompts */
static size_t view_top(GhosttyTerminal t) {
  GhosttyTerminalScrollbar v = { 0 };
  ghostty_terminal_get(t, GHOSTTY_TERMINAL_DATA_SCROLLBAR, &v);
  return v.offset;
}

static void to_prompt(GhosttyTerminal t, int dir) {
  GhosttyTerminalScrollViewport v = { .tag = GHOSTTY_TERMINAL_SCROLL_VIEWPORT_DELTA_PROMPT };
  v.value.delta_prompt = dir;
  ghostty_terminal_scroll_viewport(t, v);
}

/* The view moves to a marked prompt, and stays put when there is none. */
static void prompts(void) {
  GhosttyTerminal t = screen_of(20, 5);
  for (int i = 0; i < 6; i++) { /* six commands of three lines, each prompt marked */
    char line[64];
    snprintf(line, sizeof line, "\x1b]133;A\x07$ cmd%d\r\nout\r\nout\r\n", i);
    print(t, line);
  }
  size_t bottom = view_top(t);
  to_prompt(t, -1);
  size_t first = view_top(t);
  CHECK(first < bottom);
  to_prompt(t, -1);
  CHECK(view_top(t) < first);
  to_prompt(t, 1);
  CHECK(view_top(t) == first);
  ghostty_terminal_free(t);

  t = screen_of(20, 5); /* no marks: the view does not move */
  print(t, "a\r\nb\r\nc\r\nd\r\ne\r\nf\r\ng\r\nh\r\n");
  size_t at = view_top(t);
  to_prompt(t, -1);
  CHECK(view_top(t) == at);
  ghostty_terminal_free(t);
}

int main(void) {
  keys();
  window_keys();
  copying();
  copying_during_output();
  wide_characters();
  searching();
  chaos();
  mouse();
  links();
  prompts();
  printf("modes: %d checks, %d failures\n", checks, failures);
  return failures ? 1 : 0;
}
