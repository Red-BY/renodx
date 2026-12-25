#include "./shared.h"

cbuffer cb3 : register(b3, space1) {
  float4 cb3[68];
}

SamplerState s0[8] : register(s0, space0);
Texture2D<float4> t0[8] : register(t0, space0);

float4 main(
    float4 v0 : SV_POSITION,
    float4 v1 : TEXCOORD8,
    float4 v2 : COLOR0,
    float4 v3 : COLOR1,
    float4 v4 : TEXCOORD9,
    float4 v5 : TEXCOORD0,
    float4 v6 : TEXCOORD1,
    float4 v7 : TEXCOORD2,
    float4 v8 : TEXCOORD3) : SV_TARGET {
  float4 r0 = t0[0].Sample(s0[0], v5.xy);
  float4 r1 = t0[1].Sample(s0[1], v6.xy);
  float4 r2 = saturate(v7);
  float4 r3 = saturate(v8);

  float3 n = r1.rgb * 2.f - 1.f;
  float3 l = saturate(v3.rgb) * 2.f - 1.f;
  float ndotl = saturate(dot(n, l));

  float4 r4 = ndotl * r2 + r3;
  float4 r5 = r4 * r0;
  r5 += r5;
  r5.a = saturate(v2.a) * r0.a * 4.f;

  uint alpha_u8 = (uint)(r5.a * 255.f + 0.0001f);
  if (asuint(cb3[8].z) >= alpha_u8) {
    discard;
  }

  float fog_factor = saturate(v4.x);
  r5.rgb = lerp(cb3[0].rgb, r5.rgb, fog_factor);

  const bool unclamp = (RENODX_PEAK_WHITE_NITS > 0.f) && (RENODX_TONE_MAP_TYPE > 0.f);
  return unclamp ? float4(max(0.f, r5.rgb), saturate(r5.a)) : saturate(r5);
}
