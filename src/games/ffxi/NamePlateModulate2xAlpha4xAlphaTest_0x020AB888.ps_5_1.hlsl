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

  // CUSTOM: Scene text and the blur around a character keep the original clamps.
  const bool custom_is_scene_text = IsSceneText();
  const bool custom_is_character_blur = shader_injection.custom_scene_text_mode < -0.5f;
  const bool custom_unclamp = IsUnclamped() && !custom_is_scene_text && !custom_is_character_blur;

  r0.xyzw = t0[0].Sample(s0[0], v5.xy).xyzw;
  // CUSTOM: The game's own image cannot hold RGB above 1. The float image can, which would make the tint too bright.
  if (custom_is_character_blur) r0.xyz = saturate(r0.xyz);
  r2.xyzw = saturate(v2.xyzw);
  r1.xyz = r0.xyz * r2.xyz;
  // CUSTOM: Input of the clamp below.
  const float3 custom_color = max(0.f, r1.xyz + r1.xyz);
  r1.xyz = saturate(r1.xyz + r1.xyz);
  r1.xyz = custom_unclamp ? custom_color : r1.xyz;  // CUSTOM
  r1.w = r0.w * r2.w;
  r1.w = saturate(4 * r1.w);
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
  o0.xyzw = saturate(r1.xyzw);
  o0.xyz = custom_unclamp ? max(0.f, r1.xyz) : o0.xyz;  // CUSTOM

  // CUSTOM: Put scene text at UI Brightness.
  o0.xyz = ScaleSceneText(o0.xyz, custom_is_scene_text);
  return;
}
