/* keymap.c - berth's shortcuts, and the order in which a key is offered around. */
#include "keymap.h"

bool keymap_is_modifier(GhosttyKey key) {
  return key == GHOSTTY_KEY_SHIFT_LEFT || key == GHOSTTY_KEY_CONTROL_LEFT || key == GHOSTTY_KEY_ALT_LEFT ||
         key == GHOSTTY_KEY_META_LEFT || key == GHOSTTY_KEY_META_RIGHT;
}

/* An arrow as 0..3 (left, up, right, down), or -1. */
static int arrow(GhosttyKey key) {
  return key == GHOSTTY_KEY_ARROW_LEFT ? 0 : key == GHOSTTY_KEY_ARROW_UP ? 1
       : key == GHOSTTY_KEY_ARROW_RIGHT ? 2 : key == GHOSTTY_KEY_ARROW_DOWN ? 3 : -1;
}

/* Works in every keybinding style. */
static Action common(const KeyPress *k, bool ctrl, bool shift, bool alt) {
  GhosttyKey key = k->key;
  if (ctrl && shift && !alt) {
    switch (key) {
      case GHOSTTY_KEY_P: return ACT_PALETTE;
      case GHOSTTY_KEY_C: return ACT_COPY;
      case GHOSTTY_KEY_V: return ACT_PASTE;
      case GHOSTTY_KEY_B: return ACT_FLIP_LAST;
      case GHOSTTY_KEY_S: return ACT_SAVE;
      case GHOSTTY_KEY_F: return ACT_FIND;
      case GHOSTTY_KEY_X: return ACT_COPY_MODE;
      case GHOSTTY_KEY_HOME: return ACT_SCROLL_TOP;
      case GHOSTTY_KEY_END: return ACT_SCROLL_BOTTOM;
      case GHOSTTY_KEY_U: return ACT_UNDO_CLOSE;
      case GHOSTTY_KEY_K: return ACT_TASKS;
      case GHOSTTY_KEY_ARROW_UP: return ACT_PROMPT_PREV;
      case GHOSTTY_KEY_ARROW_DOWN: return ACT_PROMPT_NEXT;
      default: break;
    }
  }
  if (ctrl && !shift && !alt) {
    if (key == GHOSTTY_KEY_EQUAL || key == GHOSTTY_KEY_NUMPAD_ADD) return ACT_FONT_BIGGER;
    if (key == GHOSTTY_KEY_MINUS || key == GHOSTTY_KEY_NUMPAD_SUBTRACT) return ACT_FONT_SMALLER;
    if (key == GHOSTTY_KEY_DIGIT_0) return ACT_FONT_RESET;
  }
  if (!ctrl && !shift && !alt && key == GHOSTTY_KEY_F11) return ACT_FULLSCREEN;
  if (shift && !ctrl && !alt) {
    if (key == GHOSTTY_KEY_PAGE_UP) return ACT_SCROLL_PAGE_UP;
    if (key == GHOSTTY_KEY_PAGE_DOWN) return ACT_SCROLL_PAGE_DOWN;
    if (key == GHOSTTY_KEY_INSERT) return ACT_PASTE;
  }
  return ACT_NONE;
}

