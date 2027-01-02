#include "./common.hlsli"

// 3Dmigoto declarations
#define cmp -

void main(
  float4 v0 : SV_POSITION0,
  float4 v1 : TEXCOORD8,
  float4 v2 : COLOR0,
  float4 v3 : COLOR1,
  float4 v4 : TEXCOORD9,
  float4 v5 : TEXCOORD0,
  float4 v6 : TEXCOORD1,
  float4 v7 : TEXCOORD2,
  float4 v8 : TEXCOORD3,
  float4 v9 : TEXCOORD4,
  float4 v10 : TEXCOORD5,
  float4 v11 : TEXCOORD6,
  float4 v12 : TEXCOORD7,
  out float4 o0 : SV_TARGET0)
{
  float4 r0,r1,r2;

  // CUSTOM: Keep RGB above 1 unless Vanilla is selected. Alpha keeps every original clamp.
  const bool custom_unclamp = IsUnclamped();

  r0.xyzw = t0[0].Sample(s0[0], v5.xy).xyzw;
  // CUSTOM: Only a float scene image has texels above 1, so 8-bit textures keep the original clamp at 1.
  const float3 custom_limit = max(1.f, r0.xyz);
  r2.xyzw = saturate(v2.xyzw);
  r1.xyzw = r0.xyzw * r2.xyzw;
  // CUSTOM: Input of the clamp below.
  const float3 custom_color = clamp(r1.xyz + r1.xyz, 0.f, custom_limit);
  r1.xyzw = saturate(r1.xyzw + r1.xyzw);
  r1.xyz = custom_unclamp ? custom_color : r1.xyz;  // CUSTOM
  r0.xyzw = saturate(v3.xyzx);
  // CUSTOM: Input of the clamp below.
  const float3 custom_lit = min(r1.xyz + r0.xyz, custom_limit);
  r0.xyz = saturate(r1.xyz + r0.xyz);
  r0.xyz = custom_unclamp ? custom_lit : r0.xyz;  // CUSTOM
  r1.xyz = asuint(cb3[9].www) ? r0.xyz : r1.xyz;
  r0.w = r1.w * 255 + 9.99999975e-005;
  r0.w = (uint)r0.w;
  r0.w = cmp(asuint(cb3[8].z) >= (uint)r0.w);
  if (r0.w != 0) discard;
  o0.xyzw = saturate(r1.xyzw);
  o0.xyz = custom_unclamp ? r1.xyz : o0.xyz;  // CUSTOM
  return;
}
