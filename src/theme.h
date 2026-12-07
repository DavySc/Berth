/* theme.h - color themes. Colors are 0xRRGGBB.
 *
 * Thread: any; constant data.  Locks: none.  Owns: nothing. */
#ifndef BERTH_THEME_H
#define BERTH_THEME_H

#include <stdint.h>

typedef struct {
  const char *name;
  uint32_t bg, fg, cursor, selection, accent;
  uint32_t ansi[16];
} Theme;

int theme_count(void);
const Theme *theme_get(int i); /* out of range gives theme 0 */

#endif
