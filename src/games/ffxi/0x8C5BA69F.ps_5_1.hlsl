#include "./shared.h"

cbuffer cb3 : register(b3, space1) {
  float4 cb3[68];
}

SamplerState s0[8] : register(s0, space0);
Texture2D<float4> t0[8] : register(t0, space0);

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

  const bool is_display_blit = (shader_injection.custom_is_scene_blit > 0.5f)
                               && (shader_injection.custom_is_scene_blit < 1.5f);
  const bool is_ui_background_blit = (shader_injection.custom_is_scene_blit >= 1.5f);
  const bool unclamp = (RENODX_PEAK_WHITE_NITS > 0.f)
                       && (RENODX_TONE_MAP_TYPE > 0.f)
                       && !is_ui_background_blit;
  if (unclamp) {
    r1.rgb = max(0.f, r1.rgb + r1.rgb);
    r1.a = saturate(r1.a + r1.a);
    r1.rgb = (asuint(cb3[9].w) != 0u) ? (saturate(v3.rgb) + r1.rgb) : r1.rgb;
  } else {
    r1 = saturate(r1 + r1);
    r1.rgb = (asuint(cb3[9].w) != 0u) ? saturate(saturate(v3.rgb) + r1.rgb) : r1.rgb;
  }

  if (is_display_blit) {
    if (RENODX_PEAK_WHITE_NITS <= 0.f) {
      return float4(saturate(r1.rgb), saturate(r1.a));
    }
    // Vanilla/0 mode emulates the original UNORM [0, 1] clamp while keeping user grading active.
    // Decode with sRGB here because RenderIntermediatePass applies RENODX_GAMMA_CORRECTION once.
    float3 input_gamma = (RENODX_TONE_MAP_TYPE == 0.f) ? saturate(r1.rgb) : max(0.f, r1.rgb);
    float3 linear_color = renodx::color::srgb::DecodeSafe(input_gamma);
    float3 tonemapped = renodx::draw::ToneMapPass(linear_color);
    return float4(renodx::draw::RenderIntermediatePass(tonemapped), saturate(r1.a));
  }

  return unclamp ? float4(max(0.f, r1.rgb), saturate(r1.a)) : saturate(r1);
}
