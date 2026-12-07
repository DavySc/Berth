// One instance is one rectangle: a solid fill, a glyph from the atlas, or an
// antialiased rounded shape. Everything is blended with dual source blending, so
// ClearType's separate red, green and blue coverage works over any background.

cbuffer Frame : register(b0) {
  float2 pixel_to_ndc; // 2 / viewport size
  float2 unused;
};

Texture2D<float4> atlas : register(t0);

struct Instance {
  int4 rect : RECT;     // x, y, width, height in pixels
  uint2 uv : TEXEL;     // top left texel; x = 0xFFFF: solid fill; x = 0xFFFE:
                        // rounded shape, y = corner radius | blur << 8
  float4 color : COLOR; // alpha is only used by rounded shapes
};

struct Varying {
  float4 pos : SV_Position;
  float2 texel : TEXCOORD0; // rounded shapes: position relative to the center
  nointerpolation float4 color : COLOR;
  nointerpolation float4 shape : SHAPE; // half width, half height, radius, blur
  nointerpolation uint kind : KIND;     // 0 glyph, 1 solid, 2 rounded
};

Varying vs_main(Instance i, uint id : SV_VertexID) {
  float2 corner = float2(id & 1, id >> 1);
  float2 offset = corner * float2(i.rect.zw);
  float2 p = float2(i.rect.xy) + offset;
  Varying o;
  o.pos = float4(p.x * pixel_to_ndc.x - 1, 1 - p.y * pixel_to_ndc.y, 0, 1);
  o.kind = i.uv.x == 0xFFFF ? 1 : i.uv.x == 0xFFFE ? 2 : 0;
  o.texel = float2(i.uv) + offset;
  o.color = i.color;
  o.shape = 0;
  if (o.kind == 2) {
    float2 half_size = float2(i.rect.zw) / 2;
    float blur = i.uv.y >> 8;
    o.texel = offset - half_size;
    // the quad of a blurred shape reaches `blur` pixels past the shape
    o.shape = float4(half_size - blur, i.uv.y & 255, blur);
  }
  return o;
}

struct Output {
  float4 color : SV_Target0;
  float4 coverage : SV_Target1;
};

Output ps_main(Varying v) {
  Output o;
  float3 c = 1;
  if (v.kind == 0) {
    c = atlas.Load(int3(v.texel, 0)).rgb;
  } else if (v.kind == 2) {
    // signed distance to a rounded box, in pixels
    float2 q = abs(v.texel) - v.shape.xy + v.shape.z;
    float d = length(max(q, 0)) + min(max(q.x, q.y), 0) - v.shape.z;
    float inside = v.shape.w > 0 ? 1 - smoothstep(-v.shape.w, v.shape.w, d) : saturate(0.5 - d);
    c = inside * v.color.a;
  }
  o.color = float4(v.color.rgb, 1);
  o.coverage = float4(c, 1);
  return o;
}
