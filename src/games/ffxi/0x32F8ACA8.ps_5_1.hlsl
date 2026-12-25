#include "./shared.h"

cbuffer cb3 : register(b3, space1) {
  float4 cb3[68];
}

SamplerState s0[8] : register(s0, space0);
Texture2D<float4> t0[8] : register(t0, space0);
TextureCube<float4> t1[8] : register(t8, space0);

float4 main(
    float4 v0 : SV_POSITION,
    float4 v1 : TEXCOORD8,
    float3 v2 : COLOR0,
    float3 v3 : COLOR1,
    float4 v4 : TEXCOORD9,
    float4 v5 : TEXCOORD0,
    float4 v6 : TEXCOORD1) : SV_TARGET {
  float4 r0 = t0[0].Sample(s0[0], v5.xy);
  float3 r2 = saturate(v2.rgb);

  const bool unclamp = (RENODX_PEAK_WHITE_NITS > 0.f) && (RENODX_TONE_MAP_TYPE > 0.f);
  float4 r1;
  r1.rgb = r0.rgb * r2.rgb;
  r1.rgb = unclamp ? max(0.f, r1.rgb + r1.rgb) : saturate(r1.rgb + r1.rgb);
  r1.a = saturate((r0.a * cb3[10].w) * 2.f);

  float3 cube_dir = normalize(v6.xyz);
  float4 env = t1[1].Sample(s0[1], cube_dir);
  float3 env_scaled = env.rgb * cb3[10].rgb * 4.f;
  if (!unclamp) {
    env_scaled = saturate(env_scaled);
  }
  float alpha_sum = saturate(r1.a + env.a);
  r1.rgb = unclamp ? max(0.f, env_scaled * r1.a + r1.rgb) : saturate(env_scaled * r1.a + r1.rgb);
  r1.a = saturate(alpha_sum);

  float3 spec = unclamp ? (saturate(v3.rgb) + r1.rgb) : saturate(saturate(v3.rgb) + r1.rgb);
  r1.rgb = (asuint(cb3[9].w) != 0u) ? spec : r1.rgb;

  uint alpha_u8 = (uint)(r1.a * 255.f + 0.0001f);
  if (asuint(cb3[8].z) >= alpha_u8) {
    discard;
  }

  float fog_coord = (asuint(cb3[0].w) != 0u) ? v0.z : v0.w;
  float fog_factor = saturate((cb3[9].y - fog_coord) / cb3[9].z);
  r1.rgb = lerp(cb3[0].rgb, r1.rgb, fog_factor);

  return unclamp ? float4(max(0.f, r1.rgb), saturate(r1.a)) : saturate(r1);
}
