/* gpu.c - Direct3D 11: swap chain, glyph atlas texture, instance buffer. */
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include "gpu.h"
#include <d3d11.h>
#include <dxgi1_3.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cell_vs.h" /* built from cell.hlsl by build.bat */
#include "cell_ps.h"
#include "check.h"

typedef struct {
  int16_t x, y, w, h;
  uint16_t u, v;
  uint32_t color;
} Quad;
static_assert(sizeof(Quad) == 16, "the input layout and cell.hlsl read 16 bytes per instance");

#define RELEASE(type, p) do { if (p) { type##_Release(p); (p) = NULL; } } while (0)

static struct {
  HWND hwnd;
  ID3D11Device *dev;
  ID3D11DeviceContext *ctx;
  IDXGISwapChain2 *chain;
  HANDLE waitable;
  ID3D11RenderTargetView *rtv;
  ID3D11VertexShader *vs;
  ID3D11PixelShader *ps;
  ID3D11InputLayout *layout;
  ID3D11Buffer *constants, *instances;
  unsigned capacity; /* of the instance buffer */
  ID3D11BlendState *blend;
  ID3D11RasterizerState *raster;
  ID3D11Texture2D *atlas;
  ID3D11ShaderResourceView *atlas_view;
  ID3D11Query *done;
  int width, height;
  char name[128];
} g;

static Quad *quads;
static unsigned nquads, quad_capacity, last_quads;

HANDLE gpu_waitable(void) { return g.waitable; }
const char *gpu_name(void) { return g.name; }
unsigned gpu_last_quads(void) { return last_quads; }

static void release_all(void) {
  if (g.ctx) ID3D11DeviceContext_ClearState(g.ctx);
  RELEASE(ID3D11RenderTargetView, g.rtv);
  RELEASE(ID3D11VertexShader, g.vs);
  RELEASE(ID3D11PixelShader, g.ps);
  RELEASE(ID3D11InputLayout, g.layout);
  RELEASE(ID3D11Buffer, g.constants);
  RELEASE(ID3D11Buffer, g.instances);
  RELEASE(ID3D11BlendState, g.blend);
  RELEASE(ID3D11RasterizerState, g.raster);
  RELEASE(ID3D11ShaderResourceView, g.atlas_view);
  RELEASE(ID3D11Texture2D, g.atlas);
  RELEASE(ID3D11Query, g.done);
  if (g.waitable) CloseHandle(g.waitable);
  g.waitable = NULL;
  RELEASE(IDXGISwapChain2, g.chain);
  if (g.ctx) ID3D11DeviceContext_Flush(g.ctx);
  RELEASE(ID3D11DeviceContext, g.ctx);
  RELEASE(ID3D11Device, g.dev);
  g.capacity = 0;
  g.width = g.height = 0;
}

void gpu_shutdown(void) {
  release_all();
  free(quads);
  quads = NULL;
  nquads = quad_capacity = 0;
}

static int atlas_side = GPU_ATLAS_MIN; /* survives a lost device */

static bool create_atlas(int side, ID3D11Texture2D **texture, ID3D11ShaderResourceView **view) {
  D3D11_TEXTURE2D_DESC td = { 0 };
  td.Width = td.Height = (UINT)side;
  td.MipLevels = td.ArraySize = 1;
  td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
  td.SampleDesc.Count = 1;
  td.Usage = D3D11_USAGE_DEFAULT;
  td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
  if (FAILED(ID3D11Device_CreateTexture2D(g.dev, &td, NULL, texture))) return false;
  if (SUCCEEDED(ID3D11Device_CreateShaderResourceView(g.dev, (ID3D11Resource *)*texture, NULL, view))) return true;
  ID3D11Texture2D_Release(*texture);
  *texture = NULL;
  return false;
}

