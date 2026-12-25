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
Texture2D<float4> t0[8] : register(t0, space0);

// Vanilla keeps the original UNORM saturation points.
bool IsUnclamped() {
  return RENODX_TONE_MAP_TYPE > 0.f;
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

float3 ApplyFog(float3 color, float fog_factor) {
  return lerp(cb3[0].rgb, color, saturate(fog_factor));
}

float3 ApplyTableFog(float3 color, float4 position) {
  const float fog_coord = (asuint(cb3[0].w) != 0u) ? position.z : position.w;
  return ApplyFog(color, (cb3[9].y - fog_coord) / cb3[9].z);
}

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

float4 FinalizeOutput(float4 color, bool unclamp) {
  return unclamp ? float4(max(0.f, color.rgb), saturate(color.a)) : saturate(color);
}

#endif  // SRC_FFXI_COMMON_HLSLI_
