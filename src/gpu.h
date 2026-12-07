/* gpu.h - the whole GPU side: a list of textured, solid or rounded rectangles,
 * drawn in order with one instanced draw call. UI thread only. */
#ifndef GPU_H
#define GPU_H

#include <windows.h>
#include <stdbool.h>
#include <stdint.h>

#define GPU_ATLAS 2048   /* glyph atlas side in texels */
#define GPU_SOLID 0xFFFF /* as u: fill with the color instead of sampling */

bool gpu_init(HWND hwnd);
bool gpu_ready(void); /* rebuilds the device if it was lost */
void gpu_shutdown(void);

/* Signalled when the swap chain can take another frame. Wait on it before
 * building a frame that will be presented, for the lowest latency. */
HANDLE gpu_waitable(void);

bool gpu_begin(int width, int height);
/* color is a COLORREF. (u, v) is the top left texel, same size as the quad. */
void gpu_quad(int x, int y, int w, int h, int u, int v, uint32_t color);
/* An antialiased rounded rectangle. blur > 0 makes it a soft shadow that fades
 * out over `blur` pixels on each side of the edge. alpha: 0..255. */
void gpu_round(int x, int y, int w, int h, int radius, int blur, uint32_t color, int alpha);
/* Draws what was queued. capture: also write the picture to this BMP file. */
bool gpu_end(const wchar_t *capture);
bool gpu_present(void); /* at the next vertical blank */

void gpu_atlas_upload(int x, int y, int w, int h, const uint32_t *bgra);
void gpu_wait_idle(void);   /* blocks until the GPU finished; for benchmarks */
void gpu_lose_device(void); /* for testing recovery */
const char *gpu_name(void);
unsigned gpu_last_quads(void);

#endif
