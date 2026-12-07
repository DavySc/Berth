/* render.c - GDI renderer: panes, tab bar, status bar, overlay.
 * Chosen for readability. A D3D11 glyph atlas is the performance milestone. */
#include "berth.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ colors */
static COLORREF cref(uint32_t c) { return RGB((c >> 16) & 255, (c >> 8) & 255, c & 255); }
static COLORREF from_rgb(GhosttyColorRgb c) { return RGB(c.r, c.g, c.b); }

/* t percent of the way from a to b */
static COLORREF mix(COLORREF a, COLORREF b, int t) {
  return RGB((GetRValue(a) * (100 - t) + GetRValue(b) * t) / 100,
             (GetGValue(a) * (100 - t) + GetGValue(b) * t) / 100,
             (GetBValue(a) * (100 - t) + GetBValue(b) * t) / 100);
}

static void fill(HDC dc, int x, int y, int w, int h, COLORREF c) {
  if (w <= 0 || h <= 0) return;
  RECT r = { x, y, x + w, y + h };
  SetBkColor(dc, c);
  ExtTextOutW(dc, 0, 0, ETO_OPAQUE, &r, L"", 0, NULL);
}

static void frame(HDC dc, Box b, int t, COLORREF c) {
  fill(dc, b.x, b.y, b.w, t, c);
  fill(dc, b.x, b.y + b.h - t, b.w, t, c);
  fill(dc, b.x, b.y, t, b.h, c);
  fill(dc, b.x + b.w - t, b.y, t, b.h, c);
}

/* ------------------------------------------------------------------ fonts */
static const char *const font_candidates[] = {
  "Cascadia Mono", "Cascadia Code", "Consolas", "JetBrains Mono", "Fira Code", "Fira Mono",
  "Hack", "Source Code Pro", "IBM Plex Mono", "Iosevka", "DejaVu Sans Mono", "Ubuntu Mono",
  "Lucida Console", "Courier New",
};
#define NCANDIDATES ((int)(sizeof font_candidates / sizeof font_candidates[0]))
static const char *installed[NCANDIDATES];
static int ninstalled;

static const wchar_t *const fallback_faces[] = { L"Segoe UI Symbol", L"Segoe UI Emoji", L"MS Gothic", L"Malgun Gothic" };
#define NFALLBACK ((int)(sizeof fallback_faces / sizeof fallback_faces[0]))

static HFONT fonts[4];           /* bit 0 bold, bit 1 italic */
static HFONT fallbacks[NFALLBACK];
static HFONT ui_font, ui_bold;
static wchar_t face[LF_FACESIZE];
static int text_dy, underline_y;
static uint8_t glyph_font[65536]; /* 0 unknown, 1 primary, 2+n fallback n */

static int CALLBACK found_font(const LOGFONTW *lf, const TEXTMETRICW *tm, DWORD type, LPARAM found) {
  (void)lf; (void)tm; (void)type;
  *(bool *)found = true;
  return 0;
}

void render_init_fonts(void) {
  HDC dc = GetDC(NULL);
  ninstalled = 0;
  for (int i = 0; i < NCANDIDATES; i++) {
    LOGFONTW lf = { 0 };
    lf.lfCharSet = DEFAULT_CHARSET;
    MultiByteToWideChar(CP_UTF8, 0, font_candidates[i], -1, lf.lfFaceName, LF_FACESIZE);
    bool found = false;
    EnumFontFamiliesExW(dc, &lf, found_font, (LPARAM)&found, 0);
    if (found) installed[ninstalled++] = font_candidates[i];
  }
  ReleaseDC(NULL, dc);
  if (!ninstalled) installed[ninstalled++] = "Consolas";
  settings_set_fonts(installed, ninstalled);
}

static HFONT make_font(const wchar_t *name, int px, int weight, bool italic, DWORD quality) {
  return CreateFontW(-px, 0, 0, 0, weight, italic, 0, 0, DEFAULT_CHARSET, OUT_TT_PRECIS,
                     CLIP_DEFAULT_PRECIS, quality, FIXED_PITCH | FF_MODERN, name);
}

