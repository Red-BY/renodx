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
  float4 r1 = r0 * r2;

  // Set per draw by the 0x8C5BA69F callback in addon.cpp: 0 = scene draw, 1 = display blit, 2 = SDR draw.
  const bool is_display_blit = (shader_injection.custom_is_scene_blit > 0.5f)
                               && (shader_injection.custom_is_scene_blit < 1.5f);
  const bool is_sdr_draw = (shader_injection.custom_is_scene_blit >= 1.5f);
  const bool unclamp = IsUnclamped() && !is_sdr_draw;

  r1.rgb = ClampColor(r1.rgb + r1.rgb, unclamp);
  r1.a = saturate(r1.a + r1.a);
  r1.rgb = ApplySpecular(r1.rgb, v3.rgb, unclamp);

  if (is_display_blit) {
    // Vanilla/0 mode emulates the original UNORM [0, 1] clamp while keeping user grading active.
    // Decode with sRGB here because RenderIntermediatePass applies RENODX_GAMMA_CORRECTION once.
    float3 input_gamma = (RENODX_TONE_MAP_TYPE == 0.f) ? saturate(r1.rgb) : max(0.f, r1.rgb);
    float3 linear_color = renodx::color::srgb::DecodeSafe(input_gamma);
    float3 tonemapped = renodx::draw::ToneMapPass(linear_color);
    return float4(renodx::draw::RenderIntermediatePass(tonemapped), saturate(r1.a));
  }

  return FinalizeOutput(r1, unclamp);
}
