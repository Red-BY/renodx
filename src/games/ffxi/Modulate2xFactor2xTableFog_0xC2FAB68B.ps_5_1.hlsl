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

  const bool unclamp = IsUnclamped();
  float4 r1 = r0 * r2;
  r1.rgb = ClampColor(r1.rgb + r1.rgb, unclamp);
  r1.a = saturate(r1.a + r1.a);

  r1.rgb *= cb3[10].rgb;
  r1.rgb = ClampColor(r1.rgb + r1.rgb, unclamp);
  r1.a = saturate((r1.a * cb3[10].w) * 4.f);

  r1.rgb = ApplySpecular(r1.rgb, v3.rgb, unclamp);
  r1.rgb = ApplyTableFog(r1.rgb, v0);

  return FinalizeOutput(r1, unclamp);
}
