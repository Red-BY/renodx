#include "./common.hlsli"

float4 main(
    float4 v0 : SV_POSITION,
    float4 v1 : TEXCOORD8,
    float4 v2 : COLOR0,
    float3 v3 : COLOR1,
    float4 v4 : TEXCOORD9,
    float4 v5 : TEXCOORD0) : SV_TARGET {
  float4 r0 = saturate(v2);
  r0.rgb = ApplySpecular(r0.rgb, v3.rgb, false);

  AlphaTest(r0.a);

  // CUSTOM: Scale after the original clamps. Alpha is the blend factor and coverage, so it stays.
  if (IsUiScaled()) r0.rgb /= UI_HEADROOM;
  return r0;
}
