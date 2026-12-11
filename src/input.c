/* input.c - the keyboard: keymap.h says who gets a key, and keys for the
 * program go through ghostty's encoder. Also copy and paste. */
#include "input.h"
#include "app.h"
#include "modes.h"
#include "pointer.h"
#include "text.h"
#include <stdlib.h>
#include <string.h>

static GhosttyKeyEncoder encoder;
static GhosttyKeyEvent event;
static wchar_t pending_high; /* UTF-16 high surrogate waiting for its pair */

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
  keymap_sent(&app.keys, k);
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
  pane_lock(p);
  bool has = select_any(p->term);
  pane_unlock(p);
  return has;
}

static bool on_alternate_screen(Pane *p) {
  GhosttyTerminalScreen screen = GHOSTTY_TERMINAL_SCREEN_PRIMARY;
  pane_lock(p);
  ghostty_terminal_get(p->term, GHOSTTY_TERMINAL_DATA_ACTIVE_SCREEN, &screen);
  pane_unlock(p);
  return screen == GHOSTTY_TERMINAL_SCREEN_ALTERNATE;
}

/* Search or copy mode has the keyboard: nothing goes to the program. */
static bool in_mode(void) { return find_shown() || copy_pane(); }

static void to_program(Pane *p, const KeyPress *k) {
  if (p && !in_mode()) encode_to_pane(p, k);
}

/* A shortcut's action, unless it wanted a selection and there is none. */
static bool act(const KeyRoute *r, Pane *p) {
  if (r->needs_selection && !(p && has_selection(p))) return false;
  if (r->needs_primary && (!p || on_alternate_screen(p))) return false;
  action_run(r->action);
  return true;
}

void input_key(const KeyPress *given) {
  KeyPress k = *given;
  k.key = key_of(k.vk);
  modes_check();
  Pane *p = focused_pane();
  KeyContext at = { app.palette.open, in_mode(), app.ntabs && layout_count(&cur_tab()->layout) > 1 };
  bool led = app.keys.leader_pending || app.keys.window_pending;
  KeyRoute r = keymap_route(&app.keys, &app.set, &k, at);
  switch (r.to) {
    case KEY_DROP: break;
    case KEY_PALETTE: palette_key(&k); break;
    case KEY_PROGRAM:
      if (r.held_first) {
        KeyPress held = app.keys.window;
        to_program(p, &held);
        held.release = true; /* its own release was kept back with it */
        if (app.keys.window_released) to_program(p, &held);
      }
      to_program(p, &k);
      break;
    case KEY_ACTION:
      if (!act(&r, p)) to_program(p, &k);
      break;
    case KEY_MODE: {
      if (find_shown() ? find_key(&k) : copy_key(&k)) break;
      KeyRoute shortcut = keymap_shortcut(&app.set, &k, at.split);
      if (shortcut.to == KEY_ACTION) act(&shortcut, p);
      break;
    }
  }
  if (led || app.keys.leader_pending || app.keys.window_pending) app_redraw(); /* the status bar shows it */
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
      if (s[i] == L'\r') { k.vk = VK_RETURN; k.key = GHOSTTY_KEY_ENTER; k.ntext = 0; }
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
      if (dead && !k.ntext && !app.keys.leader_pending && !app.keys.window_pending) return true;
      /* SendInput types a character beyond U+FFFF as two key presses */
      if (k.ntext == 1 && IS_HIGH_SURROGATE(k.text[0])) { pending_high = k.text[0]; return true; }
      if (k.ntext == 1 && IS_LOW_SURROGATE(k.text[0])) {
        if (!pending_high) return true;
        k.text[1] = k.text[0];
        k.text[0] = pending_high;
        k.ntext = 2;
      }
      pending_high = 0;
      if (app.set.hide_mouse && !keymap_is_modifier(key_of(k.vk))) SetCursor(NULL);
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

void input_insert_paths(Pane *p, const wchar_t *const *paths, int n) {
  static wchar_t line[8192];
  static char utf8[3 * 8192];
  static uint8_t out[3 * 8192 + 64];
  size_t len = 0;
  int refused = 0;
  if (p->exited) return;
  for (int i = 0; i < n; i++) {
    /* room is kept for the space after it */
    if (!text_quote_path((const uint16_t *)paths[i], (uint16_t *)line + len, _countof(line) - len - 1)) {
      refused++;
      continue;
    }
    len += wcslen(line + len);
    line[len++] = L' ';
  }
  if (refused) app_toast(L"%d path%ls too long or unsafe to type; not inserted", refused, refused == 1 ? L"" : L"s");
  int bytes = len ? WideCharToMultiByte(CP_UTF8, 0, line, (int)len, utf8, sizeof utf8, NULL, NULL) : 0;
  size_t written = 0;
  if (bytes <= 0 || ghostty_paste_encode(utf8, (size_t)bytes, bracketed(p), out, sizeof out, &written) !=
                        GHOSTTY_SUCCESS || written > sizeof out)
    return;
  before_typing(p);
  pane_write(p, out, written);
}

void input_paste(Pane *p) {
  if (copy_pane() == p->id) copy_end(false);
  /* a scripted window never touches the real clipboard: it pastes what it copied */
  bool real = !app.scripted;
  if (p->exited || (real && !OpenClipboard(app.hwnd))) return;
  char *text = NULL;
  uint8_t *out = NULL;
  size_t len = 0;
  HANDLE h = real ? GetClipboardData(CF_UNICODETEXT) : NULL;
  const wchar_t *w = !real ? last_copy : h ? GlobalLock(h) : NULL;
  if (w) {
    size_t max = real ? GlobalSize(h) / sizeof *w : _countof(last_copy), wn = 0;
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
    if (real) GlobalUnlock(h);
  }
  if (real) CloseClipboard();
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
