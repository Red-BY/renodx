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

  // CUSTOM: Scene text keeps the original clamps.
  const bool custom_is_scene_text = IsSceneText();
  const bool custom_unclamp = IsUnclamped() && !custom_is_scene_text;

  r0.xyzw = t0[0].Sample(s0[0], v5.xy).xyzw;
  r2.xyzw = saturate(v2.xyzw);
  r1.xyzw = r0.xyzw * r2.xyzw;
  // CUSTOM: Input of the clamp below.
  const float3 custom_color = max(0.f, r1.xyz + r1.xyz);
  r1.xyzw = saturate(r1.xyzw + r1.xyzw);
  r1.xyz = custom_unclamp ? custom_color : r1.xyz;  // CUSTOM
  r1.xyz = cb3[10].xyz * r1.xyz;
  // CUSTOM: Input of the clamp below.
  const float3 custom_color2 = max(0.f, r1.xyz + r1.xyz);
  r1.xyz = saturate(r1.xyz + r1.xyz);
  r1.xyz = custom_unclamp ? custom_color2 : r1.xyz;  // CUSTOM
  r1.w = cb3[10].w * r1.w;
  r1.w = saturate(4 * r1.w);
  r0.xyzw = saturate(v3.xyzx);
  // CUSTOM: Input of the clamp below.
  const float3 custom_lit = r1.xyz + r0.xyz;
  r0.xyz = saturate(r1.xyz + r0.xyz);
  r0.xyz = custom_unclamp ? custom_lit : r0.xyz;  // CUSTOM
  r1.xyz = asuint(cb3[9].www) ? r0.xyz : r1.xyz;
  r0.w = asuint(cb3[0].w) ? v0.z : v0.w;
  r0.w = cb3[9].y + -r0.w;
  r0.w = saturate(r0.w / cb3[9].z);
  r0.xyz = -cb3[0].xyz + r1.xyz;
  r1.xyz = r0.www * r0.xyz + cb3[0].xyz;
  o0.xyzw = saturate(r1.xyzw);
  o0.xyz = custom_unclamp ? max(0.f, r1.xyz) : o0.xyz;  // CUSTOM

  // CUSTOM: Put scene text at UI Brightness.
  o0.xyz = ScaleSceneText(o0.xyz, custom_is_scene_text);
  // CUSTOM: MAX ignores the SRC_ALPHA blend factor.
  if (shader_injection.custom_scene_text_mode > 1.5f) o0.xyz *= o0.w;
  return;
}
