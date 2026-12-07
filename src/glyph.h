/* glyph.h - fonts, and the cache that rasterizes each glyph once into the atlas. */
#ifndef GLYPH_H
#define GLYPH_H

#include <stdbool.h>
#include <stdint.h>

typedef struct {
  uint16_t u, v, w, h; /* place in the atlas; w == 0 means nothing to draw */
  int16_t ox, oy;      /* from the cell's (or pen's) top left corner */
  int16_t advance;     /* UI text only */
} Glyph;

/* A terminal cell's content. style: bit 0 bold, bit 1 italic. cells: 1 or 2. */
const Glyph *glyph_cell(const uint32_t *cps, int n, int style, int cells);
const Glyph *glyph_ui(uint32_t cp, bool bold); /* proportional chrome font */
const Glyph *glyph_dot(int diameter);

/* The atlas ran out of room: call glyph_reset() and build the frame again. */
bool glyph_overflowed(void);
void glyph_reset(void);

int glyph_underline_y(void);
int glyph_ui_height(void);

#endif