/* The shortcuts of the style without a leader key. */
static Action direct(const KeyPress *k, bool ctrl, bool shift, bool alt, bool split) {
  GhosttyKey key = k->key;
  if (ctrl && shift && !alt) {
    switch (key) {
      case GHOSTTY_KEY_T: return ACT_NEW_TAB;
      case GHOSTTY_KEY_W: return ACT_CLOSE_PANE;
      case GHOSTTY_KEY_D: return ACT_SPLIT_RIGHT;
      case GHOSTTY_KEY_E: return ACT_SPLIT_DOWN;
      case GHOSTTY_KEY_Z: return ACT_ZOOM;
      case GHOSTTY_KEY_R: return ACT_RENAME_TAB;
      case GHOSTTY_KEY_J: return ACT_ATTENTION;
      case GHOSTTY_KEY_TAB: return ACT_PREV_TAB;
      default: break;
    }
  }
  if (ctrl && !shift && !alt && key == GHOSTTY_KEY_TAB) return ACT_NEXT_TAB;
  if (ctrl && alt && !shift) {
    if (key == GHOSTTY_KEY_ARROW_LEFT) return ACT_FOCUS_BACK;
    if (key == GHOSTTY_KEY_ARROW_RIGHT) return ACT_FOCUS_FORWARD;
  }
  if (alt && !ctrl) {
    int a = arrow(key);
    if (split && a >= 0) { /* otherwise the shell gets Alt+arrows */
      static const Action focus[] = { ACT_FOCUS_LEFT, ACT_FOCUS_UP, ACT_FOCUS_RIGHT, ACT_FOCUS_DOWN };
      static const Action size[] = { ACT_RESIZE_LEFT, ACT_RESIZE_UP, ACT_RESIZE_RIGHT, ACT_RESIZE_DOWN };
      return shift ? size[a] : focus[a];
    }
    if (!shift && key >= GHOSTTY_KEY_DIGIT_1 && key <= GHOSTTY_KEY_DIGIT_9)
      return (Action)(ACT_TAB_1 + (key - GHOSTTY_KEY_DIGIT_1));
  }
  return ACT_NONE;
}

KeyRoute keymap_shortcut(const Settings *s, const KeyPress *k, bool split) {
  bool ctrl = (k->mods & GHOSTTY_MODS_CTRL) != 0, shift = (k->mods & GHOSTTY_MODS_SHIFT) != 0;
  bool alt = (k->mods & GHOSTTY_MODS_ALT) != 0;
  Action a = common(k, ctrl, shift, alt);
  if (ctrl && !shift && !alt) {
    if (k->key == GHOSTTY_KEY_C && s->ctrl_c) return (KeyRoute){ .to = KEY_ACTION, .action = ACT_COPY, .needs_selection = true };
    if (k->key == GHOSTTY_KEY_V && s->ctrl_v) a = ACT_PASTE;
  }
  if (a == ACT_NONE && s->keys == KEYS_DIRECT) a = direct(k, ctrl, shift, alt, split);
  return (KeyRoute){ .to = a == ACT_NONE ? KEY_DROP : KEY_ACTION, .action = a,
                     .needs_primary = a == ACT_PROMPT_PREV || a == ACT_PROMPT_NEXT };
}

static bool is_leader(const Settings *s, const KeyPress *k) {
  if (!(k->mods & GHOSTTY_MODS_CTRL) || (k->mods & (GHOSTTY_MODS_ALT | GHOSTTY_MODS_SHIFT))) return false;
  return (s->keys == KEYS_LEADER_B && k->key == GHOSTTY_KEY_B) ||
         (s->keys == KEYS_LEADER_A && k->key == GHOSTTY_KEY_A) ||
         (s->keys == KEYS_LEADER_SPACE && k->key == GHOSTTY_KEY_SPACE);
}

/* The character a key after a prefix stands for. Characters come from the layout. */
static wchar_t command_char(const KeyPress *k) {
  wchar_t c = k->ntext ? k->text[0] : 0;
  /* a dead key (US-International quotes) produces no text: fall back to the key */
  if (!c && k->key == GHOSTTY_KEY_QUOTE) c = (k->mods & GHOSTTY_MODS_SHIFT) ? L'"' : L'\'';
  if (!c && k->key >= GHOSTTY_KEY_A && k->key <= GHOSTTY_KEY_Z) c = (wchar_t)(L'a' + (k->key - GHOSTTY_KEY_A));
  if (c >= 1 && c <= 26) c = (wchar_t)(L'a' + c - 1); /* Ctrl still held */
  return c;
}

