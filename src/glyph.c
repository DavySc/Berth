/* glyph.c - GDI rasterizes, once per glyph; the GPU draws from the atlas after
 * that. GDI keeps the same look, hinting and ClearType settings as any other
 * Windows program. Block and line characters are drawn here too, so they join
 * up exactly at any line height. */
#include "berth.h"
#include "check.h"
#include "glyph.h"
#include "gpu.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <usp10.h>

/* ------------------------------------------------------------------ fonts */
static const char *const font_candidates[] = {
  "Cascadia Mono", "Cascadia Code", "Consolas", "JetBrains Mono", "Fira Code", "Fira Mono",
  "Hack", "Source Code Pro", "IBM Plex Mono", "Iosevka", "DejaVu Sans Mono", "Ubuntu Mono",
  "Lucida Console", "Courier New",
};
#define NCANDIDATES ((int)(sizeof font_candidates / sizeof font_candidates[0]))
static const char *installed[NCANDIDATES];
static int ninstalled;

/* tried in this order; MS Gothic is CJK, SimSun-ExtB the rarer CJK beyond U+FFFF */
static const wchar_t *const fallback_faces[] = { L"Segoe UI Symbol", L"Segoe UI Emoji", L"MS Gothic", L"Malgun Gothic",
                                                 L"SimSun-ExtB" };
enum { FALLBACK_EMOJI = 1 };
#define NFALLBACK ((int)(sizeof fallback_faces / sizeof fallback_faces[0]))

static HFONT fonts[4]; /* bit 0 bold, bit 1 italic */
static HFONT fallbacks[NFALLBACK];
static HFONT ui_fonts[2];
static int text_dy, underline_y, ui_height;
static uint8_t glyph_font[65536]; /* BMP only: 0 unknown, 1 primary, 2+n fallback n */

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

/* Does `font` have a character beyond U+FFFF? GetGlyphIndices only knows the
 * BMP; Uniscribe shapes the surrogate pair and gives glyph 0 when it cannot. */
static bool has_supplementary(HFONT font, uint32_t cp) {
  wchar_t pair[2] = { (wchar_t)(0xD800 + ((cp - 0x10000) >> 10)), (wchar_t)(0xDC00 + ((cp - 0x10000) & 0x3FF)) };
  HGDIOBJ old = SelectObject(rdc, font);
  SCRIPT_CACHE cache = NULL;
  SCRIPT_ITEM items[3]; /* one run and the terminator, with room to spare */
  SCRIPT_VISATTR attrs[4];
  WORD glyphs[4] = { 0 }, clusters[2];
  int nitems = 0, nglyphs = 0;
  bool has = SUCCEEDED(ScriptItemize(pair, 2, 2, NULL, NULL, items, &nitems)) &&
             SUCCEEDED(ScriptShape(rdc, &cache, pair, 2, 4, &items[0].a, glyphs, clusters, attrs, &nglyphs)) &&
             nglyphs > 0 && glyphs[0] != 0;
  (void)ScriptFreeCache(&cache); /* cannot fail for a cache it filled */
  SelectObject(rdc, old);
  return has;
}

