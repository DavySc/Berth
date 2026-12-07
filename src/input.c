/* input.c - keyboard: berth's own bindings first, then ghostty's key encoder.
 * Also copy and paste. */
#include "input.h"
#include "app.h"
#include "copymode.h"
#include "find.h"
#include <stdlib.h>
#include <string.h>

static GhosttyKeyEncoder encoder;
static GhosttyKeyEvent event;
static wchar_t pending_high; /* UTF-16 high surrogate waiting for its pair */
/* Keys whose press berth kept to itself: their releases are not the program's
 * business either (only the Kitty protocol reports releases). */
static bool swallowed[256];

bool input_init(void) {
  return ghostty_key_encoder_new(NULL, &encoder) == GHOSTTY_SUCCESS &&
         ghostty_key_event_new(NULL, &event) == GHOSTTY_SUCCESS;
}

GhosttyMods input_mods(void) {
  GhosttyMods m = 0;
  if (GetKeyState(VK_SHIFT) < 0) m |= GHOSTTY_MODS_SHIFT;
  if (GetKeyState(VK_CONTROL) < 0) m |= GHOSTTY_MODS_CTRL;
  if (GetKeyState(VK_MENU) < 0) m |= GHOSTTY_MODS_ALT;
  if (GetKeyState(VK_LWIN) < 0 || GetKeyState(VK_RWIN) < 0) m |= GHOSTTY_MODS_SUPER;
  if (GetKeyState(VK_CAPITAL) & 1) m |= GHOSTTY_MODS_CAPS_LOCK;
  if (GetKeyState(VK_NUMLOCK) & 1) m |= GHOSTTY_MODS_NUM_LOCK;
  return m;
}

static GhosttyKey key_of(UINT vk) {
  if (vk >= 'A' && vk <= 'Z') return (GhosttyKey)(GHOSTTY_KEY_A + (vk - 'A'));
  if (vk >= '0' && vk <= '9') return (GhosttyKey)(GHOSTTY_KEY_DIGIT_0 + (vk - '0'));
  if (vk >= VK_F1 && vk <= VK_F24) return (GhosttyKey)(GHOSTTY_KEY_F1 + (vk - VK_F1));
  if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9) return (GhosttyKey)(GHOSTTY_KEY_NUMPAD_0 + (vk - VK_NUMPAD0));
  switch (vk) {
    case VK_RETURN: return GHOSTTY_KEY_ENTER;
    case VK_BACK: return GHOSTTY_KEY_BACKSPACE;
    case VK_TAB: return GHOSTTY_KEY_TAB;
    case VK_ESCAPE: return GHOSTTY_KEY_ESCAPE;
    case VK_SPACE: return GHOSTTY_KEY_SPACE;
    case VK_UP: return GHOSTTY_KEY_ARROW_UP;
    case VK_DOWN: return GHOSTTY_KEY_ARROW_DOWN;
    case VK_LEFT: return GHOSTTY_KEY_ARROW_LEFT;
    case VK_RIGHT: return GHOSTTY_KEY_ARROW_RIGHT;
    case VK_HOME: return GHOSTTY_KEY_HOME;
    case VK_END: return GHOSTTY_KEY_END;
    case VK_PRIOR: return GHOSTTY_KEY_PAGE_UP;
    case VK_NEXT: return GHOSTTY_KEY_PAGE_DOWN;
    case VK_INSERT: return GHOSTTY_KEY_INSERT;
    case VK_DELETE: return GHOSTTY_KEY_DELETE;
    case VK_APPS: return GHOSTTY_KEY_CONTEXT_MENU;
    case VK_OEM_1: return GHOSTTY_KEY_SEMICOLON;
    case VK_OEM_PLUS: return GHOSTTY_KEY_EQUAL;
    case VK_OEM_COMMA: return GHOSTTY_KEY_COMMA;
    case VK_OEM_MINUS: return GHOSTTY_KEY_MINUS;
    case VK_OEM_PERIOD: return GHOSTTY_KEY_PERIOD;
    case VK_OEM_2: return GHOSTTY_KEY_SLASH;
    case VK_OEM_3: return GHOSTTY_KEY_BACKQUOTE;
    case VK_OEM_4: return GHOSTTY_KEY_BRACKET_LEFT;
    case VK_OEM_5: return GHOSTTY_KEY_BACKSLASH;
    case VK_OEM_6: return GHOSTTY_KEY_BRACKET_RIGHT;
    case VK_OEM_7: return GHOSTTY_KEY_QUOTE;
    case VK_OEM_102: return GHOSTTY_KEY_INTL_BACKSLASH;
    case VK_MULTIPLY: return GHOSTTY_KEY_NUMPAD_MULTIPLY;
    case VK_ADD: return GHOSTTY_KEY_NUMPAD_ADD;
    case VK_SUBTRACT: return GHOSTTY_KEY_NUMPAD_SUBTRACT;
    case VK_DECIMAL: return GHOSTTY_KEY_NUMPAD_DECIMAL;
    case VK_DIVIDE: return GHOSTTY_KEY_NUMPAD_DIVIDE;
    case VK_SHIFT: return GHOSTTY_KEY_SHIFT_LEFT;
    case VK_CONTROL: return GHOSTTY_KEY_CONTROL_LEFT;
    case VK_MENU: return GHOSTTY_KEY_ALT_LEFT;
    case VK_LWIN: return GHOSTTY_KEY_META_LEFT;
    case VK_RWIN: return GHOSTTY_KEY_META_RIGHT;
    case VK_CAPITAL: return GHOSTTY_KEY_CAPS_LOCK;
    default: return GHOSTTY_KEY_UNIDENTIFIED;
  }
}

