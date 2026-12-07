/* keys.h - one key going down or up, as everything above the window sees it.
 *
 * Thread: -.  Locks: -.  Owns: nothing. */
#ifndef BERTH_KEYS_H
#define BERTH_KEYS_H

#include <ghostty/vt.h>
#include <stdbool.h>
#include <stddef.h> /* wchar_t; <wchar.h> would have to follow windows.h */
#include <stdint.h>

typedef struct {
  uint32_t vk;      /* the Windows virtual-key number, for input.c and the palette */
  GhosttyKey key;   /* which key, for everyone else; input.c fills it in */
  GhosttyMods mods;
  wchar_t text[8];  /* what the keyboard layout produced, may be empty */
  int ntext;
  bool repeat, release;
} KeyPress;

#endif
