/* glyph.c - GDI rasterizes, once per glyph; the GPU draws from the atlas after
 * that. GDI keeps the same look, hinting and ClearType settings as any other
 * Windows program. Block and line characters are drawn here too, so they join
 * up exactly at any line height. */
#include "berth.h"
#include "glyph.h"
#include "gpu.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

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

static HFONT fonts[4]; /* bit 0 bold, bit 1 italic */
static HFONT fallbacks[NFALLBACK];
static HFONT ui_fonts[2];
static int text_dy, underline_y, ui_height;
static uint8_t glyph_font[65536]; /* 0 unknown, 1 primary, 2+n fallback n */

/* the rasterizer's canvas: white on black, so each channel is a coverage */
static HDC rdc;
static HBITMAP rbmp;
static HGDIOBJ rold;
static uint32_t *rbits, *packed;
static int rw, rh, margin_x, margin_y;

int glyph_underline_y(void) { return underline_y; }
int glyph_ui_height(void) { return ui_height; }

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

static void make_canvas(int w, int h) {
  if (rdc) {
    SelectObject(rdc, rold);
    DeleteObject(rbmp);
    DeleteDC(rdc);
    rdc = NULL;
  }
  free(packed);
  packed = malloc((size_t)w * (size_t)h * 4);
  BITMAPINFO bi = { 0 };
  bi.bmiHeader.biSize = sizeof bi.bmiHeader;
  bi.bmiHeader.biWidth = w;
  bi.bmiHeader.biHeight = -h;
  bi.bmiHeader.biPlanes = 1;
  bi.bmiHeader.biBitCount = 32;
  rdc = CreateCompatibleDC(NULL);
  rbmp = rdc ? CreateDIBSection(rdc, &bi, DIB_RGB_COLORS, (void **)&rbits, NULL, 0) : NULL;
  if (!rbmp || !packed) {
    if (rdc) DeleteDC(rdc);
    rdc = NULL;
    return;
  }
  rold = SelectObject(rdc, rbmp);
  SetBkMode(rdc, TRANSPARENT);
  rw = w;
  rh = h;
}