/* Typing snaps the view back to the bottom and drops the selection. */
static void before_typing(Pane *p) {
  GhosttyTerminalScrollViewport bottom = { .tag = GHOSTTY_TERMINAL_SCROLL_VIEWPORT_BOTTOM };
  pane_lock(p);
  ghostty_terminal_scroll_viewport(p->term, bottom);
  ghostty_terminal_set(p->term, GHOSTTY_TERMINAL_OPT_SELECTION, NULL);
  pane_unlock(p);
  app.cursor_on = true;
  app.blink_since = GetTickCount64();
}

static void encode_to_pane(Pane *p, const KeyPress *k) {
  if (!k->release && k->vk < 256) swallowed[k->vk] = false;
  if (p->exited) {
    if (!k->release && k->vk == VK_RETURN) action_run(ACT_CLOSE_PANE);
    return;
  }
  char utf8[32];
  int n8 = 0;
  GhosttyMods mods = k->mods, consumed = 0;
  /* Control characters are the encoder's job; only pass printable text. */
  if (k->ntext && k->text[0] >= 0x20 && k->text[0] != 0x7F) {
    n8 = WideCharToMultiByte(CP_UTF8, 0, k->text, k->ntext, utf8, (int)sizeof utf8, NULL, NULL);
    if ((mods & GHOSTTY_MODS_CTRL) && (mods & GHOSTTY_MODS_ALT)) {
      mods &= (GhosttyMods)~(GHOSTTY_MODS_CTRL | GHOSTTY_MODS_ALT); /* AltGr typed a character */
    }
    if (mods & GHOSTTY_MODS_SHIFT) consumed |= GHOSTTY_MODS_SHIFT;
  }
  UINT base = MapVirtualKeyW(k->vk, MAPVK_VK_TO_CHAR) & 0xFFFF;
  if (base >= 'A' && base <= 'Z') base += 'a' - 'A';

  ghostty_key_event_set_action(event, k->release ? GHOSTTY_KEY_ACTION_RELEASE
                                    : k->repeat ? GHOSTTY_KEY_ACTION_REPEAT : GHOSTTY_KEY_ACTION_PRESS);
  ghostty_key_event_set_key(event, key_of(k->vk));
  ghostty_key_event_set_mods(event, mods);
  ghostty_key_event_set_consumed_mods(event, consumed);
  ghostty_key_event_set_unshifted_codepoint(event, base >= 0x20 ? base : 0);
  ghostty_key_event_set_utf8(event, (GhosttyString){ (const uint8_t *)utf8, n8 > 0 ? (size_t)n8 : 0 });

  uint8_t out[128];
  size_t written = 0;
  pane_lock(p);
  ghostty_key_encoder_set_from_terminal(encoder, p->term);
  GhosttyResult r = ghostty_key_encoder_encode(encoder, event, out, sizeof out, &written);
  pane_unlock(p);
  /* the event only borrows the text: do not leave it pointing at our stack */
  ghostty_key_event_set_utf8(event, (GhosttyString){ NULL, 0 });
  if (r != GHOSTTY_SUCCESS || !written || written > sizeof out) return;

  bool modifier = k->vk == VK_SHIFT || k->vk == VK_CONTROL || k->vk == VK_MENU ||
                  k->vk == VK_LWIN || k->vk == VK_RWIN || k->vk == VK_CAPITAL;
  if (!k->release && !modifier) before_typing(p);
  pane_write(p, out, written);
}

