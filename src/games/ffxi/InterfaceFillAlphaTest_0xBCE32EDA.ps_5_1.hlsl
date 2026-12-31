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
  float4 r0,r1;

  r0.xyzw = saturate(v2.xyzw);
  r1.xyzw = saturate(v3.xyzx);
  r1.xyz = saturate(r0.xyz + r1.xyz);
  r0.xyz = asuint(cb3[9].www) ? r1.xyz : r0.xyz;
  r1.w = r0.w * 255 + 9.99999975e-005;
  r1.w = (uint)r1.w;
  r1.w = cmp(asuint(cb3[8].z) >= (uint)r1.w);
  if (r1.w != 0) discard;
  o0.xyzw = saturate(r0.xyzw);

  // CUSTOM: Scale after the original clamps. Alpha is the blend factor and coverage, so it stays.
  if (IsUiScaled()) o0.xyz /= UI_HEADROOM;
  return;
}