static bool create_swap_chain(void) {
  IDXGIDevice *dxgi = NULL;
  IDXGIAdapter *adapter = NULL;
  IDXGIFactory2 *factory = NULL;
  IDXGISwapChain1 *chain = NULL;
  bool ok = false;

  if (FAILED(ID3D11Device_QueryInterface(g.dev, &IID_IDXGIDevice, (void **)&dxgi))) goto out;
  if (FAILED(IDXGIDevice_GetAdapter(dxgi, &adapter))) goto out;
  DXGI_ADAPTER_DESC ad;
  if (SUCCEEDED(IDXGIAdapter_GetDesc(adapter, &ad)))
    WideCharToMultiByte(CP_UTF8, 0, ad.Description, -1, g.name, sizeof g.name - 1, NULL, NULL);
  if (FAILED(IDXGIAdapter_GetParent(adapter, &IID_IDXGIFactory2, (void **)&factory))) goto out;

  DXGI_SWAP_CHAIN_DESC1 d = { 0 };
  d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
  d.SampleDesc.Count = 1;
  d.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
  d.BufferCount = 2;
  d.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
  d.Scaling = DXGI_SCALING_NONE;
  d.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
  d.Flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
  if (FAILED(IDXGIFactory2_CreateSwapChainForHwnd(factory, (IUnknown *)g.dev, g.hwnd, &d, NULL, NULL, &chain)))
    goto out;
  IDXGIFactory2_MakeWindowAssociation(factory, g.hwnd, DXGI_MWA_NO_ALT_ENTER);
  if (FAILED(IDXGISwapChain1_QueryInterface(chain, &IID_IDXGISwapChain2, (void **)&g.chain))) goto out;
  if (FAILED(IDXGISwapChain2_SetMaximumFrameLatency(g.chain, 1))) goto out;
  g.waitable = IDXGISwapChain2_GetFrameLatencyWaitableObject(g.chain);
  ok = g.waitable != NULL;
out:
  RELEASE(IDXGISwapChain1, chain);
  RELEASE(IDXGIFactory2, factory);
  RELEASE(IDXGIAdapter, adapter);
  RELEASE(IDXGIDevice, dxgi);
  return ok;
}

static bool create_pipeline(void) {
  static const D3D11_INPUT_ELEMENT_DESC elements[] = {
    { "RECT", 0, DXGI_FORMAT_R16G16B16A16_SINT, 0, 0, D3D11_INPUT_PER_INSTANCE_DATA, 1 },
    { "TEXEL", 0, DXGI_FORMAT_R16G16_UINT, 0, 8, D3D11_INPUT_PER_INSTANCE_DATA, 1 },
    { "COLOR", 0, DXGI_FORMAT_R8G8B8A8_UNORM, 0, 12, D3D11_INPUT_PER_INSTANCE_DATA, 1 },
  };
  if (FAILED(ID3D11Device_CreateVertexShader(g.dev, cell_vs, sizeof cell_vs, NULL, &g.vs))) return false;
  if (FAILED(ID3D11Device_CreatePixelShader(g.dev, cell_ps, sizeof cell_ps, NULL, &g.ps))) return false;
  if (FAILED(ID3D11Device_CreateInputLayout(g.dev, elements, 3, cell_vs, sizeof cell_vs, &g.layout))) return false;

  D3D11_BUFFER_DESC cb = { 16, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0 };
  if (FAILED(ID3D11Device_CreateBuffer(g.dev, &cb, NULL, &g.constants))) return false;

  D3D11_BLEND_DESC bd = { 0 };
  bd.RenderTarget[0].BlendEnable = TRUE;
  bd.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC1_COLOR;
  bd.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC1_COLOR;
  bd.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
  bd.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
  bd.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ZERO;
  bd.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
  bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
  if (FAILED(ID3D11Device_CreateBlendState(g.dev, &bd, &g.blend))) return false;

  D3D11_RASTERIZER_DESC rd = { 0 };
  rd.FillMode = D3D11_FILL_SOLID;
  rd.CullMode = D3D11_CULL_NONE;
  if (FAILED(ID3D11Device_CreateRasterizerState(g.dev, &rd, &g.raster))) return false;

  if (!create_atlas(atlas_side, &g.atlas, &g.atlas_view)) return false;

  D3D11_QUERY_DESC qd = { D3D11_QUERY_EVENT, 0 };
  return SUCCEEDED(ID3D11Device_CreateQuery(g.dev, &qd, &g.done));
}

static bool create_all(void) {
  static const D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0 };
  UINT flags = D3D11_CREATE_DEVICE_SINGLETHREADED | D3D11_CREATE_DEVICE_BGRA_SUPPORT;
  HRESULT hr = D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, flags, levels, 2, D3D11_SDK_VERSION,
                                 &g.dev, NULL, &g.ctx);
  if (FAILED(hr)) /* no usable GPU (some VMs): software rasterizer */
    hr = D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_WARP, NULL, flags, levels, 2, D3D11_SDK_VERSION,
                           &g.dev, NULL, &g.ctx);
  if (FAILED(hr) || !create_swap_chain() || !create_pipeline()) {
    release_all();
    return false;
  }
  return true;
}

bool gpu_init(HWND hwnd) {
  g.hwnd = hwnd;
  return create_all();
}

void gpu_lose_device(void) { release_all(); }