static bool has_selection(Pane *p) {
  GhosttySelection sel;
  pane_lock(p);
  bool has = ghostty_terminal_get(p->term, GHOSTTY_TERMINAL_DATA_SELECTION, &sel) == GHOSTTY_SUCCESS;
  pane_unlock(p);
  return has;
}

/* The key's character ignoring Shift and Ctrl, for letter bindings. */
static bool direct_binding(const KeyPress *k, Pane *p) {
  bool ctrl = (k->mods & GHOSTTY_MODS_CTRL) != 0, shift = (k->mods & GHOSTTY_MODS_SHIFT) != 0;
  bool alt = (k->mods & GHOSTTY_MODS_ALT) != 0;
  bool leader_style = app.set.keys != KEYS_DIRECT;
  UINT vk = k->vk;
  Action a = ACT_NONE;

  /* these work in every keybinding style */
  if (ctrl && shift && !alt) {
    if (vk == 'P') a = ACT_PALETTE;
    else if (vk == 'C') a = ACT_COPY;
    else if (vk == 'V') a = ACT_PASTE;
    else if (vk == 'B') a = ACT_FLIP_LAST;
    else if (vk == 'S') a = ACT_SAVE;
    else if (vk == 'F') a = ACT_FIND;
    else if (vk == 'X') a = ACT_COPY_MODE;
    else if (vk == VK_HOME) a = ACT_SCROLL_TOP;
    else if (vk == VK_END) a = ACT_SCROLL_BOTTOM;
  }
  if (ctrl && !shift && !alt) {
    if (vk == VK_OEM_PLUS || vk == VK_ADD) a = ACT_FONT_BIGGER;
    else if (vk == VK_OEM_MINUS || vk == VK_SUBTRACT) a = ACT_FONT_SMALLER;
    else if (vk == '0') a = ACT_FONT_RESET;
    else if (vk == 'C' && app.set.ctrl_c && p && has_selection(p)) a = ACT_COPY;
    else if (vk == 'V' && app.set.ctrl_v) a = ACT_PASTE;
  }
  if (!alt && vk == VK_F11 && !ctrl && !shift) a = ACT_FULLSCREEN;
  if (shift && !ctrl && !alt) {
    if (vk == VK_PRIOR) a = ACT_SCROLL_PAGE_UP;
    else if (vk == VK_NEXT) a = ACT_SCROLL_PAGE_DOWN;
    else if (vk == VK_INSERT) a = ACT_PASTE;
  }

  if (a == ACT_NONE && !leader_style) {
    if (ctrl && shift && !alt) {
      if (vk == 'T') a = ACT_NEW_TAB;
      else if (vk == 'W') a = ACT_CLOSE_PANE;
      else if (vk == 'D') a = ACT_SPLIT_RIGHT;
      else if (vk == 'E') a = ACT_SPLIT_DOWN;
      else if (vk == 'Z') a = ACT_ZOOM;
      else if (vk == 'J') a = ACT_ATTENTION;
      else if (vk == VK_TAB) a = ACT_PREV_TAB;
    }
    if (ctrl && !shift && !alt && vk == VK_TAB) a = ACT_NEXT_TAB;
    if (alt && !ctrl) {
      bool split = layout_count(&cur_tab()->layout) > 1; /* otherwise the shell gets Alt+arrows */
      if (split && vk >= VK_LEFT && vk <= VK_DOWN) {
        static const Action focus[] = { ACT_FOCUS_LEFT, ACT_FOCUS_UP, ACT_FOCUS_RIGHT, ACT_FOCUS_DOWN };
        static const Action size[] = { ACT_RESIZE_LEFT, ACT_RESIZE_UP, ACT_RESIZE_RIGHT, ACT_RESIZE_DOWN };
        a = shift ? size[vk - VK_LEFT] : focus[vk - VK_LEFT];
      }
      if (!shift && vk >= '1' && vk <= '9') a = (Action)(ACT_TAB_1 + (vk - '1'));
    }
  }
  if (a == ACT_NONE) return false;
  action_run(a);
  return true;
}

