#include "./common.hlsli"
#include "./prism.hlsl"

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

  // Set per draw by the 0x8C5BA69F callback in addon.cpp: 0 = scene draw, 1 = display blit, 2 = SDR draw,
  // 3 = scene copy behind the interface.
  const bool is_display_blit = (shader_injection.custom_is_scene_blit > 0.5f)
                               && (shader_injection.custom_is_scene_blit < 1.5f);
  const bool is_sdr_draw = (shader_injection.custom_is_scene_blit >= 1.5f)
                           && (shader_injection.custom_is_scene_blit < 2.5f);
  const bool is_ui_background = (shader_injection.custom_is_scene_blit >= 2.5f);
  const bool unclamp = IsUnclamped() && !is_sdr_draw;

  r1.rgb = ClampColor(r1.rgb + r1.rgb, unclamp);
  r1.a = saturate(r1.a + r1.a);
  r1.rgb = ApplySpecular(r1.rgb, v3.rgb, unclamp);

  if (is_display_blit || is_ui_background) {
    // Vanilla/0 mode emulates the original UNORM [0, 1] clamp while keeping user grading active.
    // Decode with sRGB here because RenderIntermediatePass applies RENODX_GAMMA_CORRECTION once.
    float3 input_gamma = (RENODX_TONE_MAP_TYPE == 0.f) ? saturate(r1.rgb) : max(0.f, r1.rgb);
    float3 linear_color = renodx::color::srgb::DecodeSafe(input_gamma);
    float3 tonemapped;
    [branch]
    if (RENODX_TONE_MAP_TYPE == 4.f) {
      // RenderIntermediatePass applies gamma correction after this, so correct the peak the other way first.
      float peak = RENODX_PEAK_WHITE_NITS / RENODX_DIFFUSE_WHITE_NITS;
      if (RENODX_GAMMA_CORRECTION != 0.f) {
        peak = renodx::color::correct::Gamma(peak, true, (RENODX_GAMMA_CORRECTION == 1.f) ? 2.2f : 2.4f);
      }

      // Attenuation must be an argument, because CreateResolved builds the matrices from it.
      // The arguments before the grading values repeat the defaults in prism.hlsl.
      renodx::tonemap::prism::Config prism_config = renodx::tonemap::prism::config::CreateResolved(
          peak,
          0.18f,
          0.18f,
          PRISM_DEFAULT_INSET_LOW,
          PRISM_DEFAULT_INSET_MID,
          PRISM_DEFAULT_INSET_HIGH,
          1.5f,
          renodx::tonemap::prism::CONTRAST_FUNCTION_POW,
          RENODX_TONE_MAP_HIGHLIGHTS,
          RENODX_TONE_MAP_SHADOWS,
          RENODX_TONE_MAP_CONTRAST,
          RENODX_TONE_MAP_SATURATION,
          RENODX_TONE_MAP_HIGHLIGHT_SATURATION,
          RENODX_PRISM_ATTENUATION,
          RENODX_PRISM_DEEP_SHADOW,
          RENODX_PRISM_HIGHLIGHT_DEFINITION,
          RENODX_PRISM_SHADOW_SOFTNESS);

      // Both settings are 0 = BT709, 1 = Display P3, 2 = BT2020, in the same order as the Prism constants.
      prism_config.input_gamut_mode = renodx::tonemap::prism::INPUT_GAMUT_BT709 + (int)RENODX_PRISM_INPUT_GAMUT;
      prism_config.output_gamut_mode = renodx::tonemap::prism::GAMUT_TARGET_BT709;
      if (RENODX_SWAP_CHAIN_OUTPUT_PRESET != renodx::draw::SWAP_CHAIN_OUTPUT_PRESET_SDR) {
        prism_config.output_gamut_mode += (int)RENODX_PRISM_OUTPUT_GAMUT;
      }

      tonemapped = renodx::tonemap::prism::BT709(linear_color * RENODX_TONE_MAP_EXPOSURE, prism_config);
    } else {
      tonemapped = renodx::draw::ToneMapPass(linear_color);
    }
    float3 encoded = renodx::draw::RenderIntermediatePass(tonemapped);
    if (is_ui_background) {
      // Vanilla stops at Game Brightness, the other tone mappers at the peak.
      const float scene_peak_nits = IsUnclamped() ? RENODX_PEAK_WHITE_NITS : RENODX_DIFFUSE_WHITE_NITS;
      if (scene_peak_nits > RENODX_GRAPHICS_WHITE_NITS) {
        // The UI buffer is UNORM, and clipping each channel turns bright colors gray. Scale RGB below 1 instead.
        const float KNEE = 0.85f;
        encoded = max(0.f, encoded);
        const float m = max(encoded.r, max(encoded.g, encoded.b));
        if (m > KNEE) {
          encoded *= (KNEE + (1.f - KNEE) * (1.f - exp((KNEE - m) / (1.f - KNEE)))) / m;
        }
      } else {
        encoded = saturate(encoded);
      }
    }
    return float4(encoded, saturate(r1.a));
  }

  return FinalizeOutput(r1, unclamp);
}
