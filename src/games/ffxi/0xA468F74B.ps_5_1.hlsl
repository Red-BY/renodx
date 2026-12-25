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

  // Set per draw by the 0xA468F74B callback in addon.cpp: 0 = world effect, 1 = scene text, 2 = scene text with MAX blend.
  const bool is_scene_text = (shader_injection.custom_scene_text_mode > 0.5f);
  const bool is_max_blend = (shader_injection.custom_scene_text_mode > 1.5f);
  const bool unclamp = IsUnclamped() && !is_scene_text;
  float4 r1 = r2 * r0;
  r1.rgb = ClampColor(r1.rgb + r1.rgb, unclamp);
  r1.a = saturate(r1.a + r1.a);

  r1.rgb *= cb3[10].rgb;
  r1.rgb = ClampColor(r1.rgb + r1.rgb, unclamp);
  r1.a = saturate((r1.a * cb3[10].w) * 4.f);

  r1.rgb = ApplySpecular(r1.rgb, v3.rgb, unclamp);
  r1.rgb = ApplyTableFog(r1.rgb, v0);

  r1 = FinalizeOutput(r1, unclamp);
  if (is_scene_text && IsUnclamped()) {
    // Cancels the Game Brightness scale of the display blit, so text lands at UI Brightness.
    // Vanilla is not scaled because its display blit clamps to [0, 1].
    r1.rgb = renodx::color::srgb::EncodeSafe(renodx::draw::InvertIntermediatePass(r1.rgb));
  }
  if (is_max_blend) {
    // MAX ignores the SRC_ALPHA blend factor.
    r1.rgb *= r1.a;
  }
  return r1;
}