static bool is_leader(const KeyPress *k) {
  if (!(k->mods & GHOSTTY_MODS_CTRL) || (k->mods & (GHOSTTY_MODS_ALT | GHOSTTY_MODS_SHIFT))) return false;
  return (app.set.keys == KEYS_LEADER_B && k->vk == 'B') ||
         (app.set.keys == KEYS_LEADER_A && k->vk == 'A') ||
         (app.set.keys == KEYS_LEADER_SPACE && k->vk == VK_SPACE);
}

/* The key after the leader, tmux style. Characters come from the layout. */
static Action leader_action(const KeyPress *k) {
  switch (k->vk) {
    case VK_LEFT: return ACT_FOCUS_LEFT;
    case VK_RIGHT: return ACT_FOCUS_RIGHT;
    case VK_UP: return ACT_FOCUS_UP;
    case VK_DOWN: return ACT_FOCUS_DOWN;
    default: break;
  }
  wchar_t c = k->ntext ? k->text[0] : 0;
  /* a dead key (US-International quotes) produces no text: fall back to the key */
  if (!c && k->vk == VK_OEM_7) c = (k->mods & GHOSTTY_MODS_SHIFT) ? L'"' : L'\'';
  if (!c && k->vk >= 'A' && k->vk <= 'Z') c = (wchar_t)(L'a' + (k->vk - 'A'));
  if (c >= 1 && c <= 26) c = (wchar_t)(L'a' + c - 1);
  if (c >= L'1' && c <= L'9') return (Action)(ACT_TAB_1 + (c - L'1'));
  switch (c) {
    case L'c': return ACT_NEW_TAB;
    case L'x': return ACT_CLOSE_PANE;
    case L'%': case L'v': return ACT_SPLIT_RIGHT;
    case L'"': case L's': return ACT_SPLIT_DOWN;
    case L'h': return ACT_FOCUS_LEFT;
    case L'j': return ACT_FOCUS_DOWN;
    case L'k': return ACT_FOCUS_UP;
    case L'l': return ACT_FOCUS_RIGHT;
    case L'H': return ACT_RESIZE_LEFT;
    case L'J': return ACT_RESIZE_DOWN;
    case L'K': return ACT_RESIZE_UP;
    case L'L': return ACT_RESIZE_RIGHT;
    case L'n': return ACT_NEXT_TAB;
    case L'p': return ACT_PREV_TAB;
    case L'z': return ACT_ZOOM;
    case L'a': return ACT_ATTENTION;
    case L':': return ACT_PALETTE;
    case L']': return ACT_PASTE;
    case L'[': return ACT_COPY_MODE;
    case L'/': return ACT_FIND;
    default: return ACT_NONE;
  }
}

static bool is_modifier(UINT vk) {
  return vk == VK_SHIFT || vk == VK_CONTROL || vk == VK_MENU || vk == VK_LWIN || vk == VK_RWIN;
}

/* Search or copy mode has the keyboard: nothing goes to the program. */
static bool in_mode(void) { return find_shown() || copy_pane(); }

void modes_check(void) {
  Pane *p = focused_pane();
  int id = p ? p->id : 0;
  if (copy_pane() && (copy_pane() != id || !copy_valid())) copy_end(false);
  if (find_pane() && find_pane() != id) find_close();
}

