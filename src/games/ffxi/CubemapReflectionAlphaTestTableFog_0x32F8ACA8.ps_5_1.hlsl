#include "./common.hlsli"

TextureCube<float4> t1[8] : register(t8, space0);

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
  r2.xyzw = saturate(v2.xyzx);
  r1.xyz = r2.xyz * r0.xyz;
  // CUSTOM: Input of the clamp below.
  const float3 custom_color = max(0.f, r1.xyz + r1.xyz);
  r1.xyz = saturate(r1.xyz + r1.xyz);
  r1.xyz = custom_unclamp ? custom_color : r1.xyz;  // CUSTOM
  r1.w = cb3[10].w * r0.w;
  r1.w = saturate(r1.w + r1.w);
  r0.w = dot(v6.xyz, v6.xyz);
  r0.w = rsqrt(r0.w);
  r0.xyzw = r0.wwww * v6.xyzw;
  r0.xyzw = t1[1].Sample(s0[1], r0.xyz).xyzw;
  r2.xyz = cb3[10].xyz * r0.xyz;
  // CUSTOM: Input of the clamp below.
  const float3 custom_reflection = float3(4,4,4) * r2.xyz;
  r2.xyz = saturate(float3(4,4,4) * r2.xyz);
  r2.xyz = custom_unclamp ? custom_reflection : r2.xyz;  // CUSTOM
  r2.w = saturate(r0.w + r1.w);
  // CUSTOM: Input of the clamp below.
  const float3 custom_color2 = max(0.f, r2.xyz * r1.www + r1.xyz);
  r1.xyz = saturate(r2.xyz * r1.www + r1.xyz);
  r1.xyz = custom_unclamp ? custom_color2 : r1.xyz;  // CUSTOM
  r1.w = saturate(r2.w);
  r0.xyzw = saturate(v3.xyzx);
  // CUSTOM: Input of the clamp below.
  const float3 custom_lit = r1.xyz + r0.xyz;
  r0.xyz = saturate(r1.xyz + r0.xyz);
  r0.xyz = custom_unclamp ? custom_lit : r0.xyz;  // CUSTOM
  r1.xyz = asuint(cb3[9].www) ? r0.xyz : r1.xyz;
  r0.w = r1.w * 255 + 9.99999975e-005;
  r0.w = (uint)r0.w;
  r0.w = cmp(asuint(cb3[8].z) >= (uint)r0.w);
  if (r0.w != 0) discard;
  r0.w = asuint(cb3[0].w) ? v0.z : v0.w;
  r0.w = cb3[9].y + -r0.w;
  r0.w = saturate(r0.w / cb3[9].z);
  r0.xyz = -cb3[0].xyz + r1.xyz;
  r1.xyz = r0.www * r0.xyz + cb3[0].xyz;
  o0.xyzw = saturate(r1.xyzw);
  o0.xyz = custom_unclamp ? max(0.f, r1.xyz) : o0.xyz;  // CUSTOM
  return;
}
