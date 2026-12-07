#include "term.h"
#include "text.h"
#include "theme.h"

static GhosttyColorRgb rgb_of(uint32_t c) {
  return (GhosttyColorRgb){ (uint8_t)(c >> 16), (uint8_t)(c >> 8), (uint8_t)c };
}

void term_apply_settings(GhosttyTerminal t, const Settings *s, bool cursor_too) {
  const Theme *th = theme_get(s->theme);
  GhosttyColorRgb fg = rgb_of(th->fg), bg = rgb_of(th->bg), cur = rgb_of(th->cursor);
  GhosttyColorRgb pal[256];
  /* berth draws no images, so it must not tell programs that it can: with the
   * bundled ConPTY their Kitty graphics queries now reach the terminal. */
  uint64_t no_images = 0;
  ghostty_terminal_set(t, GHOSTTY_TERMINAL_OPT_KITTY_IMAGE_STORAGE_LIMIT, &no_images);
  ghostty_color_palette_default(pal);
  for (int i = 0; i < 16; i++) pal[i] = rgb_of(th->ansi[i]);
  GhosttyCursorStyle style = s->cursor_style == CUR_BAR ? GHOSTTY_CURSOR_STYLE_BAR
                           : s->cursor_style == CUR_UNDERLINE ? GHOSTTY_CURSOR_STYLE_UNDERLINE
                           : s->cursor_style == CUR_HOLLOW ? GHOSTTY_CURSOR_STYLE_BLOCK_HOLLOW
                           : GHOSTTY_CURSOR_STYLE_BLOCK;
  bool blink = s->cursor_blink != 0;
  ghostty_terminal_set(t, GHOSTTY_TERMINAL_OPT_COLOR_FOREGROUND, &fg);
  ghostty_terminal_set(t, GHOSTTY_TERMINAL_OPT_COLOR_BACKGROUND, &bg);
  ghostty_terminal_set(t, GHOSTTY_TERMINAL_OPT_COLOR_CURSOR, &cur);
  ghostty_terminal_set(t, GHOSTTY_TERMINAL_OPT_COLOR_PALETTE, pal);
  ghostty_terminal_set(t, GHOSTTY_TERMINAL_OPT_DEFAULT_CURSOR_STYLE, &style);
  ghostty_terminal_set(t, GHOSTTY_TERMINAL_OPT_DEFAULT_CURSOR_BLINK, &blink);
  /* DECSCUSR 0 re-applies the new default to the live cursor. It goes into the
   * same stream as the program's output, so only between two of its sequences:
   * anywhere else it would cut one in half and the rest would print as text.
   * A terminal caught mid-sequence takes the new cursor at its next reset. */
  bool ground = false;
  if (cursor_too && ghostty_terminal_get(t, GHOSTTY_TERMINAL_DATA_VT_GROUND, &ground) == GHOSTTY_SUCCESS && ground)
    ghostty_terminal_vt_write(t, (const uint8_t *)"\x1b[0 q", 5);
}

void term_apply_scrollback(GhosttyTerminal t, const Settings *s) {
  static const size_t lines[] = { 1000, 10000, 100000, 0 };
  size_t max_lines = lines[s->scrollback >= 0 && s->scrollback < 4 ? s->scrollback : 1];
  size_t max_bytes = max_lines ? (size_t)64 * 1024 * 1024 : 0; /* library default is only 10 kB */
  ghostty_terminal_set(t, GHOSTTY_TERMINAL_OPT_SCROLLBACK_MAX_BYTES, &max_bytes);
  if (max_lines) ghostty_terminal_set(t, GHOSTTY_TERMINAL_OPT_SCROLLBACK_MAX_LINES, &max_lines);
}