/* The key after the leader, tmux style. */
static Action after_leader(const KeyPress *k) {
  static const Action focus[] = { ACT_FOCUS_LEFT, ACT_FOCUS_UP, ACT_FOCUS_RIGHT, ACT_FOCUS_DOWN };
  if (arrow(k->key) >= 0) return focus[arrow(k->key)];
  wchar_t c = command_char(k);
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
    case L',': return ACT_RENAME_TAB;
    case L'a': return ACT_ATTENTION;
    case L'u': return ACT_UNDO_CLOSE;
    case L't': return ACT_TASKS;
    case L'{': return ACT_PROMPT_PREV;
    case L'}': return ACT_PROMPT_NEXT;
    case L'<': return ACT_FOCUS_BACK;
    case L'>': return ACT_FOCUS_FORWARD;
    case L':': return ACT_PALETTE;
    case L']': return ACT_PASTE;
    case L'[': return ACT_COPY_MODE;
    case L'/': return ACT_FIND;
    default: return ACT_NONE;
  }
}

static KeyRoute to(KeyTo who) { return (KeyRoute){ .to = who }; }

static bool is_window_key(const KeyPress *k) {
  return k->key == GHOSTTY_KEY_W && (k->mods & GHOSTTY_MODS_CTRL) &&
         !(k->mods & (GHOSTTY_MODS_ALT | GHOSTTY_MODS_SHIFT));
}

/* The key after Ctrl+W, vim style: h j k l move between panes (Ctrl may stay
 * down). A second Ctrl+W sends one to the program. Anything else was meant for
 * the program from the start, so it gets both. */
static KeyRoute after_window_key(const KeyPress *k) {
  if (is_window_key(k)) return to(KEY_PROGRAM);
  if (!(k->mods & (GHOSTTY_MODS_ALT | GHOSTTY_MODS_SHIFT))) {
    switch (command_char(k)) {
      case L'h': return (KeyRoute){ .to = KEY_ACTION, .action = ACT_FOCUS_LEFT };
      case L'j': return (KeyRoute){ .to = KEY_ACTION, .action = ACT_FOCUS_DOWN };
      case L'k': return (KeyRoute){ .to = KEY_ACTION, .action = ACT_FOCUS_UP };
      case L'l': return (KeyRoute){ .to = KEY_ACTION, .action = ACT_FOCUS_RIGHT };
      default: break;
    }
  }
  return (KeyRoute){ .to = KEY_PROGRAM, .held_first = true };
}

KeyRoute keymap_route(Keymap *m, const Settings *s, const KeyPress *k, KeyContext at) {
  if (k->release) {
    if (m->window_pending && k->vk == m->window.vk) m->window_released = true;
    if (k->vk < 256 && m->kept[k->vk]) { m->kept[k->vk] = false; return to(KEY_DROP); }
    return to(at.palette_open || at.in_mode ? KEY_DROP : KEY_PROGRAM);
  }
  if (k->vk < 256) m->kept[k->vk] = true; /* until keymap_sent */
  if (at.palette_open || at.in_mode) m->window_pending = false; /* opened with the mouse meanwhile */
  if (at.palette_open) return to(KEY_PALETTE);
  if (m->window_pending) {
    if (keymap_is_modifier(k->key)) return to(KEY_DROP); /* Ctrl, let go or pressed again */
    m->window_pending = false;
    return after_window_key(k);
  }
  if (m->leader_pending) {
    if (keymap_is_modifier(k->key)) return to(KEY_DROP); /* Shift for the next character */
    m->leader_pending = false;
    if (is_leader(s, k)) return to(at.in_mode ? KEY_DROP : KEY_PROGRAM); /* leader twice sends it through */
    return (KeyRoute){ .to = KEY_ACTION, .action = after_leader(k) };
  }
  if (s->keys != KEYS_DIRECT && is_leader(s, k)) {
    m->leader_pending = true;
    return to(KEY_DROP);
  }
  if (at.in_mode) return to(KEY_MODE);
  if (s->vim_panes && at.split && is_window_key(k)) {
    m->window_pending = true;
    m->window_released = false;
    m->window = *k;
    return to(KEY_DROP);
  }
  KeyRoute r = keymap_shortcut(s, k, at.split);
  return r.to == KEY_DROP ? to(KEY_PROGRAM) : r;
}

void keymap_sent(Keymap *m, const KeyPress *k) {
  if (!k->release && k->vk < 256) m->kept[k->vk] = false;
}