void render_update_fonts(void) {
  for (int i = 0; i < 4; i++)
    if (fonts[i]) DeleteObject(fonts[i]);
  for (int i = 0; i < NFALLBACK; i++)
    if (fallbacks[i]) DeleteObject(fallbacks[i]);
  if (ui_font) DeleteObject(ui_font);
  if (ui_bold) DeleteObject(ui_bold);

  const SettingDef *d = settings_def(settings_find("font"));
  const char *name = app.set.font < d->nchoices ? d->choices[app.set.font] : "Consolas";
  MultiByteToWideChar(CP_UTF8, 0, name, -1, face, LF_FACESIZE);
  int px = MulDiv(app.set.font_size, (int)app.dpi, 72);
  DWORD q = app.set.antialias == AA_GRAYSCALE ? ANTIALIASED_QUALITY
          : app.set.antialias == AA_NONE ? NONANTIALIASED_QUALITY : CLEARTYPE_QUALITY;
  for (int i = 0; i < 4; i++) fonts[i] = make_font(face, px, i & 1 ? FW_BOLD : FW_NORMAL, (i & 2) != 0, q);
  for (int i = 0; i < NFALLBACK; i++) fallbacks[i] = make_font(fallback_faces[i], px, FW_NORMAL, false, q);
  int ui_px = MulDiv(9, (int)app.dpi, 72);
  ui_font = CreateFontW(-ui_px, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
  ui_bold = CreateFontW(-ui_px, 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
  memset(glyph_font, 0, sizeof glyph_font);

  HDC dc = GetDC(NULL);
  HGDIOBJ old = SelectObject(dc, fonts[0]);
  TEXTMETRICW tm = { 0 };
  SIZE m = { 0 };
  GetTextMetricsW(dc, &tm);
  GetTextExtentPoint32W(dc, L"M", 1, &m);
  SelectObject(dc, old);
  ReleaseDC(NULL, dc);

  app.cell_w = (m.cx > 0 ? m.cx : 8) + app.set.letter_spacing;
  if (app.cell_w < 3) app.cell_w = 3;
  app.cell_h = (tm.tmHeight > 0 ? tm.tmHeight : 16) * app.set.line_height / 100;
  if (app.cell_h < 4) app.cell_h = 4;
  text_dy = (app.cell_h - tm.tmHeight) / 2;
  underline_y = text_dy + tm.tmAscent + 1;
  if (underline_y > app.cell_h - 2) underline_y = app.cell_h - 2;
}

/* Which font can draw this character: 0 primary, 1+n fallback n. */
static int font_for(HDC dc, uint32_t cp) {
  if (cp < 0x80) return 0;
  if (cp >= 0x10000) return cp >= 0x20000 ? 3 : 2; /* CJK ext, else emoji */
  if (!glyph_font[cp]) {
    wchar_t c = (wchar_t)cp;
    WORD gi = 0xFFFF;
    HGDIOBJ old = SelectObject(dc, fonts[0]);
    int choice = 1;
    if (GetGlyphIndicesW(dc, &c, 1, &gi, GGI_MARK_NONEXISTING_GLYPHS) == 1 && gi == 0xFFFF) {
      for (int i = 0; i < NFALLBACK; i++) {
        SelectObject(dc, fallbacks[i]);
        gi = 0xFFFF;
        if (GetGlyphIndicesW(dc, &c, 1, &gi, GGI_MARK_NONEXISTING_GLYPHS) == 1 && gi != 0xFFFF) {
          choice = 2 + i;
          break;
        }
      }
    }
    SelectObject(dc, old);
    glyph_font[cp] = (uint8_t)choice;
  }
  return glyph_font[cp] - 1;
}

/* ------------------------------------------------------------------ box drawing */
/* arms as left,right,up,down; 1 light, 2 heavy */
static const struct { uint16_t cp; uint8_t l, r, u, d; } box_lines[] = {
  { 0x2500, 1, 1, 0, 0 }, { 0x2501, 2, 2, 0, 0 }, { 0x2502, 0, 0, 1, 1 }, { 0x2503, 0, 0, 2, 2 },
  { 0x250C, 0, 1, 0, 1 }, { 0x250F, 0, 2, 0, 2 }, { 0x2510, 1, 0, 0, 1 }, { 0x2513, 2, 0, 0, 2 },
  { 0x2514, 0, 1, 1, 0 }, { 0x2517, 0, 2, 2, 0 }, { 0x2518, 1, 0, 1, 0 }, { 0x251B, 2, 0, 2, 0 },
  { 0x251C, 0, 1, 1, 1 }, { 0x2523, 0, 2, 2, 2 }, { 0x2524, 1, 0, 1, 1 }, { 0x252B, 2, 0, 2, 2 },
  { 0x252C, 1, 1, 0, 1 }, { 0x2533, 2, 2, 0, 2 }, { 0x2534, 1, 1, 1, 0 }, { 0x253B, 2, 2, 2, 0 },
  { 0x253C, 1, 1, 1, 1 }, { 0x254B, 2, 2, 2, 2 },
  { 0x2574, 1, 0, 0, 0 }, { 0x2575, 0, 0, 1, 0 }, { 0x2576, 0, 1, 0, 0 }, { 0x2577, 0, 0, 0, 1 },
  { 0x2578, 2, 0, 0, 0 }, { 0x2579, 0, 0, 2, 0 }, { 0x257A, 0, 2, 0, 0 }, { 0x257B, 0, 0, 0, 2 },
};

/* Draws block elements and common lines to the exact cell, so they join up at
 * any line height. Returns false for characters left to the font. */
static bool draw_box(HDC dc, uint32_t cp, int x, int y, int w, int h, COLORREF fg, COLORREF bg) {
  if (cp >= 0x2580 && cp <= 0x259F) {
    if (cp == 0x2580) fill(dc, x, y, w, h / 2, fg);
    else if (cp <= 0x2588) { int part = h * (int)(cp - 0x2580) / 8; fill(dc, x, y + h - part, w, part, fg); }
    else if (cp <= 0x258F) fill(dc, x, y, w * (int)(0x2590 - cp) / 8, h, fg);
    else if (cp == 0x2590) fill(dc, x + w / 2, y, w - w / 2, h, fg);
    else if (cp <= 0x2593) fill(dc, x, y, w, h, mix(bg, fg, 25 * (int)(cp - 0x2590)));
    else if (cp == 0x2594) fill(dc, x, y, w, h / 8 + 1, fg);
    else if (cp == 0x2595) fill(dc, x + w - w / 8 - 1, y, w / 8 + 1, h, fg);
    else {
      /* quadrants: bits upper-left, upper-right, lower-left, lower-right */
      static const uint8_t quad[] = { 4, 8, 1, 13, 9, 7, 11, 2, 6, 14 };
      uint8_t q = quad[cp - 0x2596];
      int hw = w / 2, hh = h / 2;
      if (q & 1) fill(dc, x, y, hw, hh, fg);
      if (q & 2) fill(dc, x + hw, y, w - hw, hh, fg);
      if (q & 4) fill(dc, x, y + hh, hw, h - hh, fg);
      if (q & 8) fill(dc, x + hw, y + hh, w - hw, h - hh, fg);
    }
    return true;
  }
  int light = app_scale(1) > 0 ? app_scale(1) : 1, heavy = light * 2 + 1;
  int cx = x + (w - light) / 2, cy = y + (h - light) / 2;
  if (cp >= 0x256D && cp <= 0x2570) { /* rounded corners */
    int sx = cp == 0x256D || cp == 0x2570 ? 1 : -1; /* horizontal arm: right or left */
    int sy = cp <= 0x256E ? 1 : -1;                 /* vertical arm: down or up */
    int r = (w < h ? w : h) / 2;
    int ex = sx > 0 ? x + w : x, ey = sy > 0 ? y + h : y;
    HPEN pen = CreatePen(PS_SOLID, light, fg);
    HGDIOBJ old = SelectObject(dc, pen);
    POINT p[4] = { { ex, cy }, { cx, cy }, { cx, cy }, { cx, ey } };
    p[0].x = ex; p[1].x = cx + sx * r; p[3].y = ey;
    MoveToEx(dc, p[0].x, cy, NULL);
    LineTo(dc, cx + sx * r, cy);
    POINT bez[3] = { { cx + sx * r / 3, cy }, { cx, cy + sy * r / 3 }, { cx, cy + sy * r } };
    PolyBezierTo(dc, bez, 3);
    LineTo(dc, cx, ey);
    SelectObject(dc, old);
    DeleteObject(pen);
    return true;
  }
  for (size_t i = 0; i < sizeof box_lines / sizeof box_lines[0]; i++) {
    if (box_lines[i].cp != cp) continue;
    int t[4] = { box_lines[i].l, box_lines[i].r, box_lines[i].u, box_lines[i].d };
    for (int a = 0; a < 4; a++) t[a] = t[a] == 2 ? heavy : t[a] ? light : 0;
    int mx = x + w / 2, my = y + h / 2;
    if (t[0]) fill(dc, x, my - t[0] / 2, mx - x + (light + 1) / 2, t[0], fg);
    if (t[1]) fill(dc, mx - light / 2, my - t[1] / 2, x + w - mx + light / 2, t[1], fg);
    if (t[2]) fill(dc, mx - t[2] / 2, y, t[2], my - y + (light + 1) / 2, fg);
    if (t[3]) fill(dc, mx - t[3] / 2, my - light / 2, t[3], y + h - my + light / 2, fg);
    return true;
  }
  return false;
}

/* ------------------------------------------------------------------ pane */
typedef struct {
  wchar_t text[2048];
  INT dx[2048];
  int n, x;
  COLORREF fg;
  int font;
} Run;

static void flush(HDC dc, Run *r, int y) {
  if (!r->n) return;
  SelectObject(dc, fonts[r->font]);
  SetTextColor(dc, r->fg);
  ExtTextOutW(dc, r->x, y + text_dy, 0, NULL, r->text, (UINT)r->n, r->dx);
  r->n = 0;
}

static int utf16(uint32_t cp, wchar_t *out) {
  if (cp < 0x10000) { out[0] = (wchar_t)cp; return 1; }
  cp -= 0x10000;
  out[0] = (wchar_t)(0xD800 + (cp >> 10));
  out[1] = (wchar_t)(0xDC00 + (cp & 0x3FF));
  return 2;
}

static void draw_cursor_shape(HDC dc, const GhosttyRenderStateCursor *c, int style,
                              int x, int y, int w, COLORREF color) {
  int t = app_scale(2);
  Box b = { x, y, w, app.cell_h };
  (void)c;
  if (style == GHOSTTY_CURSOR_STYLE_BAR) fill(dc, x, y, t, app.cell_h, color);
  else if (style == GHOSTTY_CURSOR_STYLE_UNDERLINE) fill(dc, x, y + app.cell_h - t, w, t, color);
  else if (style == GHOSTTY_CURSOR_STYLE_BLOCK_HOLLOW) frame(dc, b, app_scale(1), color);
}

static void draw_grid(HDC dc, Pane *p, bool focused, int dim) {
  GhosttyRenderStateColors colors = GHOSTTY_INIT_SIZED(GhosttyRenderStateColors);
  const Theme *th = theme_get(app.set.theme);
  if (ghostty_render_state_get(p->rs, GHOSTTY_RENDER_STATE_DATA_COLORS, &colors) != GHOSTTY_SUCCESS) return;
  COLORREF def_bg = from_rgb(colors.background), def_fg = from_rgb(colors.foreground);

  GhosttyRenderStateCursor cur = GHOSTTY_INIT_SIZED(GhosttyRenderStateCursor);
  bool have_cur = ghostty_render_state_get(p->rs, GHOSTTY_RENDER_STATE_DATA_CURSOR, &cur) == GHOSTTY_SUCCESS &&
                  cur.visible && cur.viewport_has_value && !p->exited;
  if (have_cur && focused && cur.blinking && !app.cursor_on) have_cur = false;
  int cur_style = focused && app.focused ? (int)cur.visual_style : (int)GHOSTTY_CURSOR_STYLE_BLOCK_HOLLOW;
  if (app.scripted && focused) cur_style = (int)cur.visual_style;
  int cur_x = cur.viewport_x - (cur.wide_tail && cur.viewport_x ? 1 : 0);

  fill(dc, p->grid.x, p->grid.y, p->grid.w, p->grid.h, def_bg);
  if (ghostty_render_state_get(p->rs, GHOSTTY_RENDER_STATE_DATA_ROW_ITERATOR, &p->rows_it) != GHOSTTY_SUCCESS) return;

  static Run run;
  for (int row = 0; ghostty_render_state_row_iterator_next(p->rows_it) && row < p->rows; row++) {
    if (ghostty_render_state_row_get(p->rows_it, GHOSTTY_RENDER_STATE_ROW_DATA_CELLS, &p->cells) != GHOSTTY_SUCCESS)
      continue;
    GhosttyRenderStateRowSelection sel = GHOSTTY_INIT_SIZED(GhosttyRenderStateRowSelection);
    bool has_sel = ghostty_render_state_row_get(p->rows_it, GHOSTTY_RENDER_STATE_ROW_DATA_SELECTION, &sel) == GHOSTTY_SUCCESS;
    int y = p->grid.y + row * app.cell_h;
    run.n = 0;

    /* Two passes: all backgrounds first, so a glyph that leans into the next
     * cell is not painted over by that cell's background. */
    for (int pass = 0; pass < 2; pass++) {
      if (pass == 1 &&
          ghostty_render_state_row_get(p->rows_it, GHOSTTY_RENDER_STATE_ROW_DATA_CELLS, &p->cells) != GHOSTTY_SUCCESS)
        break;
      for (int col = 0; ghostty_render_state_row_cells_next(p->cells) && col < p->cols; col++) {
        GhosttyStyle st;
        ghostty_style_default(&st);
        bool styled = false;
        ghostty_render_state_row_cells_get(p->cells, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_HAS_STYLING, &styled);
        if (styled) ghostty_render_state_row_cells_get(p->cells, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_STYLE, &st);

        GhosttyColorRgb rgb;
        COLORREF bg = def_bg, fg = def_fg;
        if (ghostty_render_state_row_cells_get(p->cells, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_BG_COLOR, &rgb) == GHOSTTY_SUCCESS)
          bg = from_rgb(rgb);
        if (ghostty_render_state_row_cells_get(p->cells, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_FG_COLOR, &rgb) == GHOSTTY_SUCCESS)
          fg = from_rgb(rgb);
        bool bold = (st.flags & GHOSTTY_STYLE_FLAG_BOLD) != 0;
        if (bold && app.set.bold_style != BOLD_FONT && st.fg_color.tag == GHOSTTY_STYLE_COLOR_PALETTE &&
            st.fg_color.value.palette < 8)
          fg = from_rgb(colors.palette[st.fg_color.value.palette + 8]);
        if (st.flags & GHOSTTY_STYLE_FLAG_INVERSE) { COLORREF t = fg; fg = bg; bg = t; }
        if (st.flags & GHOSTTY_STYLE_FLAG_FAINT) fg = mix(fg, bg, 40);
        if (has_sel && col >= sel.start_x && col <= sel.end_x) bg = cref(th->selection);

        GhosttyCell cell = 0;
        GhosttyCellWide wide = GHOSTTY_CELL_WIDE_NARROW;
        if (ghostty_render_state_row_cells_get(p->cells, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_RAW, &cell) == GHOSTTY_SUCCESS)
          ghostty_cell_get(cell, GHOSTTY_CELL_DATA_WIDE, &wide);
        int x = p->grid.x + col * app.cell_w;
        int w = wide == GHOSTTY_CELL_WIDE_WIDE ? 2 * app.cell_w : app.cell_w;

        bool cursor_here = have_cur && row == cur.viewport_y && col == cur_x;
        bool block = cursor_here && cur_style == (int)GHOSTTY_CURSOR_STYLE_BLOCK;
        if (block) {
          COLORREF cc = colors.cursor_has_value ? from_rgb(colors.cursor) : def_fg;
          fg = bg;
          bg = cc;
        }
        if (dim) { fg = mix(fg, def_bg, dim); bg = mix(bg, def_bg, dim); }

        if (pass == 0) {
          if (wide != GHOSTTY_CELL_WIDE_SPACER_TAIL && bg != def_bg) fill(dc, x, y, w, app.cell_h, bg);
          continue;
        }
        if (wide == GHOSTTY_CELL_WIDE_SPACER_TAIL) continue;

        uint32_t cps[16];
        GhosttyCodepointBuffer buf = { cps, 16, 0 };
        GhosttyResult gr = ghostty_render_state_row_cells_get(p->cells, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_GRAPHEMES_BUF, &buf);
        size_t count = gr == GHOSTTY_SUCCESS || gr == GHOSTTY_OUT_OF_SPACE ? (buf.len < 16 ? buf.len : 16) : 0;
        if (st.flags & GHOSTTY_STYLE_FLAG_INVISIBLE) count = 0;

        int variant = (bold && app.set.bold_style != BOLD_BRIGHT ? 1 : 0) |
                      (st.flags & GHOSTTY_STYLE_FLAG_ITALIC ? 2 : 0);

        if (count && cps[0] > 0x20 && cps[0] <= 0x10FFFF && !(cps[0] >= 0xD800 && cps[0] <= 0xDFFF)) {
          uint32_t cp = cps[0];
          if (app.set.box_drawing == BOX_BUILTIN && cp >= 0x2500 && cp <= 0x259F &&
              draw_box(dc, cp, x, y, w, app.cell_h, fg, bg)) {
            flush(dc, &run, y);
          } else {
            wchar_t text[40];
            int n = 0;
            for (size_t i = 0; i < count && n < 38; i++)
              if (cps[i] && cps[i] <= 0x10FFFF && !(cps[i] >= 0xD800 && cps[i] <= 0xDFFF)) n += utf16(cps[i], text + n);
            int which = font_for(dc, cp);
            if (which == 0 && count == 1) {
              /* extend the current run when it is adjacent and looks the same */
              int run_end = run.x;
              for (int i = 0; i < run.n; i++) run_end += run.dx[i];
              if (run.n && (run.fg != fg || run.font != variant || run_end != x || run.n + 2 > 2048))
                flush(dc, &run, y);
              if (!run.n) { run.x = x; run.fg = fg; run.font = variant; }
              for (int i = 0; i < n; i++) {
                run.text[run.n] = text[i];
                run.dx[run.n++] = i == 0 ? w : 0;
              }
            } else {
              flush(dc, &run, y);
              SelectObject(dc, which ? fallbacks[which - 1] : fonts[variant]);
              SetTextColor(dc, fg);
              RECT clip = { x, y, x + w, y + app.cell_h };
              ExtTextOutW(dc, x, y + text_dy, ETO_CLIPPED, &clip, text, (UINT)n, NULL);
            }
          }
        }

        int line = app_scale(1) > 0 ? app_scale(1) : 1;
        int ul = GHOSTTY_STYLE_UNDERLINE(st);
        if (ul) {
          fill(dc, x, y + underline_y, w, line, fg);
          if (ul == 2) fill(dc, x, y + underline_y - 2 * line, w, line, fg);
        }
        if (st.flags & GHOSTTY_STYLE_FLAG_STRIKETHROUGH) fill(dc, x, y + app.cell_h / 2, w, line, fg);
        if (cursor_here && !block)
          draw_cursor_shape(dc, &cur, cur_style, x, y, w,
                            colors.cursor_has_value ? from_rgb(colors.cursor) : def_fg);
      }
    }
    flush(dc, &run, y);
  }
  GhosttyRenderStateDirty clean = GHOSTTY_RENDER_STATE_DIRTY_FALSE;
  ghostty_render_state_set(p->rs, GHOSTTY_RENDER_STATE_OPT_DIRTY, &clean);
}

/* ------------------------------------------------------------------ status */
typedef struct {
  StatusState state;
  StatusKind kind;
  int progress;
  bool unseen;
  char text[256];
} Summary;

static void summarise(Pane *p, Summary *s) {
  pane_lock(p);
  const StatusRecord *r = status_top(&p->status);
  if (r && r->state > s->state) {
    s->state = r->state;
    s->kind = r->kind;
    s->progress = r->progress;
    strncpy_s(s->text, sizeof s->text, r->msg[0] ? r->msg : r->title[0] ? r->title : r->app, _TRUNCATE);
  } else if (!r && p->progress_9_4 >= 0 && s->state < ST_WORKING) {
    s->state = ST_WORKING; /* programs that only send OSC 9;4 */
    s->progress = p->progress_9_4 <= 100 ? p->progress_9_4 : -1;
    s->text[0] = 0;
  }
  if (p->status.unseen) s->unseen = true;
  pane_unlock(p);
}

static Summary tab_summary(const Tab *t) {
  Summary s = { .progress = -1 };
  int ids[LAYOUT_MAX_PANES];
  int n = layout_panes(&t->layout, ids, LAYOUT_MAX_PANES);
  for (int i = 0; i < n; i++) {
    Pane *p = pane_by_id(ids[i]);
    if (p) summarise(p, &s);
  }
  return s;
}

static COLORREF state_color(const Theme *th, StatusState st) {
  switch (st) {
    case ST_BLOCKED: return cref(th->ansi[3]);
    case ST_ERROR: return cref(th->ansi[1]);
    case ST_WORKING: return cref(th->ansi[4]);
    case ST_DONE: return cref(th->ansi[2]);
    default: return cref(th->ansi[8]);
  }
}

static void state_word(const Summary *s, wchar_t *out, int cap) {
  static const wchar_t *kinds[] = { L"", L": permission", L": question", L": sign-in" };
  if (s->progress >= 0)
    _snwprintf_s(out, (size_t)cap, _TRUNCATE, L"%hs %d%%", status_name(s->state), s->progress);
  else
    _snwprintf_s(out, (size_t)cap, _TRUNCATE, L"%hs%ls", status_name(s->state), kinds[s->kind]);
}

/* Draws the indicator right-aligned at `right`; returns its width. */
static int draw_indicator(HDC dc, const Theme *th, const Summary *s, int right, int mid_y) {
  if (s->state == ST_NONE) return 0;
  COLORREF c = state_color(th, s->state);
  if ((s->state == ST_DONE || s->state == ST_ERROR) && !s->unseen) c = mix(c, cref(th->bg), 45);
  int d = app_scale(8);
  if (app.set.status_style == SSTYLE_DOT) {
    HBRUSH b = CreateSolidBrush(c);
    HPEN pen = CreatePen(PS_SOLID, 1, c);
    HGDIOBJ ob = SelectObject(dc, b), op = SelectObject(dc, pen);
    Ellipse(dc, right - d, mid_y - d / 2, right, mid_y - d / 2 + d);
    SelectObject(dc, ob);
    SelectObject(dc, op);
    DeleteObject(b);
    DeleteObject(pen);
    return d;
  }
  wchar_t text[48];
  if (app.set.status_style == SSTYLE_GLYPH) {
    const wchar_t *g = s->state == ST_BLOCKED ? L"!" : s->state == ST_ERROR ? L"\x2715"
                     : s->state == ST_DONE ? L"\x2713" : s->state == ST_WORKING ? L"\x2026" : L"\x25CB";
    wcscpy_s(text, 48, g);
  } else {
    state_word(s, text, 48);
  }
  SelectObject(dc, ui_bold);
  SIZE sz = { 0 };
  GetTextExtentPoint32W(dc, text, (int)wcslen(text), &sz);
  SetTextColor(dc, c);
  ExtTextOutW(dc, right - sz.cx, mid_y - sz.cy / 2, 0, NULL, text, (UINT)wcslen(text), NULL);
  return sz.cx;
}

/* ------------------------------------------------------------------ chrome */
static Box tab_rects[MAX_TABS + 1];
static int ntab_rects;

static void tab_title(int i, wchar_t *out, int cap) {
  wchar_t title[256] = L"";
  Pane *p = pane_by_id(app.tab[i].focus);
  if (p) {
    pane_lock(p);
    wcsncpy_s(title, 256, p->title, _TRUNCATE);
    pane_unlock(p);
  }
  /* shells often use their full path as the title: show just the file name */
  wchar_t *slash = wcsrchr(title, L'\\');
  const wchar_t *name = slash && slash[1] ? slash + 1 : title;
  if (!name[0]) name = L"shell";
  size_t len = wcslen(name);
  if (len > 4 && _wcsicmp(name + len - 4, L".exe") == 0) title[(name - title) + len - 4] = 0;
  if (app.set.tab_label == LABEL_NUMBER) _snwprintf_s(out, (size_t)cap, _TRUNCATE, L"%d", i + 1);
  else if (app.set.tab_label == LABEL_NUMBER_TITLE) _snwprintf_s(out, (size_t)cap, _TRUNCATE, L"%d  %ls", i + 1, name);
  else _snwprintf_s(out, (size_t)cap, _TRUNCATE, L"%ls", name);
}

static void draw_tabbar(HDC dc, const Theme *th) {
  Box bar = app_tabbar_box();
  ntab_rects = 0;
  if (bar.w <= 0 || bar.h <= 0) return;
  COLORREF bg = cref(th->bg), fg = cref(th->fg);
  COLORREF chrome = mix(bg, fg, 7), muted = mix(fg, bg, 35);
  fill(dc, bar.x, bar.y, bar.w, bar.h, chrome);

  bool vertical = app.set.tab_bar == TABS_LEFT;
  int plus = app_scale(32);
  bool two_lines = vertical && app.set.status_style == SSTYLE_WORD;
  int row = app_scale(two_lines ? 46 : 30);
  int width = vertical ? bar.w : (bar.w - plus) / (app.ntabs > 0 ? app.ntabs : 1);
  if (!vertical && width > app_scale(220)) width = app_scale(220);
  if (!vertical && width < 1) width = 1;

  for (int i = 0; i <= app.ntabs; i++) {
    Box r;
    if (vertical) r = (Box){ bar.x, bar.y + i * row, bar.w, row };
    else r = (Box){ bar.x + i * width, bar.y, i == app.ntabs ? plus : width, bar.h };
    tab_rects[ntab_rects++] = r;
    SelectObject(dc, ui_font);
    if (i == app.ntabs) {
      SetTextColor(dc, muted);
      RECT t = { r.x, r.y, r.x + (vertical ? plus : r.w), r.y + r.h };
      DrawTextW(dc, L"+", 1, &t, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
      break;
    }
    bool active = i == app.cur;
    if (active) {
      fill(dc, r.x, r.y, r.w, r.h, bg);
      int t = app_scale(2);
      if (vertical) fill(dc, r.x, r.y, t, r.h, cref(th->accent));
      else if (app.set.tab_bar == TABS_TOP) fill(dc, r.x, r.y, r.w, t, cref(th->accent));
      else fill(dc, r.x, r.y + r.h - t, r.w, t, cref(th->accent));
    }
    Summary s = tab_summary(&app.tab[i]);
    int used = 0;
    Box top = r; /* the title's share of the tab */
    if (two_lines && s.state != ST_NONE) {
      wchar_t word[48];
      state_word(&s, word, 48);
      top.h = r.h / 2 + app_scale(3);
      SelectObject(dc, ui_font);
      SetTextColor(dc, state_color(th, s.state));
      ExtTextOutW(dc, r.x + app_scale(12), r.y + top.h - app_scale(2), 0, NULL, word, (UINT)wcslen(word), NULL);
    } else {
      used = draw_indicator(dc, th, &s, r.x + r.w - app_scale(10), r.y + r.h / 2);
    }
    wchar_t title[256];
    tab_title(i, title, 256);
    SelectObject(dc, active || s.unseen ? ui_bold : ui_font);
    SetTextColor(dc, active ? fg : muted);
    RECT tr = { r.x + app_scale(12), top.y, r.x + r.w - app_scale(16) - used, top.y + top.h };
    if (tr.right > tr.left) DrawTextW(dc, title, -1, &tr, DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
  }
}

int render_tab_at(int x, int y) {
  for (int i = 0; i < ntab_rects; i++) {
    Box r = tab_rects[i];
    if (x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h) return i;
  }
  return -1;
}

static void draw_statusbar(HDC dc, const Theme *th) {
  Box b = app_statusbar_box();
  if (b.h <= 0) return;
  COLORREF bg = cref(th->bg), fg = cref(th->fg);
  fill(dc, b.x, b.y, b.w, b.h, mix(bg, fg, 7));
  SetTextColor(dc, mix(fg, bg, 30));
  SelectObject(dc, ui_font);

  wchar_t right[200] = L"";
  Pane *p = focused_pane();
  if (p) {
    GhosttyTerminalScrollbar sb = { 0 };
    pane_lock(p);
    ghostty_terminal_get(p->term, GHOSTTY_TERMINAL_DATA_SCROLLBAR, &sb);
    pane_unlock(p);
    unsigned long long below = sb.total > sb.offset + sb.len ? sb.total - sb.offset - sb.len : 0;
    wchar_t scrolled[64] = L"";
    if (below) _snwprintf_s(scrolled, 64, _TRUNCATE, L"\x2191%llu lines    ", below);
    _snwprintf_s(right, 200, _TRUNCATE, L"%ls%ls%d\x00D7%d    Ctrl+Shift+P  settings",
                 scrolled, cur_tab()->zoomed ? L"zoomed    " : L"", p->cols, p->rows);
  }
  RECT r = { b.x + app_scale(10), b.y, b.x + b.w - app_scale(10), b.y + b.h };
  DrawTextW(dc, right, -1, &r, DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
  SIZE used = { 0 };
  GetTextExtentPoint32W(dc, right, (int)wcslen(right), &used);
  r.right -= used.cx + app_scale(20);

  wchar_t left[512] = L"";
  COLORREF color = mix(fg, bg, 15);
  if (app.leader_pending) {
    wcscpy_s(left, 512, L"LEADER   c tab   v/s split   x close   hjkl focus   z zoom   n/p tabs   : settings");
    color = cref(th->accent);
    SelectObject(dc, ui_bold);
  } else if (app.toast[0] && GetTickCount64() < app.toast_until) {
    wcscpy_s(left, 512, app.toast);
  } else if (p && (app.set.status_where == SWHERE_TAB_STATUS || app.set.status_where == SWHERE_ALL)) {
    Summary s = { .progress = -1 };
    summarise(p, &s);
    if (s.state != ST_NONE) {
      wchar_t word[48], msg[256] = L"";
      state_word(&s, word, 48);
      MultiByteToWideChar(CP_UTF8, 0, s.text, -1, msg, 255);
      msg[255] = 0;
      _snwprintf_s(left, 512, _TRUNCATE, L"%ls    %ls", word, msg);
      color = state_color(th, s.state);
    }
  }
  /* other panes waiting for you */
  if (!left[0]) {
    int waiting = 0;
    for (int t = 0; t < app.ntabs; t++) {
      int ids[LAYOUT_MAX_PANES];
      int n = layout_panes(&app.tab[t].layout, ids, LAYOUT_MAX_PANES);
      for (int i = 0; i < n; i++) {
        Pane *q = pane_by_id(ids[i]);
        if (!q || q == p) continue;
        Summary s = { .progress = -1 };
        summarise(q, &s);
        if (s.state == ST_BLOCKED || s.unseen) waiting++;
      }
    }
    if (waiting) {
      _snwprintf_s(left, 512, _TRUNCATE, L"%d pane%ls waiting for you    Ctrl+Shift+J", waiting, waiting == 1 ? L"" : L"s");
      color = cref(th->ansi[3]);
    }
  }
  SetTextColor(dc, color);
  if (r.right > r.left) DrawTextW(dc, left, -1, &r, DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
}

static void draw_pane(HDC dc, const Theme *th, Pane *p, bool focused, bool several) {
  /* Keep the previous picture while a program is mid-update (mode 2026),
   * but never for long: a crashed program must not freeze the screen. */
  pane_lock(p);
  bool held = p->render_held && GetTickCount64() - p->held_since < 200;
  GhosttyResult r = GHOSTTY_SUCCESS;
  if (!held) r = ghostty_render_state_update(p->rs, p->term);
  GhosttyTerminalScrollbar sb = { 0 };
  ghostty_terminal_get(p->term, GHOSTTY_TERMINAL_DATA_SCROLLBAR, &sb);
  pane_unlock(p);
  if (r != GHOSTTY_SUCCESS) return;

  int dim = !focused && several ? (app.set.inactive_dim == DIM_SUBTLE ? 22 : app.set.inactive_dim == DIM_STRONG ? 48 : 0) : 0;
  COLORREF bg = cref(th->bg), fg = cref(th->fg);
  fill(dc, p->box.x, p->box.y, p->box.w, p->box.h, bg);
  draw_grid(dc, p, focused, dim);

  if (p->exited) {
    wchar_t msg[96];
    _snwprintf_s(msg, 96, _TRUNCATE, L"  process exited (code %lu) - Enter closes the pane  ", p->exit_code);
    SelectObject(dc, ui_bold);
    SetBkMode(dc, OPAQUE);
    SetBkColor(dc, mix(bg, fg, 18));
    SetTextColor(dc, fg);
    ExtTextOutW(dc, p->box.x + app_scale(8), p->box.y + p->box.h - app_scale(24), 0, NULL, msg, (UINT)wcslen(msg), NULL);
    SetBkMode(dc, TRANSPARENT);
  }

  bool scrolled = sb.total > sb.offset + sb.len;
  if (sb.total > sb.len && sb.total && app.set.scrollbar != SCROLLBAR_OFF &&
      (app.set.scrollbar == SCROLLBAR_ALWAYS || scrolled)) {
    int w = app_scale(4);
    int h = (int)((double)p->box.h * (double)sb.len / (double)sb.total);
    if (h < app_scale(16)) h = app_scale(16);
    double span = (double)(sb.total - sb.len);
    int y = p->box.y + (int)((double)(p->box.h - h) * ((double)sb.offset / span));
    fill(dc, p->box.x + p->box.w - w - 1, y, w, h, mix(bg, fg, 40));
  }

  int t = app_scale(1) > 0 ? app_scale(1) : 1;
  if (app.set.status_where == SWHERE_TAB_BORDER || app.set.status_where == SWHERE_ALL) {
    Summary s = { .progress = -1 };
    summarise(p, &s);
    if (s.state == ST_BLOCKED || (s.state > ST_IDLE && s.unseen)) frame(dc, p->box, t * 2, state_color(th, s.state));
    else if (s.state == ST_WORKING) fill(dc, p->box.x, p->box.y,
                                         s.progress >= 0 ? p->box.w * s.progress / 100 : p->box.w, t * 2,
                                         state_color(th, s.state));
  }
  if (focused && several && app.set.focus_border) frame(dc, p->box, t, cref(th->accent));
  if (GetTickCount64() < p->bell_until) frame(dc, p->box, t * 3, cref(th->ansi[11]));
}

/* ------------------------------------------------------------------ frame */
static HDC back;
static HBITMAP back_bmp;
static HGDIOBJ back_old;
static int back_w, back_h;

void render_paint(HDC target, int w, int h) {
  if (w <= 0 || h <= 0) return;
  if (!back || w != back_w || h != back_h) {
    HDC screen = GetDC(NULL);
    if (back) { SelectObject(back, back_old); DeleteObject(back_bmp); DeleteDC(back); }
    back = CreateCompatibleDC(screen);
    back_bmp = CreateCompatibleBitmap(screen, w, h);
    ReleaseDC(NULL, screen);
    if (!back || !back_bmp) { back = NULL; return; }
    back_old = SelectObject(back, back_bmp);
    back_w = w;
    back_h = h;
  }
  HDC dc = back;
  const Theme *th = theme_get(app.set.theme);
  SetBkMode(dc, TRANSPARENT);
  COLORREF divider = mix(cref(th->bg), cref(th->fg), app.set.divider == DIVIDER_GAP ? 7 : 22);
  Box area = app_pane_area();
  fill(dc, 0, 0, w, h, cref(th->bg));
  fill(dc, area.x, area.y, area.w, area.h, divider);

  if (app.ntabs) {
    Tab *t = cur_tab();
    int ids[LAYOUT_MAX_PANES];
    int n = layout_panes(&t->layout, ids, LAYOUT_MAX_PANES);
    for (int i = 0; i < n; i++) {
      if (t->zoomed && ids[i] != t->focus) continue;
      Pane *p = pane_by_id(ids[i]);
      if (p) draw_pane(dc, th, p, ids[i] == t->focus, n > 1 && !t->zoomed);
    }
  }
  draw_tabbar(dc, th);
  draw_statusbar(dc, th);
  if (app.palette.open) palette_paint(dc, w, h, ui_font, app_scale(24));
  if (target) BitBlt(target, 0, 0, w, h, dc, 0, 0, SRCCOPY);
}

bool render_save_bmp(const wchar_t *path) {
  if (!back) return false;
  BITMAPINFO bi = { 0 };
  bi.bmiHeader.biSize = sizeof bi.bmiHeader;
  bi.bmiHeader.biWidth = back_w;
  bi.bmiHeader.biHeight = back_h;
  bi.bmiHeader.biPlanes = 1;
  bi.bmiHeader.biBitCount = 32;
  bi.bmiHeader.biCompression = BI_RGB;
  size_t size = (size_t)back_w * (size_t)back_h * 4;
  void *bits = malloc(size);
  if (!bits) return false;
  bool ok = false;
  SelectObject(back, back_old);
  int lines = GetDIBits(back, back_bmp, 0, (UINT)back_h, bits, &bi, DIB_RGB_COLORS);
  SelectObject(back, back_bmp);
  if (lines == back_h) {
    BITMAPFILEHEADER fh = { 0 };
    fh.bfType = 0x4D42;
    fh.bfOffBits = sizeof fh + sizeof bi.bmiHeader;
    fh.bfSize = (DWORD)(fh.bfOffBits + size);
    HANDLE f = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f != INVALID_HANDLE_VALUE) {
      DWORD n;
      ok = WriteFile(f, &fh, sizeof fh, &n, NULL) && WriteFile(f, &bi.bmiHeader, sizeof bi.bmiHeader, &n, NULL) &&
           WriteFile(f, bits, (DWORD)size, &n, NULL);
      CloseHandle(f);
    }
  }
  free(bits);
  return ok;
}