static bool status_report(const GhosttyTerminalProgramStatus *r, StatusReport *rep) {
  *rep = (StatusReport){ 0 };
  switch (r->state) {
    case GHOSTTY_PROGRAM_STATUS_STATE_IDLE: rep->state = ST_IDLE; break;
    case GHOSTTY_PROGRAM_STATUS_STATE_WORKING: rep->state = ST_WORKING; break;
    case GHOSTTY_PROGRAM_STATUS_STATE_DONE: rep->state = ST_DONE; break;
    case GHOSTTY_PROGRAM_STATUS_STATE_BLOCKED: rep->state = ST_BLOCKED; break;
    case GHOSTTY_PROGRAM_STATUS_STATE_ERROR: rep->state = ST_ERROR; break;
    case GHOSTTY_PROGRAM_STATUS_STATE_CLEAR: rep->state = ST_NONE; break;
    default: return false;
  }
  rep->kind = r->kind == GHOSTTY_PROGRAM_STATUS_KIND_PERMISSION ? SK_PERMISSION
            : r->kind == GHOSTTY_PROGRAM_STATUS_KIND_QUESTION ? SK_QUESTION
            : r->kind == GHOSTTY_PROGRAM_STATUS_KIND_AUTH ? SK_AUTH : SK_NONE;
  rep->progress = r->progress;
  rep->id = (StatusStr){ (const char *)r->id.ptr, r->id.len };
  rep->app = (StatusStr){ (const char *)r->app.ptr, r->app.len };
  rep->title = (StatusStr){ (const char *)r->title.ptr, r->title.len };
  rep->msg = (StatusStr){ (const char *)r->message.ptr, r->message.len };
  return true;
}

int term_row(GhosttyTerminal t, uint32_t y, uint32_t *cells, int cap, bool *wraps, bool *continues) {
  uint16_t cols = 0;
  if (wraps) *wraps = false;
  if (continues) *continues = false;
  if (ghostty_terminal_get(t, GHOSTTY_TERMINAL_DATA_COLS, &cols) != GHOSTTY_SUCCESS) return 0;
  int n = cols < cap ? cols : cap;
  for (int x = 0; x < n; x++) {
    GhosttyPoint pt = { .tag = GHOSTTY_POINT_TAG_SCREEN };
    pt.value.coordinate.x = (uint16_t)x;
    pt.value.coordinate.y = y;
    GhosttyGridRef ref;
    GhosttyCell cell = 0;
    uint32_t cp = 0;
    GhosttyCellWide wide = GHOSTTY_CELL_WIDE_NARROW;
    if (ghostty_terminal_grid_ref(t, pt, &ref) != GHOSTTY_SUCCESS) return x;
    if (ghostty_grid_ref_cell(&ref, &cell) == GHOSTTY_SUCCESS) {
      if (ghostty_cell_get(cell, GHOSTTY_CELL_DATA_CODEPOINT, &cp) != GHOSTTY_SUCCESS) cp = 0;
      if (ghostty_cell_get(cell, GHOSTTY_CELL_DATA_WIDE, &wide) != GHOSTTY_SUCCESS) wide = GHOSTTY_CELL_WIDE_NARROW;
    }
    cells[x] = wide == GHOSTTY_CELL_WIDE_SPACER_TAIL || wide == GHOSTTY_CELL_WIDE_SPACER_HEAD ? TERM_TAIL : cp;
    if (!x && (wraps || continues)) {
      GhosttyRow row = 0;
      if (ghostty_grid_ref_row(&ref, &row) == GHOSTTY_SUCCESS) {
        if (wraps && ghostty_row_get(row, GHOSTTY_ROW_DATA_WRAP, wraps) != GHOSTTY_SUCCESS) *wraps = false;
        if (continues && ghostty_row_get(row, GHOSTTY_ROW_DATA_WRAP_CONTINUATION, continues) != GHOSTTY_SUCCESS)
          *continues = false;
      }
    }
  }
  return n;
}

void term_program_title(const wchar_t *cmdline, wchar_t *out, int cap) {
  wchar_t end = L' ';
  if (*cmdline == L'"') { end = L'"'; cmdline++; }
  int n = 0;
  while (n < cap - 1 && cmdline[n] && cmdline[n] != end) { out[n] = cmdline[n]; n++; }
  out[n] = 0;
}

