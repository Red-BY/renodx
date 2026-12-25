#include "./common.hlsli"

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
  float4 r5 = ComputeBumpLighting(v5.xy, v6.xy, v3.rgb, v7, v8, v2.a);
  AlphaTest(r5.a);
  r5.rgb = ApplyFog(r5.rgb, v4.x);
  return FinalizeOutput(r5, IsUnclamped());
}
