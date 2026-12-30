#ifndef SRC_FFXI_SHARED_H_
#define SRC_FFXI_SHARED_H_

// Must be 32-bit aligned
struct ShaderInjectData {
  float peak_white_nits;
  float diffuse_white_nits;
  float graphics_white_nits;
  float tone_map_type;
  float tone_map_exposure;
  float tone_map_highlights;
  float tone_map_shadows;
  float tone_map_contrast;
  float tone_map_saturation;
  float tone_map_highlight_saturation;
  float tone_map_blowout;
  float tone_map_flare;
  float tone_map_hue_correction;
  float tone_map_hue_shift;
  float tone_map_working_color_space;
  float tone_map_clamp_color_space;
  float tone_map_clamp_peak;
  float tone_map_hue_processor;
  float tone_map_per_channel;
  float gamma_correction;
  float swap_chain_output_preset;
  float custom_is_scene_blit;
  float tone_map_method;
  float custom_scene_text_mode;
  float prism_highlight_definition;
  float prism_shadow_softness;
  float prism_deep_shadow;
  float prism_attenuation;
  float prism_input_gamut;
  float prism_output_gamut;
  float prism_primaries;
  float prism_shoulder;
  float prism_compression_strength;
  float prism_white_clip;
};

// The addon's UI buffer can hold RGB divided by this, so scene highlights behind the interface fit below 1.
// 8 covers the encoded value of a 4000-nit peak at 48-nit UI Brightness.
#define UI_HEADROOM 8.f

#ifndef __cplusplus
#if ((__SHADER_TARGET_MAJOR == 5 && __SHADER_TARGET_MINOR >= 1) || __SHADER_TARGET_MAJOR >= 6)
cbuffer shader_injection : register(b13, space50) {
#elif (__SHADER_TARGET_MAJOR < 5) || ((__SHADER_TARGET_MAJOR == 5) && (__SHADER_TARGET_MINOR < 1))
cbuffer shader_injection : register(b13) {
#endif
  ShaderInjectData shader_injection : packoffset(c0);
}

#define RENODX_TONE_MAP_TYPE                 shader_injection.tone_map_type
#define RENODX_PEAK_WHITE_NITS               shader_injection.peak_white_nits
#define RENODX_DIFFUSE_WHITE_NITS            shader_injection.diffuse_white_nits
#define RENODX_GRAPHICS_WHITE_NITS           shader_injection.graphics_white_nits
#define RENODX_GAMMA_CORRECTION              shader_injection.gamma_correction
#define RENODX_TONE_MAP_PER_CHANNEL          shader_injection.tone_map_per_channel
#define RENODX_TONE_MAP_WORKING_COLOR_SPACE  shader_injection.tone_map_working_color_space
#define RENODX_TONE_MAP_HUE_PROCESSOR        shader_injection.tone_map_hue_processor
#define RENODX_TONE_MAP_HUE_CORRECTION       shader_injection.tone_map_hue_correction
#define RENODX_TONE_MAP_HUE_SHIFT            shader_injection.tone_map_hue_shift
#define RENODX_TONE_MAP_CLAMP_COLOR_SPACE    shader_injection.tone_map_clamp_color_space
#define RENODX_TONE_MAP_CLAMP_PEAK           shader_injection.tone_map_clamp_peak
#define RENODX_TONE_MAP_EXPOSURE             shader_injection.tone_map_exposure
#define RENODX_TONE_MAP_HIGHLIGHTS           shader_injection.tone_map_highlights
#define RENODX_TONE_MAP_SHADOWS              shader_injection.tone_map_shadows
#define RENODX_TONE_MAP_CONTRAST             shader_injection.tone_map_contrast
#define RENODX_TONE_MAP_SATURATION           shader_injection.tone_map_saturation
#define RENODX_TONE_MAP_HIGHLIGHT_SATURATION shader_injection.tone_map_highlight_saturation
#define RENODX_TONE_MAP_BLOWOUT              shader_injection.tone_map_blowout
#define RENODX_TONE_MAP_FLARE                shader_injection.tone_map_flare
#define RENODX_SWAP_CHAIN_OUTPUT_PRESET      shader_injection.swap_chain_output_preset
#define RENODX_RENO_DRT_TONE_MAP_METHOD      shader_injection.tone_map_method
#define RENODX_PRISM_HIGHLIGHT_DEFINITION    shader_injection.prism_highlight_definition
#define RENODX_PRISM_SHADOW_SOFTNESS         shader_injection.prism_shadow_softness
#define RENODX_PRISM_DEEP_SHADOW             shader_injection.prism_deep_shadow
#define RENODX_PRISM_ATTENUATION             shader_injection.prism_attenuation
#define RENODX_PRISM_INPUT_GAMUT             shader_injection.prism_input_gamut
#define RENODX_PRISM_OUTPUT_GAMUT            shader_injection.prism_output_gamut
#define RENODX_PRISM_PRIMARIES               shader_injection.prism_primaries
#define RENODX_PRISM_SHOULDER                shader_injection.prism_shoulder
#define RENODX_PRISM_COMPRESSION_STRENGTH    shader_injection.prism_compression_strength
#define RENODX_PRISM_WHITE_CLIP              shader_injection.prism_white_clip

#include "../../shaders/renodx.hlsl"

#endif

#endif  // SRC_FFXI_SHARED_H_