bool gpu_begin(int width, int height) {
  nquads = 0;
  if (width <= 0 || height <= 0) return false;
  if (!g.dev) return false;
  if (width != g.width || height != g.height) {
    ID3D11DeviceContext_OMSetRenderTargets(g.ctx, 0, NULL, NULL);
    RELEASE(ID3D11RenderTargetView, g.rtv);
    if (FAILED(IDXGISwapChain2_ResizeBuffers(g.chain, 0, (UINT)width, (UINT)height, DXGI_FORMAT_UNKNOWN,
                                             DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT))) {
      release_all(); /* the next frame starts over */
      return false;
    }
    g.width = width;
    g.height = height;
  }
  if (!g.rtv) {
    ID3D11Texture2D *back = NULL;
    if (FAILED(IDXGISwapChain2_GetBuffer(g.chain, 0, &IID_ID3D11Texture2D, (void **)&back))) return false;
    HRESULT hr = ID3D11Device_CreateRenderTargetView(g.dev, (ID3D11Resource *)back, NULL, &g.rtv);
    ID3D11Texture2D_Release(back);
    if (FAILED(hr)) return false;
  }
  return true;
}

bool gpu_ready(void) {
  return g.dev || create_all();
}

static void push(int x, int y, int w, int h, int u, int v, uint32_t color) {
  if (w <= 0 || h <= 0 || x > 32000 || y > 32000 || x < -32000 || y < -32000) return;
  if (nquads == quad_capacity) {
    unsigned cap = quad_capacity ? quad_capacity * 2 : 4096;
    Quad *grown = cap <= (1u << 20) ? realloc(quads, cap * sizeof *quads) : NULL;
    if (!grown) return;
    quads = grown;
    quad_capacity = cap;
  }
  Quad *q = &quads[nquads++];
  q->x = (int16_t)x;
  q->y = (int16_t)y;
  q->w = (int16_t)(w > 32000 ? 32000 : w);
  q->h = (int16_t)(h > 32000 ? 32000 : h);
  q->u = (uint16_t)u;
  q->v = (uint16_t)v;
  q->color = color;
}

void gpu_quad(int x, int y, int w, int h, int u, int v, uint32_t color) {
  push(x, y, w, h, u, v, color | 0xFF000000u);
}

static int clamp255(int v) { return v < 0 ? 0 : v > 255 ? 255 : v; }

void gpu_round(int x, int y, int w, int h, int radius, int blur, uint32_t color, int alpha) {
  if (w <= 0 || h <= 0) return;
  int most = (w < h ? w : h) / 2;
  if (radius > most) radius = most;
  radius = clamp255(radius);
  blur = clamp255(blur);
  push(x - blur, y - blur, w + 2 * blur, h + 2 * blur, 0xFFFE, radius | blur << 8,
       (color & 0xFFFFFFu) | (uint32_t)clamp255(alpha) << 24);
}

static bool upload_instances(void) {
  if (nquads > g.capacity) {
    RELEASE(ID3D11Buffer, g.instances);
    g.capacity = 0;
    D3D11_BUFFER_DESC bd = { quad_capacity * (UINT)sizeof(Quad), D3D11_USAGE_DYNAMIC,
                             D3D11_BIND_VERTEX_BUFFER, D3D11_CPU_ACCESS_WRITE, 0, 0 };
    if (FAILED(ID3D11Device_CreateBuffer(g.dev, &bd, NULL, &g.instances))) return false;
    g.capacity = quad_capacity;
  }
  D3D11_MAPPED_SUBRESOURCE m;
  if (FAILED(ID3D11DeviceContext_Map(g.ctx, (ID3D11Resource *)g.instances, 0, D3D11_MAP_WRITE_DISCARD, 0, &m)))
    return false;
  memcpy(m.pData, quads, nquads * sizeof *quads);
  ID3D11DeviceContext_Unmap(g.ctx, (ID3D11Resource *)g.instances, 0);
  return true;
}

static bool save_bmp(const wchar_t *path) {
  ID3D11Texture2D *back = NULL, *copy = NULL;
  bool ok = false;
  if (FAILED(IDXGISwapChain2_GetBuffer(g.chain, 0, &IID_ID3D11Texture2D, (void **)&back))) return false;
  D3D11_TEXTURE2D_DESC td;
  ID3D11Texture2D_GetDesc(back, &td);
  td.Usage = D3D11_USAGE_STAGING;
  td.BindFlags = 0;
  td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  td.MiscFlags = 0;
  D3D11_MAPPED_SUBRESOURCE m;
  if (SUCCEEDED(ID3D11Device_CreateTexture2D(g.dev, &td, NULL, &copy))) {
    ID3D11DeviceContext_CopyResource(g.ctx, (ID3D11Resource *)copy, (ID3D11Resource *)back);
    if (SUCCEEDED(ID3D11DeviceContext_Map(g.ctx, (ID3D11Resource *)copy, 0, D3D11_MAP_READ, 0, &m))) {
      BITMAPINFOHEADER bi = { 0 };
      bi.biSize = sizeof bi;
      bi.biWidth = (LONG)td.Width;
      bi.biHeight = -(LONG)td.Height; /* top row first */
      bi.biPlanes = 1;
      bi.biBitCount = 32;
      BITMAPFILEHEADER fh = { 0 };
      fh.bfType = 0x4D42;
      fh.bfOffBits = sizeof fh + sizeof bi;
      fh.bfSize = fh.bfOffBits + td.Width * td.Height * 4;
      HANDLE f = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
      if (f != INVALID_HANDLE_VALUE) {
        DWORD n;
        ok = WriteFile(f, &fh, sizeof fh, &n, NULL) && WriteFile(f, &bi, sizeof bi, &n, NULL);
        for (UINT y = 0; ok && y < td.Height; y++)
          ok = WriteFile(f, (const uint8_t *)m.pData + (size_t)y * m.RowPitch, td.Width * 4, &n, NULL);
        CloseHandle(f);
      }
      ID3D11DeviceContext_Unmap(g.ctx, (ID3D11Resource *)copy, 0);
    }
  }
  RELEASE(ID3D11Texture2D, copy);
  ID3D11Texture2D_Release(back);
  return ok;
}

