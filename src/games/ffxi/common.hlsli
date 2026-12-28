#ifndef SRC_FFXI_COMMON_HLSLI_
#define SRC_FFXI_COMMON_HLSLI_

#include "./shared.h"

// dgVoodoo2 fixed-function state:
// [0].rgb fog color, [0].w fog coordinate select, [8].z alpha reference,
// [9].y fog end, [9].z fog range, [9].w specular enable, [10] texture factor.
cbuffer cb3 : register(b3, space1) {
  float4 cb3[68];
}

SamplerState s0[8] : register(s0, space0);
#ifdef FFXI_INTERFACE_COMPOSITE_ARRAY
Texture2DArray<float4> t0[8] : register(t0, space0);
#else
Texture2D<float4> t0[8] : register(t0, space0);
#endif

// Vanilla keeps the original UNORM saturation points.
bool IsUnclamped() {
  return RENODX_TONE_MAP_TYPE > 0.f;
}

// addon.cpp sets this before every draw of each shader that reads it.
bool IsUiScaled() {
  return shader_injection.custom_is_scene_blit > 3.5f;
}

// addon.cpp sets custom_scene_text_mode before every draw of each shader that reads it:
// 0 = world draw, 1 = scene text, 2 = scene text with MAX blend.
bool IsSceneText() {
  return shader_injection.custom_scene_text_mode > 0.5f;
}

// Cancels the Game Brightness scale of the display blit, so scene text lands at UI Brightness.
// Vanilla is not scaled because its display blit clamps to [0, 1].
float3 ScaleSceneText(float3 color, bool is_scene_text) {
  if (is_scene_text && IsUnclamped()) {
    color = renodx::color::srgb::EncodeSafe(renodx::draw::InvertIntermediatePass(color));
  }
  return color;
}

float3 ClampColor(float3 color, bool unclamp) {
  return unclamp ? max(0.f, color) : saturate(color);
}

float3 ApplySpecular(float3 color, float3 specular, bool unclamp) {
  const float3 lit = unclamp ? (saturate(specular) + color) : saturate(saturate(specular) + color);
  return (asuint(cb3[9].w) != 0u) ? lit : color;
}

void AlphaTest(float alpha) {
  const uint alpha_u8 = (uint)(alpha * 255.f + 0.0001f);
  if (asuint(cb3[8].z) >= alpha_u8) {
    discard;
  }
}

#ifdef FFXI_INTERFACE_COMPOSITE_ARRAY
// The original 0x41CE20BC, for a 2-slice UI buffer (slice 0: interface, slice 1: scene copy) holding RGB / UI_HEADROOM.
// Limits each interface texel before bilinear filtering so additive glyphs do not bleed past UI white.
float4 ComputeInterfaceComposite(float2 uv, float3 specular, bool is_min) {
  uint width;
  uint height;
  uint elements;
  t0[0].GetDimensions(width, height, elements);
  const float2 size = float2(width, height);
  const int2 max_coord = int2(width, height) - 1;
  const float2 position = uv * size - 0.5f;
  const float2 base = floor(position);
  const float2 weight = position - base;
  const int2 c0 = clamp(int2(base), int2(0, 0), max_coord);
  const int2 c1 = clamp(int2(base) + 1, int2(0, 0), max_coord);

  float4 t00 = t0[0].Load(int4(c0.x, c0.y, 0, 0));
  float4 t10 = t0[0].Load(int4(c1.x, c0.y, 0, 0));
  float4 t01 = t0[0].Load(int4(c0.x, c1.y, 0, 0));
  float4 t11 = t0[0].Load(int4(c1.x, c1.y, 0, 0));

  t00.rgb *= UI_HEADROOM;
  t10.rgb *= UI_HEADROOM;
  t01.rgb *= UI_HEADROOM;
  t11.rgb *= UI_HEADROOM;

  if (is_min) {
    t00.rgb = clamp(t00.rgb, 0.f, max(t0[0].Load(int4(c0.x, c0.y, 1, 0)).rgb * UI_HEADROOM, 1.f));
    t10.rgb = clamp(t10.rgb, 0.f, max(t0[0].Load(int4(c1.x, c0.y, 1, 0)).rgb * UI_HEADROOM, 1.f));
    t01.rgb = clamp(t01.rgb, 0.f, max(t0[0].Load(int4(c0.x, c1.y, 1, 0)).rgb * UI_HEADROOM, 1.f));
    t11.rgb = clamp(t11.rgb, 0.f, max(t0[0].Load(int4(c1.x, c1.y, 1, 0)).rgb * UI_HEADROOM, 1.f));
  } else {
    t00.rgb = saturate(t00.rgb);
    t10.rgb = saturate(t10.rgb);
    t01.rgb = saturate(t01.rgb);
    t11.rgb = saturate(t11.rgb);
  }

  float4 color = lerp(lerp(t00, t10, weight.x), lerp(t01, t11, weight.x), weight.y);
  color.rgb = ApplySpecular(color.rgb, specular, is_min);
  AlphaTest(color.a);
  return color;
}
#endif

float3 ApplyFog(float3 color, float fog_factor) {
  return lerp(cb3[0].rgb, color, saturate(fog_factor));
}

float3 ApplyTableFog(float3 color, float4 position) {
  const float fog_coord = (asuint(cb3[0].w) != 0u) ? position.z : position.w;
  return ApplyFog(color, (cb3[9].y - fog_coord) / cb3[9].z);
}

#ifndef FFXI_INTERFACE_COMPOSITE_ARRAY
// The original does not saturate this result before alpha test, fog, or output.
float4 ComputeBumpLighting(
    float2 diffuse_uv,
    float2 normal_uv,
    float3 light_direction,
    float4 light_color,
    float4 ambient_color,
    float alpha) {
  float4 r0 = t0[0].Sample(s0[0], diffuse_uv);
  float4 r1 = t0[1].Sample(s0[1], normal_uv);
  float4 r2 = saturate(light_color);
  float4 r3 = saturate(ambient_color);

  float3 n = r1.rgb * 2.f - 1.f;
  float3 l = saturate(light_direction) * 2.f - 1.f;
  float ndotl = saturate(dot(n, l));

  float4 r4 = ndotl * r2 + r3;
  float4 r5 = r4 * r0;
  r5 += r5;
  r5.a = saturate(alpha) * r0.a * 4.f;
  return r5;
}
#endif

float4 FinalizeOutput(float4 color, bool unclamp) {
  return unclamp ? float4(max(0.f, color.rgb), saturate(color.a)) : saturate(color);
}

#endif  // SRC_FFXI_COMMON_HLSLI_
