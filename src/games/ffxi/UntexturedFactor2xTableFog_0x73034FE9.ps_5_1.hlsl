#include "./common.hlsli"

float4 main(
    float4 v0 : SV_POSITION,
    float4 v1 : TEXCOORD8,
    float4 v2 : COLOR0,
    float3 v3 : COLOR1) : SV_TARGET {
  float4 r1 = saturate(v2);

  const bool unclamp = IsUnclamped();
  float4 r0;
  r0.rgb = r1.rgb * cb3[10].rgb;
  r0.rgb = ClampColor(r0.rgb + r0.rgb, unclamp);
  r0.a = saturate((r1.a * cb3[10].w) * 4.f);

  r0.rgb = ApplySpecular(r0.rgb, v3.rgb, unclamp);

  r0.rgb = ApplyTableFog(r0.rgb, v0);

  return FinalizeOutput(r0, unclamp);
}