void render_update_fonts(void) {
  for (int i = 0; i < 4; i++)
    if (fonts[i]) DeleteObject(fonts[i]);
  for (int i = 0; i < NFALLBACK; i++)
    if (fallbacks[i]) DeleteObject(fallbacks[i]);
  for (int i = 0; i < 2; i++)
    if (ui_fonts[i]) DeleteObject(ui_fonts[i]);

  const SettingDef *d = settings_def(settings_find("font"));
  const char *name = app.set.font < d->nchoices ? d->choices[app.set.font] : "Consolas";
  wchar_t face[LF_FACESIZE];
  MultiByteToWideChar(CP_UTF8, 0, name, -1, face, LF_FACESIZE);
  int px = MulDiv(app.set.font_size, (int)app.dpi, 72);
  DWORD q = app.set.antialias == AA_GRAYSCALE ? ANTIALIASED_QUALITY
          : app.set.antialias == AA_NONE ? NONANTIALIASED_QUALITY : CLEARTYPE_QUALITY;
  for (int i = 0; i < 4; i++) fonts[i] = make_font(face, px, i & 1 ? FW_BOLD : FW_NORMAL, (i & 2) != 0, q);
  for (int i = 0; i < NFALLBACK; i++) fallbacks[i] = make_font(fallback_faces[i], px, FW_NORMAL, false, q);
  int ui_px = MulDiv(9, (int)app.dpi, 72);
  ui_fonts[0] = CreateFontW(-ui_px, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
  ui_fonts[1] = CreateFontW(-ui_px, 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
  memset(glyph_font, 0, sizeof glyph_font);

  HDC dc = GetDC(NULL);
  HGDIOBJ old = SelectObject(dc, fonts[0]);
  TEXTMETRICW tm = { 0 }, um = { 0 };
  SIZE m = { 0 };
  GetTextMetricsW(dc, &tm);
  GetTextExtentPoint32W(dc, L"M", 1, &m);
  SelectObject(dc, ui_fonts[0]);
  GetTextMetricsW(dc, &um);
  SelectObject(dc, old);
  ReleaseDC(NULL, dc);

  app.cell_w = (m.cx > 0 ? m.cx : 8) + app.set.letter_spacing;
  if (app.cell_w < 3) app.cell_w = 3;
  app.cell_h = (tm.tmHeight > 0 ? tm.tmHeight : 16) * app.set.line_height / 100;
  if (app.cell_h < 4) app.cell_h = 4;
  text_dy = (app.cell_h - tm.tmHeight) / 2;
  underline_y = text_dy + tm.tmAscent + 1;
  if (underline_y > app.cell_h - 2) underline_y = app.cell_h - 2;
  ui_height = um.tmHeight > 0 ? um.tmHeight : 16;

  /* room for two cells plus glyphs that lean outside them */
  margin_x = app.cell_w > ui_height ? app.cell_w : ui_height;
  margin_y = app.cell_h / 2;
  int h = app.cell_h > ui_height ? app.cell_h : ui_height;
  make_canvas(2 * margin_x + 2 * margin_x, h + 2 * margin_y);
  glyph_reset();
}

/* Which font can draw this character: 0 primary, 1+n fallback n. */
static int font_for(uint32_t cp) {
  if (cp < 0x80) return 0;
  if (cp >= 0x10000) return cp >= 0x20000 ? 3 : 2; /* CJK ext, else emoji */
  if (!glyph_font[cp]) {
    wchar_t c = (wchar_t)cp;
    WORD gi = 0xFFFF;
    HGDIOBJ old = SelectObject(rdc, fonts[0]);
    int choice = 1;
    if (GetGlyphIndicesW(rdc, &c, 1, &gi, GGI_MARK_NONEXISTING_GLYPHS) == 1 && gi == 0xFFFF) {
      for (int i = 0; i < NFALLBACK; i++) {
        SelectObject(rdc, fallbacks[i]);
        gi = 0xFFFF;
        if (GetGlyphIndicesW(rdc, &c, 1, &gi, GGI_MARK_NONEXISTING_GLYPHS) == 1 && gi != 0xFFFF) {
          choice = 2 + i;
          break;
        }
      }
    }
    SelectObject(rdc, old);
    glyph_font[cp] = (uint8_t)choice;
  }
  return glyph_font[cp] - 1;
}

/* ------------------------------------------------------------------ box drawing */
static void fill(int x, int y, int w, int h, int level) {
  if (w <= 0 || h <= 0) return;
  RECT r = { x, y, x + w, y + h };
  SetBkColor(rdc, RGB(level, level, level));
  ExtTextOutW(rdc, 0, 0, ETO_OPAQUE, &r, L"", 0, NULL);
}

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

/* Draws one block element or line into the cell at (x, y). Returns false for
 * characters left to the font. */
static bool draw_box(uint32_t cp, int x, int y, int w, int h) {
  if (cp >= 0x2580 && cp <= 0x259F) {
    if (cp == 0x2580) fill(x, y, w, h / 2, 255);
    else if (cp <= 0x2588) { int part = h * (int)(cp - 0x2580) / 8; fill(x, y + h - part, w, part, 255); }
    else if (cp <= 0x258F) fill(x, y, w * (int)(0x2590 - cp) / 8, h, 255);
    else if (cp == 0x2590) fill(x + w / 2, y, w - w / 2, h, 255);
    else if (cp <= 0x2593) fill(x, y, w, h, 255 * 25 * (int)(cp - 0x2590) / 100); /* shades */
    else if (cp == 0x2594) fill(x, y, w, h / 8 + 1, 255);
    else if (cp == 0x2595) fill(x + w - w / 8 - 1, y, w / 8 + 1, h, 255);
    else {
      /* quadrants: bits upper-left, upper-right, lower-left, lower-right */
      static const uint8_t quad[] = { 4, 8, 1, 13, 9, 7, 11, 2, 6, 14 };
      uint8_t q = quad[cp - 0x2596];
      int hw = w / 2, hh = h / 2;
      if (q & 1) fill(x, y, hw, hh, 255);
      if (q & 2) fill(x + hw, y, w - hw, hh, 255);
      if (q & 4) fill(x, y + hh, hw, h - hh, 255);
      if (q & 8) fill(x + hw, y + hh, w - hw, h - hh, 255);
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
    HPEN pen = CreatePen(PS_SOLID, light, RGB(255, 255, 255));
    HGDIOBJ old = SelectObject(rdc, pen);
    MoveToEx(rdc, ex, cy, NULL);
    LineTo(rdc, cx + sx * r, cy);
    POINT bez[3] = { { cx + sx * r / 3, cy }, { cx, cy + sy * r / 3 }, { cx, cy + sy * r } };
    PolyBezierTo(rdc, bez, 3);
    LineTo(rdc, cx, ey);
    SelectObject(rdc, old);
    DeleteObject(pen);
    return true;
  }
  for (size_t i = 0; i < sizeof box_lines / sizeof box_lines[0]; i++) {
    if (box_lines[i].cp != cp) continue;
    int t[4] = { box_lines[i].l, box_lines[i].r, box_lines[i].u, box_lines[i].d };
    for (int a = 0; a < 4; a++) t[a] = t[a] == 2 ? heavy : t[a] ? light : 0;
    int mx = x + w / 2, my = y + h / 2;
    if (t[0]) fill(x, my - t[0] / 2, mx - x + (light + 1) / 2, t[0], 255);
    if (t[1]) fill(mx - light / 2, my - t[1] / 2, x + w - mx + light / 2, t[1], 255);
    if (t[2]) fill(mx - t[2] / 2, y, t[2], my - y + (light + 1) / 2, 255);
    if (t[3]) fill(mx - t[3] / 2, my - light / 2, t[3], y + h - my + light / 2, 255);
    return true;
  }
  return false;
}

/* ------------------------------------------------------------------ cache */
enum { KIND_CELL, KIND_UI, KIND_DOT };
#define MAX_CPS 12
#define SLOTS 16384 /* power of two */

typedef struct {
  uint32_t tag; /* kind, style, cells, count; 0 means empty */
  uint32_t cps[MAX_CPS];
  Glyph g;
} Slot;

static Slot slots[SLOTS];
static int used;
static const Glyph *ascii[4][128]; /* shortcut for nearly every cell */
static int shelf_x, shelf_y, shelf_h;
static bool overflowed;

bool glyph_overflowed(void) { return overflowed; }

void glyph_reset(void) {
  memset(slots, 0, sizeof slots);
  memset((void *)ascii, 0, sizeof ascii);
  used = 0;
  shelf_x = shelf_y = shelf_h = 0;
  overflowed = false;
}

static bool atlas_place(int w, int h, int *x, int *y) {
  if (shelf_x + w > GPU_ATLAS) {
    shelf_y += shelf_h;
    shelf_x = shelf_h = 0;
  }
  if (w > GPU_ATLAS || shelf_y + h > GPU_ATLAS) return false;
  *x = shelf_x;
  *y = shelf_y;
  shelf_x += w;
  if (h > shelf_h) shelf_h = h;
  return true;
}

/* Cut the drawn part out of the canvas and put it in the atlas. */
static void store(Glyph *g) {
  GdiFlush();
  int left = rw, right = 0, top = rh, bottom = 0;
  for (int y = 0; y < rh; y++) {
    const uint32_t *row = rbits + (size_t)y * (size_t)rw;
    for (int x = 0; x < rw; x++) {
      if (!(row[x] & 0xFFFFFF)) continue;
      if (x < left) left = x;
      if (x >= right) right = x + 1;
      if (y < top) top = y;
      bottom = y + 1;
    }
  }
  if (right <= left) return; /* blank */
  int w = right - left, h = bottom - top, u, v;
  if (!atlas_place(w, h, &u, &v)) { overflowed = true; return; }
  for (int y = 0; y < h; y++)
    memcpy(packed + (size_t)y * (size_t)w, rbits + (size_t)(top + y) * (size_t)rw + left, (size_t)w * 4);
  gpu_atlas_upload(u, v, w, h, packed);
  g->u = (uint16_t)u;
  g->v = (uint16_t)v;
  g->w = (uint16_t)w;
  g->h = (uint16_t)h;
  g->ox = (int16_t)(left - margin_x);
  g->oy = (int16_t)(top - margin_y);
}

static int utf16(uint32_t cp, wchar_t *out) {
  if (cp < 0x10000) { out[0] = (wchar_t)cp; return 1; }
  cp -= 0x10000;
  out[0] = (wchar_t)(0xD800 + (cp >> 10));
  out[1] = (wchar_t)(0xDC00 + (cp & 0x3FF));
  return 2;
}

static bool printable(uint32_t cp) { return cp && cp <= 0x10FFFF && !(cp >= 0xD800 && cp <= 0xDFFF); }

static void rasterize(Slot *s, int kind, int style, int cells, int n) {
  memset(rbits, 0, (size_t)rw * (size_t)rh * 4);
  SetTextColor(rdc, RGB(255, 255, 255));

  if (kind == KIND_DOT) {
    int d = (int)s->cps[0];
    if (d > rw - margin_x) d = rw - margin_x;
    if (d > rh - margin_y) d = rh - margin_y;
    float r = (float)d / 2;
    for (int y = 0; y < d; y++) {
      for (int x = 0; x < d; x++) {
        float dx = (float)x + 0.5f - r, dy = (float)y + 0.5f - r;
        float a = r - sqrtf(dx * dx + dy * dy) + 0.5f;
        uint32_t level = a <= 0 ? 0 : a >= 1 ? 255 : (uint32_t)(a * 255);
        rbits[(size_t)(margin_y + y) * (size_t)rw + (size_t)(margin_x + x)] = level * 0x010101u;
      }
    }
    store(&s->g);
    return;
  }

  wchar_t text[2 * MAX_CPS];
  int len = 0;
  for (int i = 0; i < n; i++)
    if (printable(s->cps[i])) len += utf16(s->cps[i], text + len);
  if (!len) return;
  uint32_t cp = s->cps[0];

  if (kind == KIND_UI) {
    HGDIOBJ old = SelectObject(rdc, ui_fonts[style & 1]);
    SIZE size = { 0 };
    GetTextExtentPoint32W(rdc, text, len, &size);
    ExtTextOutW(rdc, margin_x, margin_y, 0, NULL, text, (UINT)len, NULL);
    store(&s->g);
    s->g.advance = (int16_t)size.cx;
    SelectObject(rdc, old);
    return;
  }

  int w = cells * app.cell_w;
  if (app.set.box_drawing == BOX_BUILTIN && cp >= 0x2500 && cp <= 0x259F &&
      draw_box(cp, margin_x, margin_y, w, app.cell_h)) {
    store(&s->g);
    return;
  }
  int which = font_for(cp);
  HGDIOBJ old = SelectObject(rdc, which ? fallbacks[which - 1] : fonts[style & 3]);
  /* borrowed fonts and combined characters stay inside their cell */
  RECT clip = { margin_x, margin_y, margin_x + w, margin_y + app.cell_h };
  ExtTextOutW(rdc, margin_x, margin_y + text_dy, which || n > 1 ? ETO_CLIPPED : 0, &clip, text, (UINT)len, NULL);
  store(&s->g);
  SelectObject(rdc, old);
}

static const Glyph *lookup(int kind, const uint32_t *cps, int n, int style, int cells) {
  static const Glyph blank = { 0 };
  if (!rdc || n <= 0) return &blank;
  if (n > MAX_CPS) n = MAX_CPS;
  uint32_t tag = 0x80000000u | (uint32_t)kind << 8 | (uint32_t)style << 6 | (uint32_t)cells << 4 | (uint32_t)n;
  uint32_t hash = tag * 2654435761u;
  for (int i = 0; i < n; i++) hash = (hash ^ cps[i]) * 16777619u;
  uint32_t at = hash >> 8;
  for (;;) {
    Slot *s = &slots[at++ & (SLOTS - 1)];
    if (s->tag == tag && !memcmp(s->cps, cps, (size_t)n * sizeof *cps)) return &s->g;
    if (s->tag) continue;
    if (used >= SLOTS * 3 / 4) { overflowed = true; return &blank; }
    used++;
    s->tag = tag;
    memcpy(s->cps, cps, (size_t)n * sizeof *cps);
    rasterize(s, kind, style, cells, n);
    return &s->g;
  }
}

const Glyph *glyph_cell(const uint32_t *cps, int n, int style, int cells) {
  if (n == 1 && cells == 1 && cps[0] < 128) {
    const Glyph **g = &ascii[style & 3][cps[0]];
    if (!*g) *g = lookup(KIND_CELL, cps, 1, style & 3, 1);
    return *g;
  }
  return lookup(KIND_CELL, cps, n, style & 3, cells == 2 ? 2 : 1);
}

const Glyph *glyph_ui(uint32_t cp, bool bold) { return lookup(KIND_UI, &cp, 1, bold ? 1 : 0, 0); }

const Glyph *glyph_dot(int diameter) {
  uint32_t d = diameter > 0 ? (uint32_t)diameter : 1;
  return lookup(KIND_DOT, &d, 1, 0, 0);
}
