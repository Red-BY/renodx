#include "./common.hlsli"

float4 main(
    float4 v0 : SV_POSITION,
    float4 v1 : TEXCOORD8,
    float4 v2 : COLOR0,
    float3 v3 : COLOR1,
    float4 v4 : TEXCOORD9,
    float4 v5 : TEXCOORD0) : SV_TARGET {
  float4 r0 = t0[0].Sample(s0[0], v5.xy);
  float4 r2 = saturate(v2);
  float4 r1 = r0 * r2;
  r1 = saturate(r1 + r1);
  r1.rgb = ApplySpecular(r1.rgb, v3.rgb, false);

  AlphaTest(r1.a);

  // CUSTOM: Scale after the original clamps. Alpha is the blend factor and coverage, so it stays.
  if (IsUiScaled()) r1.rgb /= UI_HEADROOM;
  return r1;
}
