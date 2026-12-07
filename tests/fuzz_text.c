/* libFuzzer target for text.c: everything in it reads bytes a program chose. */
#include "../src/text.h"
#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
  if (size < 2) return 0;
  static uint32_t cells[512];
  int n = (int)(size - 2 < 512 ? size - 2 : 512);
  /* mostly ASCII, with a few high codepoints */
  for (int i = 0; i < n; i++)
    cells[i] = data[2 + i] < 0xF0 ? data[2 + i] : 0x2000u * (data[2 + i] - 0xEFu);
  int at = (int)data[0] - 4, start = -7, end = -7;
  if (text_url_at(cells, n, at, &start, &end) && !(start >= 0 && start <= at && at < end && end <= n)) abort();
  for (int m = WORD_NEXT; m <= WORD_END; m++) {
    int x = (int)data[1] - 4;
    int to = text_word(cells, n, x, (WordMove)m);
    if (to < -1 || to >= n) abort();
    /* motions move: otherwise a key press would do nothing for ever */
    if (to >= 0 && (m == WORD_PREV ? to >= x : to <= x)) abort();
  }

  char out[64];
  size_t cap = (size_t)data[0] % sizeof out;
  char *exact = malloc(cap ? cap : 1);
  if (!exact) return 0;
  if (text_folder((const char *)data + 2, size - 2, "pc", exact, cap)) {
    size_t len = strlen(exact);
    if (len + 1 > cap || len < 3 || exact[1] != ':' || exact[2] != '\\' || strchr(exact, '"')) abort();
  }
  free(exact);

  /* the bytes as a path and as a command line, both exactly sized */
  static uint16_t path[256];
  size_t chars = size - 2 < 255 ? size - 2 : 255;
  for (size_t i = 0; i < chars; i++)
    path[i] = data[2 + i] < 0xE0 ? data[2 + i] : (uint16_t)(0x2000 + data[2 + i] - 0xE0);
  path[chars] = 0;
  size_t quote_cap = 1 + (size_t)data[0] * 2;
  uint16_t *quoted = malloc(quote_cap * sizeof *quoted);
  if (!quoted) return 0;
  if (text_quote_path(path, quoted, quote_cap)) {
    size_t len = 0;
    while (len < quote_cap && quoted[len]) len++;
    if (len == quote_cap || !len) abort();
    /* whatever opens a quote closes it, and nothing in between does */
    if (quoted[0] == '"')
      for (size_t i = 1; i < len; i++)
        if ((quoted[i] == '"') != (i == len - 1)) abort();
  }
  free(quoted);
  const uint16_t *rest = text_after_dashes(path);
  if (rest && !(rest > path && rest < path + chars && *rest && *rest != ' ')) abort();

  int room = 1 + data[1] % 32; /* exactly sized, so an overrun is seen */
  uint16_t *wide = malloc((size_t)room * sizeof *wide);
  if (!wide) return 0;
  int units = text_utf16(data + 2, size - 2, wide, room);
  if (units < 0 || units >= room || wide[units]) abort();
  /* never half a surrogate pair, whatever the bytes were */
  for (int i = 0; i < units; i++) {
    bool high = wide[i] >= 0xD800 && wide[i] <= 0xDBFF, low = wide[i] >= 0xDC00 && wide[i] <= 0xDFFF;
    if (low || (high && (i + 1 >= units || wide[i + 1] < 0xDC00 || wide[i + 1] > 0xDFFF))) abort();
    if (high) i++;
  }
  free(wide);
  return 0;
}