void input_key(const KeyPress *k) {
  modes_check();
  Pane *p = focused_pane();
  if (!k->release && k->vk < 256) swallowed[k->vk] = true; /* until sent on */
  if (k->release) {
    if (k->vk < 256 && swallowed[k->vk]) { swallowed[k->vk] = false; return; }
    /* only the Kitty protocol reports these */
    if (p && !app.palette.open && !in_mode()) encode_to_pane(p, k);
    return;
  }
  if (app.palette.open) {
    palette_key(k);
    return;
  }
  if (app.leader_pending) {
    if (is_modifier(k->vk)) return;
    app.leader_pending = false;
    if (is_leader(k)) { if (p && !in_mode()) encode_to_pane(p, k); } /* leader twice sends it through */
    else action_run(leader_action(k));
    app_redraw();
    return;
  }
  if (app.set.keys != KEYS_DIRECT && is_leader(k)) {
    app.leader_pending = true;
    app_redraw();
    return;
  }
  if (find_shown()) {
    if (find_key(k)) return;
  } else if (copy_pane() && copy_key(k)) return;
  if (direct_binding(k, p)) return;
  if (p && !in_mode()) encode_to_pane(p, k);
}

void input_text(const wchar_t *s, int n) {
  if (n <= 0) return;
  modes_check();
  if (!app.palette.open && in_mode()) {
    /* typed characters are keys there; the bar takes them all at once */
    for (int i = 0; i < n && in_mode(); i += find_shown() ? 2 : 1) {
      KeyPress k = { 0 };
      k.text[0] = s[i];
      k.ntext = 1;
      if (find_shown() && i + 1 < n) k.text[k.ntext++] = s[i + 1];
      if (s[i] == L'\r') { k.vk = VK_RETURN; k.ntext = 0; }
      if (find_shown()) find_key(&k);
      else copy_key(&k);
    }
    return;
  }
  if (app.palette.open) {
    KeyPress k = { 0 };
    k.ntext = n < 8 ? n : 8;
    memcpy(k.text, s, (size_t)k.ntext * sizeof *s);
    palette_key(&k);
    return;
  }
  Pane *p = focused_pane();
  if (!p || p->exited) return;
  char utf8[64];
  int n8 = WideCharToMultiByte(CP_UTF8, 0, s, n, utf8, (int)sizeof utf8, NULL, NULL);
  if (n8 <= 0) return;
  before_typing(p);
  pane_write(p, utf8, (size_t)n8);
}

/* Mode 1004: tell a program when it gains or loses the keyboard. */
static void report_focus(Pane *p, GhosttyFocusEvent what) {
  if (!p || p->exited) return;
  GhosttyTerminalModeConfig wanted = { .mode = GHOSTTY_MODE_FOCUS_EVENT };
  pane_lock(p);
  ghostty_terminal_get(p->term, GHOSTTY_TERMINAL_DATA_MODE, &wanted);
  pane_unlock(p);
  uint8_t out[8];
  size_t n = 0;
  if (wanted.value && ghostty_focus_encode(what, out, sizeof out, &n) == GHOSTTY_SUCCESS && n <= sizeof out)
    pane_write(p, out, n);
}

/* Called once per turn of the main loop, which covers every way focus moves:
 * the window, tabs, splits, closing a pane. */
void input_focus_sync(void) {
  static int told; /* the pane that last had the keyboard, 0: none */
  Pane *now = app.focused && app.ntabs ? focused_pane() : NULL;
  int id = now ? now->id : 0;
  if (id == told) return;
  report_focus(pane_by_id(told), GHOSTTY_FOCUS_LOST);
  report_focus(now, GHOSTTY_FOCUS_GAINED);
  told = id;
}

/* TranslateMessage has already queued the characters for this key press (it
 * knows about dead keys and AltGr), so take them from the queue. */
static void take_chars(HWND h, UINT first, UINT last, KeyPress *k, bool *dead) {
  MSG msg;
  while (PeekMessageW(&msg, h, first, last, PM_REMOVE)) {
    if (msg.message == WM_DEADCHAR || msg.message == WM_SYSDEADCHAR) { *dead = true; continue; }
    if (k->ntext < 8) k->text[k->ntext++] = (wchar_t)msg.wParam;
  }
}