/* Which font can draw this character: 0 primary, 1+n fallback n. */
static int font_for(uint32_t cp) {
  if (cp < 0x80) return 0;
  if (cp >= 0x10000) { /* rare enough to ask each time a glyph is rasterized */
    if (has_supplementary(fonts[0], cp)) return 0;
    bool pictograph = cp >= 0x1F000 && cp <= 0x1FAFF;
    if (pictograph && has_supplementary(fallbacks[FALLBACK_EMOJI], cp)) return 1 + FALLBACK_EMOJI;
    for (int i = 0; i < NFALLBACK; i++)
      if (has_supplementary(fallbacks[i], cp)) return 1 + i;
    return 0;
  }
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

/* U+2500..U+257F as arms: left | right << 2 | up << 4 | down << 6, where each is
 * 0 none, 1 light, 2 heavy, 3 double. Generated from the Unicode names. Arcs and
 * diagonals are 0 and drawn separately. */
static const uint8_t box_arms[128] = {
  0x05, 0x0A, 0x50, 0xA0, 0x05, 0x0A, 0x50, 0xA0, /* U+2500 */
  0x05, 0x0A, 0x50, 0xA0, 0x44, 0x48, 0x84, 0x88, /* U+2508 */
  0x41, 0x42, 0x81, 0x82, 0x14, 0x18, 0x24, 0x28, /* U+2510 */
  0x11, 0x12, 0x21, 0x22, 0x54, 0x58, 0x64, 0x94, /* U+2518 */
  0xA4, 0x68, 0x98, 0xA8, 0x51, 0x52, 0x61, 0x91, /* U+2520 */
  0xA1, 0x62, 0x92, 0xA2, 0x45, 0x46, 0x49, 0x4A, /* U+2528 */
  0x85, 0x86, 0x89, 0x8A, 0x15, 0x16, 0x19, 0x1A, /* U+2530 */
  0x25, 0x26, 0x29, 0x2A, 0x55, 0x56, 0x59, 0x5A, /* U+2538 */
  0x65, 0x95, 0xA5, 0x66, 0x69, 0x96, 0x99, 0x6A, /* U+2540 */
  0x9A, 0xA6, 0xA9, 0xAA, 0x05, 0x0A, 0x50, 0xA0, /* U+2548 */
  0x0F, 0xF0, 0x4C, 0xC4, 0xCC, 0x43, 0xC1, 0xC3, /* U+2550 */
  0x1C, 0x34, 0x3C, 0x13, 0x31, 0x33, 0x5C, 0xF4, /* U+2558 */
  0xFC, 0x53, 0xF1, 0xF3, 0x4F, 0xC5, 0xCF, 0x1F, /* U+2560 */
  0x35, 0x3F, 0x5F, 0xF5, 0xFF, 0x00, 0x00, 0x00, /* U+2568 */
  0x00, 0x00, 0x00, 0x00, 0x01, 0x10, 0x04, 0x40, /* U+2570 */
  0x02, 0x20, 0x08, 0x80, 0x09, 0x90, 0x06, 0x60, /* U+2578 */
};

/* Dashed characters: how many dashes per cell, 0 for the others. */
static int box_dashes(uint32_t cp) {
  if (cp >= 0x2504 && cp <= 0x2507) return 3;
  if (cp >= 0x2508 && cp <= 0x250B) return 4;
  return cp >= 0x254C && cp <= 0x254F ? 2 : 0;
}

/* One stroke of one arm. Arms are numbered left, right, up, down and run from
 * their cell edge to the middle, then `past` beyond the crossing line's centre
 * (negative: stop short of it), covering that line's thickness `cross`. `off`
 * moves the stroke sideways, for double lines. Every straight stroke is centred
 * on (x + w / 2, y + h / 2), which is what makes neighbouring cells meet. */
static void box_arm(int arm, int x, int y, int w, int h, int t, int off, int past, int cross) {
  bool horizontal = arm < 2, from_start = arm == 0 || arm == 2;
  int mid = horizontal ? x + w / 2 : y + h / 2;
  int side = (horizontal ? y + h / 2 : x + w / 2) + off - t / 2;
  int lo = horizontal ? x : y, hi = lo + (horizontal ? w : h);
  if (from_start) hi = mid + past - cross / 2 + cross;
  else lo = mid - past - cross / 2;
  if (horizontal) fill(lo, side, hi - lo, t, 255);
  else fill(side, lo, t, hi - lo, 255);
}

static void box_joined(const int arm[4], int x, int y, int w, int h, int light) {
  int heavy = light * 2 + 1;
  for (int a = 0; a < 4; a++) {
    if (!arm[a]) continue;
    /* the two arms crossing this one, and the one continuing it */
    int p0 = arm[a < 2 ? 2 : 0], p1 = arm[a < 2 ? 3 : 1], opposite = arm[a ^ 1];
    bool double_cross = p0 == 3 || p1 == 3;
    int cross = light;
    if (!double_cross && (p0 == 2 || p1 == 2)) cross = heavy;
    for (int s = arm[a] == 3 ? -1 : 0; s <= (arm[a] == 3 ? 1 : 0); s += 2) {
      int past = 0; /* meet in the middle */
      if (double_cross) {
        /* a double line turns at the near line on the side that has an arm,
         * and wraps round to the far line on the side that has none */
        if (arm[a] == 3) past = (s < 0 ? p0 : p1) ? -light : light;
        else if (p0 && p1) past = opposite ? 0 : -light;
        else past = light;
      }
      box_arm(a, x, y, w, h, arm[a] == 2 ? heavy : light, s * light, past, cross);
    }
  }
}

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
  if (cp < 0x2500 || cp > 0x257F) return false;
  int light = app_scale(1) > 0 ? app_scale(1) : 1;
  int mx = x + w / 2, my = y + h / 2; /* where every line is centred */
  if (cp >= 0x256D && cp <= 0x2573) { /* arcs and diagonals */
    HPEN pen = CreatePen(PS_SOLID, light, RGB(255, 255, 255));
    HGDIOBJ old = SelectObject(rdc, pen);
    if (cp <= 0x2570) {
      int sx = cp == 0x256D || cp == 0x2570 ? 1 : -1; /* horizontal arm: right or left */
      int sy = cp <= 0x256E ? 1 : -1;                 /* vertical arm: down or up */
      int r = (w < h ? w : h) / 2;
      /* LineTo leaves out its last pixel */
      MoveToEx(rdc, sx > 0 ? x + w - 1 : x, my, NULL);
      LineTo(rdc, mx + sx * r, my);
      POINT bez[3] = { { mx + sx * r / 3, my }, { mx, my + sy * r / 3 }, { mx, my + sy * r } };
      PolyBezierTo(rdc, bez, 3);
      LineTo(rdc, mx, sy > 0 ? y + h : y - 1);
    } else {
      if (cp != 0x2572) { MoveToEx(rdc, x + w, y, NULL); LineTo(rdc, x, y + h); }
      if (cp != 0x2571) { MoveToEx(rdc, x, y, NULL); LineTo(rdc, x + w, y + h); }
    }
    SelectObject(rdc, old);
    DeleteObject(pen);
    return true;
  }
  int packed_arms = box_arms[cp - 0x2500];
  int arm[4] = { packed_arms & 3, packed_arms >> 2 & 3, packed_arms >> 4 & 3, packed_arms >> 6 & 3 };
  int dashes = box_dashes(cp);
  if (dashes) {
    bool horizontal = arm[0] != 0;
    int t = (horizontal ? arm[0] : arm[2]) == 2 ? light * 2 + 1 : light;
    int length = horizontal ? w : h;
    for (int i = 0; i < dashes; i++) {
      int from = length * i / dashes, to = length * (i + 1) / dashes;
      int gap = (to - from) / 3 > 0 ? (to - from) / 3 : 1;
      if (horizontal) fill(x + from, my - t / 2, to - from - gap, t, 255);
      else fill(mx - t / 2, y + from, t, to - from - gap, 255);
    }
    return true;
  }
  box_joined(arm, x, y, w, h, light);
  return true;
}

/* ------------------------------------------------------------------ cache */
enum { KIND_CELL, KIND_UI, KIND_DOT };
#define MAX_CPS 12
#define SLOTS 16384 /* power of two */
static_assert((SLOTS & (SLOTS - 1)) == 0, "lookup masks with SLOTS - 1");
static_assert(MAX_CPS <= 15, "the tag has four bits for the count");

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
  int side = gpu_atlas_size();
  if (shelf_x + w > side) {
    shelf_y += shelf_h;
    shelf_x = shelf_h = 0;
  }
  if (w > side || shelf_y + h > side) return false;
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
