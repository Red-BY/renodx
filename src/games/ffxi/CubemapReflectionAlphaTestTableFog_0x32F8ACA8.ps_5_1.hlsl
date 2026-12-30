#include "./common.hlsli"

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

  const bool unclamp = IsUnclamped();
  float4 r1;
  r1.rgb = r0.rgb * r2.rgb;
  r1.rgb = ClampColor(r1.rgb + r1.rgb, unclamp);
  r1.a = saturate((r0.a * cb3[10].w) * 2.f);

  float3 cube_dir = normalize(v6.xyz);
  float4 env = t1[1].Sample(s0[1], cube_dir);
  float3 env_scaled = env.rgb * cb3[10].rgb * 4.f;
  if (!unclamp) {
    env_scaled = saturate(env_scaled);
  }
  float alpha_sum = saturate(r1.a + env.a);
  r1.rgb = ClampColor(env_scaled * r1.a + r1.rgb, unclamp);
  r1.a = saturate(alpha_sum);

  r1.rgb = ApplySpecular(r1.rgb, v3.rgb, unclamp);

  AlphaTest(r1.a);

  r1.rgb = ApplyTableFog(r1.rgb, v0);

  return FinalizeOutput(r1, unclamp);
}