bool input_message(HWND h, UINT m, WPARAM wp, LPARAM lp) {
  switch (m) {
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN: {
      if (m == WM_SYSKEYDOWN && (wp == VK_F4 || (wp == VK_SPACE && !(input_mods() & GHOSTTY_MODS_CTRL))))
        return false; /* let Windows close the window / open the system menu */
      KeyPress k = { 0 };
      bool dead = false;
      k.vk = (UINT)wp;
      k.mods = input_mods();
      k.repeat = (lp & (1 << 30)) != 0;
      if (m == WM_SYSKEYDOWN) take_chars(h, WM_SYSCHAR, WM_SYSDEADCHAR, &k, &dead);
      else take_chars(h, WM_CHAR, WM_DEADCHAR, &k, &dead);
      if (k.vk == VK_PROCESSKEY) return true; /* the IME is composing */
      if (dead && !k.ntext && !app.leader_pending) return true;
      /* SendInput types a character beyond U+FFFF as two key presses */
      if (k.ntext == 1 && IS_HIGH_SURROGATE(k.text[0])) { pending_high = k.text[0]; return true; }
      if (k.ntext == 1 && IS_LOW_SURROGATE(k.text[0])) {
        if (!pending_high) return true;
        k.text[1] = k.text[0];
        k.text[0] = pending_high;
        k.ntext = 2;
      }
      pending_high = 0;
      if (app.set.hide_mouse && !is_modifier(k.vk)) SetCursor(NULL);
      if (k.vk == VK_CONTROL) app_redraw(); /* the address under the mouse lights up */
      input_key(&k);
      return true;
    }
    case WM_KEYUP:
    case WM_SYSKEYUP: {
      KeyPress k = { 0 };
      k.vk = (UINT)wp;
      k.mods = input_mods();
      k.release = true;
      input_key(&k);
      if (k.vk == VK_CONTROL) app_redraw();
      return m == WM_KEYUP; /* DefWindowProc still needs Alt releases */
    }
    case WM_CHAR: { /* no key press behind it: IME result, emoji panel, ... */
      wchar_t u = (wchar_t)wp, s[2];
      int n = 0;
      if (u >= 0xD800 && u <= 0xDBFF) { pending_high = u; return true; }
      if (u >= 0xDC00 && u <= 0xDFFF) {
        if (!pending_high) return true;
        s[n++] = pending_high;
      }
      pending_high = 0;
      s[n++] = u;
      input_text(s, n);
      return true;
    }
    case WM_SYSCHAR:
      return wp != L' '; /* no beep for Alt+letter */
    default:
      return false;
  }
}

/* ------------------------------------------------------------------ clipboard */
int input_clipboard(wchar_t *out, int cap) {
  int n = 0;
  if (cap <= 0) return 0;
  if (OpenClipboard(app.hwnd)) {
    HANDLE h = GetClipboardData(CF_UNICODETEXT);
    const wchar_t *text = h ? GlobalLock(h) : NULL;
    if (text) {
      size_t max = GlobalSize(h) / sizeof *text;
      while (n < cap - 1 && (size_t)n < max && text[n]) { out[n] = text[n]; n++; }
      GlobalUnlock(h);
    }
    CloseClipboard();
  }
  out[n] = 0;
  return n;
}

static wchar_t last_copy[4096];

const wchar_t *input_last_copy(void) { return last_copy; }

