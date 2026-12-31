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
  float4 r0,r1,r2,r3,r4,r5,r6,r7;

  // CUSTOM: Keep RGB above 1 unless Vanilla is selected. Alpha keeps every original clamp.
  const bool custom_unclamp = IsUnclamped();

  r0.xyzw = t0[0].Sample(s0[0], v5.xy).xyzw;
  r1.xyzw = t0[1].Sample(s0[1], v6.xy).xyzw;
  r2.xyzw = saturate(v7.xyzw);
  r3.xyzw = saturate(v8.xyzw);
  r5.xyzw = r1.xyzw * float4(2,2,2,2) + float4(-1,-1,-1,-1);
  r7.xyzw = saturate(v3.xyzw);
  r6.xyzw = r7.xyzw * float4(2,2,2,2) + float4(-1,-1,-1,-1);
  r4.xyzw = saturate(dot(r5.xyz, r6.xyz));
  r4.xyzw = r4.xyzw * r2.xyzw + r3.xyzw;
  r5.xyzw = r0.xyzw * r4.xyzw;
  r5.xyzw = r5.xyzw + r5.xyzw;
  r6.xyzw = saturate(v2.xyzw);
  r5.w = r0.w * r6.w;
  r5.w = 4 * r5.w;
  r0.w = r5.w * 255 + 9.99999975e-005;
  r0.w = (uint)r0.w;
  r0.w = cmp(asuint(cb3[8].z) >= (uint)r0.w);
  if (r0.w != 0) discard;
  r0.w = saturate(v4.x);
  r0.xyz = -cb3[0].xyz + r5.xyz;
  r5.xyz = r0.www * r0.xyz + cb3[0].xyz;
  o0.xyzw = saturate(r5.xyzw);
  o0.xyz = custom_unclamp ? max(0.f, r5.xyz) : o0.xyz;  // CUSTOM
  return;
}
