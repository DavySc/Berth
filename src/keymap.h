/* keymap.h - who gets a key: berth's shortcuts, the palette, search or copy
 * mode, or the program. It decides; input.c does it.
 *
 * Thread: any one at a time.  Locks: none.
 * Owns: nothing outside the Keymap it is handed. */
#ifndef BERTH_KEYMAP_H
#define BERTH_KEYMAP_H

#include <stdbool.h>

#include "actions.h"
#include "keys.h"
#include "settings.h"

typedef struct {
  bool leader_pending; /* the next key is a command, tmux style */
  /* Ctrl+W in a split, held back until the next key says whom it was for */
  bool window_pending;
  bool window_released; /* its key came up meanwhile */
  KeyPress window;
  /* Keys whose press the program did not get. Their releases are not its
   * business either (only the Kitty protocol reports releases). */
  bool kept[256];
} Keymap;

typedef struct {
  bool palette_open;
  bool in_mode; /* search or copy mode has the keyboard */
  bool split;   /* the tab shows more than one pane */
} KeyContext;

typedef enum {
  KEY_DROP,    /* nobody */
  KEY_PALETTE,
  KEY_ACTION,  /* run .action (it may be ACT_NONE) */
  KEY_MODE,    /* offer it to the mode; a key it refuses may still be a shortcut */
  KEY_PROGRAM, /* encode it for the program, then say keymap_sent */
} KeyTo;

typedef struct {
  KeyTo to;
  Action action;
  /* Ctrl+C: .action only when text is selected, else the key is the program's */
  bool needs_selection;
  /* Ctrl+Shift+Up/Down: .action only on the main screen; a full-screen program gets the key */
  bool needs_primary;
  /* KEY_PROGRAM: the program gets the held Ctrl+W (Keymap.window) first */
  bool held_first;
} KeyRoute;

KeyRoute keymap_route(Keymap *m, const Settings *s, const KeyPress *k, KeyContext at);
/* The shortcut a key stands for, for one the mode refused. KEY_DROP: none. */
KeyRoute keymap_shortcut(const Settings *s, const KeyPress *k, bool split);
/* The program got this press, so it gets the release too. */
void keymap_sent(Keymap *m, const KeyPress *k);
bool keymap_is_modifier(GhosttyKey key);

#endif