bool input_copy(Pane *p) {
  bool copied = false;
  uint8_t *utf8 = NULL;
  size_t len = 0;
  GhosttyFormatter f = NULL;
  GhosttySelection sel;
  pane_lock(p);
  if (ghostty_terminal_get(p->term, GHOSTTY_TERMINAL_DATA_SELECTION, &sel) == GHOSTTY_SUCCESS &&
      ghostty_formatter_terminal_new(NULL, &f, p->term) == GHOSTTY_SUCCESS) {
    GhosttyFormatterFormat plain = GHOSTTY_FORMATTER_FORMAT_PLAIN;
    bool yes = true;
    ghostty_formatter_set(f, GHOSTTY_FORMATTER_OPT_EMIT, &plain);
    ghostty_formatter_set(f, GHOSTTY_FORMATTER_OPT_UNWRAP, &yes);
    ghostty_formatter_set(f, GHOSTTY_FORMATTER_OPT_TRIM, &yes);
    ghostty_formatter_set(f, GHOSTTY_FORMATTER_OPT_SELECTION, &sel);
    if (ghostty_formatter_format_alloc(f, NULL, &utf8, &len) != GHOSTTY_SUCCESS) utf8 = NULL;
  }
  if (f) ghostty_formatter_free(f);
  pane_unlock(p);
  if (!utf8) return false;

  if (len && len < INT32_MAX) {
    int n = MultiByteToWideChar(CP_UTF8, 0, (const char *)utf8, (int)len, NULL, 0);
    HGLOBAL mem = n > 0 ? GlobalAlloc(GMEM_MOVEABLE, ((size_t)n + 1) * sizeof(wchar_t)) : NULL;
    wchar_t *w = mem ? GlobalLock(mem) : NULL;
    if (w) {
      MultiByteToWideChar(CP_UTF8, 0, (const char *)utf8, (int)len, w, n);
      w[n] = 0;
      if (app.scripted) {
        wcsncpy_s(last_copy, 4096, w, _TRUNCATE);
        copied = true;
      }
      GlobalUnlock(mem);
      if (!app.scripted && OpenClipboard(app.hwnd)) {
        EmptyClipboard();
        if (SetClipboardData(CF_UNICODETEXT, mem)) { mem = NULL; copied = true; } /* clipboard owns it now */
        CloseClipboard();
      }
      if (copied) app_toast(L"Copied");
      else app_toast(L"Could not reach the clipboard");
    }
    if (mem) GlobalFree(mem);
  }
  ghostty_free(NULL, utf8, len);
  return copied;
}

static bool bracketed(Pane *p) {
  GhosttyTerminalModeConfig m = { .mode = GHOSTTY_MODE_BRACKETED_PASTE };
  pane_lock(p);
  ghostty_terminal_get(p->term, GHOSTTY_TERMINAL_DATA_MODE, &m);
  pane_unlock(p);
  return m.value;
}

void input_paste(Pane *p) {
  if (copy_pane() == p->id) copy_end(false);
  if (p->exited || !OpenClipboard(app.hwnd)) return;
  char *text = NULL;
  uint8_t *out = NULL;
  size_t len = 0;
  HANDLE h = GetClipboardData(CF_UNICODETEXT);
  const wchar_t *w = h ? GlobalLock(h) : NULL;
  if (w) {
    size_t max = GlobalSize(h) / sizeof *w, wn = 0;
    while (wn < max && w[wn]) wn++;
    if (wn && wn < 8 * 1024 * 1024) {
      int n = WideCharToMultiByte(CP_UTF8, 0, w, (int)wn, NULL, 0, NULL, NULL);
      text = n > 0 ? malloc((size_t)n) : NULL;
      if (text) {
        WideCharToMultiByte(CP_UTF8, 0, w, (int)wn, text, n, NULL, NULL);
        for (int i = 0; i < n; i++) { /* CRLF -> LF; the encoder turns LF into Enter */
          if (text[i] == '\n' && len && text[len - 1] == '\r') len--;
          text[len++] = text[i];
        }
      }
    }
    GlobalUnlock(h);
  }
  CloseClipboard();
  if (!text || !len) goto cleanup;

  /* with bracketed paste the shell will not run anything by itself */
  if (app.set.paste_warn == PASTE_WARN_UNSAFE && !app.scripted && !ghostty_paste_is_safe(text, len) &&
      !bracketed(p)) {
    int id = p->id;
    if (app_ask(L"This text contains line breaks and the program may run them immediately.\n\nPaste anyway?",
                MB_YESNO | MB_ICONWARNING) != IDYES)
      goto cleanup;
    p = pane_by_id(id); /* its program may have ended while the dialog was up */
    if (!p || p->exited) goto cleanup;
  }

  size_t cap = len + 64, written = 0;
  out = malloc(cap);
  if (!out) goto cleanup;
  if (ghostty_paste_encode(text, len, bracketed(p), out, cap, &written) == GHOSTTY_SUCCESS && written <= cap) {
    before_typing(p);
    pane_write(p, out, written);
  }
cleanup:
  free(text);
  free(out);
}