static void read_title(GhosttyTerminal t, wchar_t *out, int cap) {
  GhosttyString s = { 0 };
  if (ghostty_terminal_get(t, GHOSTTY_TERMINAL_DATA_TITLE, &s) != GHOSTTY_SUCCESS) return;
  text_utf16(s.ptr, s.len, (uint16_t *)out, cap);
}

static int progress_of(const GhosttyTerminalProgressReport *r) {
  if (r->state == GHOSTTY_TERMINAL_PROGRESS_STATE_REMOVE) return -1;
  if (r->state == GHOSTTY_TERMINAL_PROGRESS_STATE_INDETERMINATE) return 101;
  return r->progress >= 0 && r->progress <= 100 ? r->progress : 101;
}

GhosttyColorScheme term_color_scheme(const Settings *s) {
  uint32_t bg = theme_get(s->theme)->bg;
  unsigned lum = ((bg >> 16) & 255) * 3 + ((bg >> 8) & 255) * 6 + (bg & 255);
  return lum > 1280 ? GHOSTTY_COLOR_SCHEME_LIGHT : GHOSTTY_COLOR_SCHEME_DARK;
}

/* ------------------------------------------------------------------ what a program says
 * All of these run inside vt_write. */
static void changed(const TermWatch *w, TermChange what, StatusState reported) {
  if (w->changed) w->changed(w->owner, what, reported);
}

static void on_title(GhosttyTerminal t, void *ud) {
  TermWatch *w = ud;
  read_title(t, w->meta->title, PANE_TITLE_MAX);
  changed(w, TERM_TITLE, ST_NONE);
}

static void on_status(GhosttyTerminal t, void *ud, const GhosttyTerminalProgramStatus *r) {
  (void)t;
  TermWatch *w = ud;
  StatusReport rep;
  if (!status_report(r, &rep)) return;
  status_apply(&w->meta->status, &rep);
  changed(w, TERM_STATUS, rep.state);
}

static void on_progress(GhosttyTerminal t, void *ud, const GhosttyTerminalProgressReport *r) {
  (void)t;
  TermWatch *w = ud;
  w->meta->progress = progress_of(r);
  changed(w, TERM_PROGRESS, ST_NONE);
}

static void on_prompt(GhosttyTerminal t, void *ud, const GhosttyTerminalSemanticPrompt *ev) {
  (void)t;
  TermWatch *w = ud;
  if (ev->kind != GHOSTTY_SEMANTIC_PROMPT_PROMPT_START) return;
  pane_meta_end(w->meta);
  changed(w, TERM_PROMPT, ST_NONE);
}

static void on_notify(GhosttyTerminal t, void *ud, const GhosttyTerminalDesktopNotification *n) {
  (void)t; (void)n;
  TermWatch *w = ud;
  w->meta->status.unseen = true;
  changed(w, TERM_NOTIFY, ST_NONE);
}

bool term_watch(GhosttyTerminal t, TermWatch *w) {
  static const struct { GhosttyTerminalOption opt; const void *fn; } callbacks[] = {
    { GHOSTTY_TERMINAL_OPT_TITLE_CHANGED, (const void *)on_title },
    { GHOSTTY_TERMINAL_OPT_PROGRAM_STATUS, (const void *)on_status },
    { GHOSTTY_TERMINAL_OPT_PROGRESS_REPORT, (const void *)on_progress },
    { GHOSTTY_TERMINAL_OPT_SEMANTIC_PROMPT, (const void *)on_prompt },
    { GHOSTTY_TERMINAL_OPT_DESKTOP_NOTIFICATION, (const void *)on_notify },
  };
  if (ghostty_terminal_set(t, GHOSTTY_TERMINAL_OPT_USERDATA, w) != GHOSTTY_SUCCESS) return false;
  for (size_t i = 0; i < sizeof callbacks / sizeof callbacks[0]; i++)
    if (ghostty_terminal_set(t, callbacks[i].opt, callbacks[i].fn) != GHOSTTY_SUCCESS) return false;
  return true;
}