bool gpu_end(const wchar_t *capture) {
  if (!g.dev || !g.rtv) return false;
  last_quads = nquads;
  float constants[4] = { 2.0f / (float)g.width, 2.0f / (float)g.height, 0, 0 };
  ID3D11DeviceContext_UpdateSubresource(g.ctx, (ID3D11Resource *)g.constants, 0, NULL, constants, 0, 0);

  /* a flip model swap chain unbinds the target on every present */
  ID3D11DeviceContext_OMSetRenderTargets(g.ctx, 1, &g.rtv, NULL);
  D3D11_VIEWPORT vp = { 0, 0, (float)g.width, (float)g.height, 0, 1 };
  ID3D11DeviceContext_RSSetViewports(g.ctx, 1, &vp);
  ID3D11DeviceContext_RSSetState(g.ctx, g.raster);
  ID3D11DeviceContext_OMSetBlendState(g.ctx, g.blend, NULL, 0xFFFFFFFF);

  if (nquads && upload_instances()) {
    UINT stride = sizeof(Quad), offset = 0;
    ID3D11DeviceContext_IASetInputLayout(g.ctx, g.layout);
    ID3D11DeviceContext_IASetPrimitiveTopology(g.ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    ID3D11DeviceContext_IASetVertexBuffers(g.ctx, 0, 1, &g.instances, &stride, &offset);
    ID3D11DeviceContext_VSSetShader(g.ctx, g.vs, NULL, 0);
    ID3D11DeviceContext_VSSetConstantBuffers(g.ctx, 0, 1, &g.constants);
    ID3D11DeviceContext_PSSetShader(g.ctx, g.ps, NULL, 0);
    ID3D11DeviceContext_PSSetShaderResources(g.ctx, 0, 1, &g.atlas_view);
    ID3D11DeviceContext_DrawInstanced(g.ctx, 4, nquads, 0, 0);
  }

  return capture ? save_bmp(capture) : true;
}

bool gpu_present(void) {
  if (!g.chain) return false;
  HRESULT hr = IDXGISwapChain2_Present(g.chain, 1, 0);
  if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET) {
    release_all(); /* driver update or reset: gpu_ready() rebuilds */
    return false;
  }
  return SUCCEEDED(hr);
}

int gpu_atlas_size(void) { return atlas_side; }

bool gpu_atlas_grow(void) {
  ID3D11Texture2D *bigger = NULL;
  ID3D11ShaderResourceView *view = NULL;
  if (!g.dev || atlas_side >= GPU_ATLAS_MAX || !create_atlas(atlas_side * 2, &bigger, &view)) return false;
  RELEASE(ID3D11ShaderResourceView, g.atlas_view);
  RELEASE(ID3D11Texture2D, g.atlas);
  g.atlas = bigger;
  g.atlas_view = view;
  atlas_side *= 2;
  return true;
}

void gpu_atlas_upload(int x, int y, int w, int h, const uint32_t *bgra) {
  if (!g.ctx) return; /* the device is gone; the next one gets a fresh atlas */
  ASSERT(x >= 0 && y >= 0 && w > 0 && h > 0 && x + w <= atlas_side && y + h <= atlas_side);
  D3D11_BOX box = { (UINT)x, (UINT)y, 0, (UINT)(x + w), (UINT)(y + h), 1 };
  ID3D11DeviceContext_UpdateSubresource(g.ctx, (ID3D11Resource *)g.atlas, 0, &box, bgra, (UINT)w * 4, 0);
}

void gpu_wait_idle(void) {
  if (!g.ctx) return;
  ID3D11DeviceContext_End(g.ctx, (ID3D11Asynchronous *)g.done);
  BOOL finished = FALSE;
  while (ID3D11DeviceContext_GetData(g.ctx, (ID3D11Asynchronous *)g.done, &finished, sizeof finished, 0) == S_FALSE)
    YieldProcessor();
}
