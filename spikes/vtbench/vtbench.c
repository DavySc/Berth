#define _POSIX_C_SOURCE 200809L
/* vtbench.c — libghostty-vt throughput + render-state walk cost on Windows x64.
 *
 *   vtbench.exe [file]        feed `file` (or a synthetic workload) through the terminal
 *   vtbench.exe --help
 *
 * Measures, per workload:
 *   parse   : ghostty_terminal_vt_write() only, 64 KiB chunks (like a pty read)
 *   frame   : after each chunk, ghostty_render_state_update() + a full walk of every
 *             dirty row's cells (grapheme length, fg, bg) — the work a renderer does
 *             before it can build vertex data. Reports µs per frame and cells/frame.
 * Plain C11. No allocation in the timed loops. Every API result is checked.
 */
#include <ghostty/vt.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
static double now_s(void) { LARGE_INTEGER f, c; QueryPerformanceFrequency(&f); QueryPerformanceCounter(&c); return (double)c.QuadPart / (double)f.QuadPart; }
#else
#include <time.h>
static double now_s(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (double)t.tv_sec + (double)t.tv_nsec * 1e-9; }
#endif

#define CHUNK (64u * 1024u)
#define TARGET_BYTES (64u * 1024u * 1024u)
#define COLS 120
#define ROWS 40

#define CHECK(expr) do { GhosttyResult r_ = (expr); if (r_ != GHOSTTY_SUCCESS) { \
    fprintf(stderr, "%s:%d: %s failed (%d)\n", __FILE__, __LINE__, #expr, (int)r_); exit(2); } } while (0)

typedef struct { uint8_t *p; size_t n; } Buf;

static Buf buf_alloc(size_t n) { Buf b = { malloc(n), 0 }; if (!b.p) { fputs("oom\n", stderr); exit(2); } return b; }
static void buf_cat(Buf *b, size_t cap, const char *s, size_t n) { if (b->n + n > cap) return; memcpy(b->p + b->n, s, n); b->n += n; }

static Buf make_plain(void) {
  size_t cap = 1u << 20; Buf b = buf_alloc(cap); char line[160];
  for (int i = 0; i < 2000; i++) { int n = snprintf(line, sizeof line, "The quick brown fox jumps over the lazy dog 0123456789 line %d\r\n", i); buf_cat(&b, cap, line, (size_t)n); }
  return b;
}
static Buf make_sgr(void) {
  size_t cap = 1u << 20; Buf b = buf_alloc(cap); char line[200];
  for (int i = 0; i < 2000; i++) { int n = snprintf(line, sizeof line, "\x1b[38;2;%d;100;200m\x1b[1mcolored\x1b[0m \x1b[48;5;%dmtext\x1b[0m more text here\r\n", i % 256, i % 256); buf_cat(&b, cap, line, (size_t)n); }
  return b;
}
static Buf read_file(const char *path) {
  FILE *f = fopen(path, "rb"); if (!f) { perror(path); exit(2); }
  fseek(f, 0, SEEK_END); long sz = ftell(f); fseek(f, 0, SEEK_SET);
  if (sz <= 0) { fprintf(stderr, "%s: empty\n", path); exit(2); }
  Buf b = buf_alloc((size_t)sz); b.n = fread(b.p, 1, (size_t)sz, f); fclose(f); return b;
}

static void run(const char *name, Buf data) {
  GhosttyTerminal t; CHECK(ghostty_terminal_new(NULL, &t, COLS, ROWS));
  GhosttyRenderState rs; CHECK(ghostty_render_state_new(NULL, &rs));
  GhosttyRenderStateRowIterator it; CHECK(ghostty_render_state_row_iterator_new(NULL, &it));
  GhosttyRenderStateRowCells cells; CHECK(ghostty_render_state_row_cells_new(NULL, &cells));

  /* pass 1: parse only */
  size_t total = 0; double t0 = now_s();
  while (total < TARGET_BYTES) {
    for (size_t o = 0; o < data.n; o += CHUNK) { size_t n = data.n - o < CHUNK ? data.n - o : CHUNK; ghostty_terminal_vt_write(t, data.p + o, n); }
    total += data.n;
  }
  double parse_s = now_s() - t0;

  /* pass 2: parse + render-state walk per chunk ("frame") */
  ghostty_terminal_reset(t);
  total = 0; uint64_t frames = 0, cells_seen = 0, rows_seen = 0, sink = 0; double walk_s = 0;
  t0 = now_s();
  while (total < TARGET_BYTES) {
    for (size_t o = 0; o < data.n; o += CHUNK) {
      size_t n = data.n - o < CHUNK ? data.n - o : CHUNK;
      ghostty_terminal_vt_write(t, data.p + o, n);
      double w0 = now_s();
      CHECK(ghostty_render_state_update(rs, t));
      CHECK(ghostty_render_state_get(rs, GHOSTTY_RENDER_STATE_DATA_ROW_ITERATOR, &it));
      uint16_t y;
      while (ghostty_render_state_row_iterator_next_dirty(it, &y)) {
        CHECK(ghostty_render_state_row_get(it, GHOSTTY_RENDER_STATE_ROW_DATA_CELLS, &cells));
        rows_seen++;
        while (ghostty_render_state_row_cells_next(cells)) {
          uint32_t glen = 0; GhosttyColorRgb c = {0};
          if (ghostty_render_state_row_cells_get(cells, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_GRAPHEMES_LEN, &glen) == GHOSTTY_SUCCESS) sink += glen;
          if (ghostty_render_state_row_cells_get(cells, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_FG_COLOR, &c) == GHOSTTY_SUCCESS) sink += c.r + c.g + c.b;
          if (ghostty_render_state_row_cells_get(cells, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_BG_COLOR, &c) == GHOSTTY_SUCCESS) sink += c.r + c.g + c.b;
          cells_seen++;
        }
      }
      GhosttyRenderStateDirty clean = GHOSTTY_RENDER_STATE_DIRTY_FALSE;
      CHECK(ghostty_render_state_set(rs, GHOSTTY_RENDER_STATE_OPT_DIRTY, &clean));
      walk_s += now_s() - w0; frames++;
    }
    total += data.n;
  }
  double full_s = now_s() - t0;

  printf("%-12s parse %8.1f MiB/s | with walk %8.1f MiB/s | frames %llu, %.1f us/frame walk, %.0f cells/frame (%llu)\n",
         name, (double)TARGET_BYTES / 1048576.0 / parse_s, (double)total / 1048576.0 / full_s,
         (unsigned long long)frames, walk_s / (double)frames * 1e6, (double)cells_seen / (double)frames,
         (unsigned long long)(sink & 1));
  (void)rows_seen;
  ghostty_render_state_row_cells_free(cells); ghostty_render_state_row_iterator_free(it);
  ghostty_render_state_free(rs); ghostty_terminal_free(t);
}

int main(int argc, char **argv) {
  if (argc > 1 && !strcmp(argv[1], "--help")) { puts("usage: vtbench [file]"); return 0; }
  printf("libghostty-vt %s, grid %dx%d, chunk %u KiB\n", GHOSTTY_VT_VERSION, COLS, ROWS, CHUNK / 1024);
  if (argc > 1) { Buf d = read_file(argv[1]); run(argv[1], d); free(d.p); return 0; }
  Buf p = make_plain(); run("plain", p); free(p.p);
  Buf s = make_sgr();   run("sgr-heavy", s); free(s.p);
  return 0;
}
