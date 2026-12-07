// One instance is one rectangle. Text is blended with dual source blending, so
// ClearType's separate red, green and blue coverage works over any background.

cbuffer Frame : register(b0) {
  float2 pixel_to_ndc; // 2 / viewport size
  float2 unused;
};

Texture2D<float4> atlas : register(t0);

struct Instance {
  int4 rect : RECT;     // x, y, width, height in pixels
  uint2 uv : TEXEL;     // top left texel, or 0xFFFF for a solid fill
  float4 color : COLOR;
};

struct Varying {
  float4 pos : SV_Position;
  float2 texel : TEXCOORD0;
  nointerpolation float3 color : COLOR;
  nointerpolation uint solid : SOLID;
};

Varying vs_main(Instance i, uint id : SV_VertexID) {
  float2 corner = float2(id & 1, id >> 1);
  float2 offset = corner * float2(i.rect.zw);
  float2 p = float2(i.rect.xy) + offset;
  Varying o;
  o.pos = float4(p.x * pixel_to_ndc.x - 1, 1 - p.y * pixel_to_ndc.y, 0, 1);
  o.solid = i.uv.x == 0xFFFF ? 1 : 0;
  o.texel = float2(i.uv) + offset;
  o.color = i.color.rgb;
  return o;
}

struct Output {
  float4 color : SV_Target0;
  float4 coverage : SV_Target1;
};

Output ps_main(Varying v) {
  Output o;
  float3 c = 1;
  if (!v.solid) c = atlas.Load(int3(v.texel, 0)).rgb;
  o.color = float4(v.color, 1);
  o.coverage = float4(c, 1);
  return o;
}
