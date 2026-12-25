#include "./shared.h"

cbuffer cb3 : register(b3, space1) {
  float4 cb3[68];
}

float4 main(
    float4 v0 : SV_POSITION,
    float4 v1 : TEXCOORD8,
    float4 v2 : COLOR0,
    float3 v3 : COLOR1) : SV_TARGET {
  float4 r1 = saturate(v2);

  const bool unclamp = (RENODX_PEAK_WHITE_NITS > 0.f) && (RENODX_TONE_MAP_TYPE > 0.f);
  float4 r0;
  r0.rgb = r1.rgb * cb3[10].rgb;
  r0.rgb = unclamp ? max(0.f, r0.rgb + r0.rgb) : saturate(r0.rgb + r0.rgb);
  r0.a = saturate((r1.a * cb3[10].w) * 4.f);

  float3 spec = unclamp ? (saturate(v3.rgb) + r0.rgb) : saturate(saturate(v3.rgb) + r0.rgb);
  r0.rgb = (asuint(cb3[9].w) != 0u) ? spec : r0.rgb;

  float fog_coord = (asuint(cb3[0].w) != 0u) ? v0.z : v0.w;
  float fog_factor = saturate((cb3[9].y - fog_coord) / cb3[9].z);
  r0.rgb = lerp(cb3[0].rgb, r0.rgb, fog_factor);

  return unclamp ? float4(max(0.f, r0.rgb), saturate(r0.a)) : saturate(r0);
}
