/*
 * Copyright (C) 2026 Carlos Lopez
 * SPDX-License-Identifier: MIT
 */

#define ImTextureID ImU64

#define DEBUG_LEVEL_0

#include <atomic>
#include <cstdint>
#include <optional>

#include <deps/imgui/imgui.h>
#include <include/reshade.hpp>

#include <embed/shaders.h>

#include "../../mods/shader.hpp"
#include "../../mods/swapchain.hpp"
#include "../../utils/hash.hpp"
#include "../../utils/resource.hpp"
#include "../../utils/settings.hpp"
#include "../../utils/swapchain.hpp"
#include "./shared.h"

namespace {

constexpr float SWAP_CHAIN_OUTPUT_PRESET_SDR = 0.f;
constexpr float SWAP_CHAIN_OUTPUT_PRESET_HDR10 = 1.f;
constexpr float SWAP_CHAIN_OUTPUT_PRESET_SCRGB = 2.f;
constexpr float RENO_DRT_METHOD_REINHARD = 1.f;
constexpr float RENO_DRT_METHOD_NEUTWO = 3.f;
constexpr float SCENE_BLIT_MODE_NONE = 0.f;
constexpr float SCENE_BLIT_MODE_DISPLAY = 1.f;
constexpr float SCENE_BLIT_MODE_UI_BACKGROUND = 2.f;
constexpr uint32_t ADDITIVE_UI_TEXT_PS_HASH = 0x575CF9B6u;

ShaderInjectData shader_injection;

float current_settings_mode = 0.f;
std::optional<reshade::api::color_space> current_color_space = std::nullopt;
std::atomic<uint64_t> swapchain_size = 0u;

renodx::mods::shader::CustomShaders custom_shaders = {
    CustomShaderEntryCallback(0x8C5BA69F, [](reshade::api::command_list* cmd_list) {
      float blit_mode = SCENE_BLIT_MODE_NONE;
      const uint64_t packed_size = swapchain_size.load(std::memory_order_relaxed);
      const uint32_t swapchain_width = static_cast<uint32_t>(packed_size >> 32u);
      const uint32_t swapchain_height = static_cast<uint32_t>(packed_size & 0xFFFFFFFFu);
      if (swapchain_width > 0u && swapchain_height > 0u) {
        const auto& rtvs = renodx::utils::swapchain::GetRenderTargets(cmd_list);
        if (!rtvs.empty() && rtvs[0].handle != 0u) {
          auto* view_info = renodx::utils::resource::GetResourceViewInfo(rtvs[0]);
          if (view_info != nullptr && view_info->resource_info != nullptr) {
            const auto& tex = view_info->resource_info->desc.texture;
            if (tex.width == swapchain_width && tex.height == swapchain_height) {
              blit_mode = SCENE_BLIT_MODE_DISPLAY;
            } else if (tex.width != tex.height && tex.width < swapchain_width) {
              blit_mode = SCENE_BLIT_MODE_UI_BACKGROUND;
            }
          }
        }
      }
      shader_injection.custom_is_scene_blit = blit_mode;
      return true;
    }),
    CustomShaderEntry(0x4B592F3A),
    CustomShaderEntry(0x4D0594FE),
    CustomShaderEntry(0x18587776),
    CustomShaderEntry(0x5B565211),
    CustomShaderEntry(0x020AB888),
    CustomShaderEntry(0x32F8ACA8),
    CustomShaderEntry(0x01129797),
    CustomShaderEntry(0x1C3239E8),
    CustomShaderEntry(0x34E58142),
    CustomShaderEntry(0x37CCC159),
    CustomShaderEntry(0x73034FE9),
    CustomShaderEntry(0x89787B71),
    CustomShaderEntry(0x17E85B0E),
    CustomShaderEntry(0xAEB7F7F9),
    CustomShaderEntry(0xC2FAB68B),
    CustomShaderEntry(0xA468F74B),
    CustomShaderEntry(0xB69C7584),
};

auto* output_mode_setting = new renodx::utils::settings::Setting{
    .key = "OutputMode",
    .value_type = renodx::utils::settings::SettingValueType::INTEGER,
    .default_value = 1.f,
    .can_reset = false,
    .label = "Output Mode",
    .section = "Display Output",
    .tooltip = "Selects SDR or HDR10 display output.",
    .labels = {"SDR", "HDR10"},
};

auto* tone_map_peak_nits_setting = new renodx::utils::settings::Setting{
    .key = "ToneMapPeakNits",
    .binding = &shader_injection.peak_white_nits,
    .default_value = 1000.f,
    .can_reset = false,
    .label = "Peak Brightness",
    .section = "Tone Mapping",
    .tooltip = "Sets the value of peak white in nits",
    .min = 48.f,
    .max = 4000.f,
    .is_enabled = []() { return output_mode_setting->GetValue() != 0.f; },
};

auto* tone_map_game_nits_setting = new renodx::utils::settings::Setting{
    .key = "ToneMapGameNits",
    .binding = &shader_injection.diffuse_white_nits,
    .default_value = 203.f,
    .label = "Game Brightness",
    .section = "Tone Mapping",
    .tooltip = "Sets the value of 100% white in nits",
    .min = 48.f,
    .max = 500.f,
    .is_enabled = []() { return output_mode_setting->GetValue() != 0.f; },
};

auto* tone_map_ui_nits_setting = new renodx::utils::settings::Setting{
    .key = "ToneMapUINits",
    .binding = &shader_injection.graphics_white_nits,
    .default_value = 203.f,
    .label = "UI Brightness",
    .section = "Tone Mapping",
    .tooltip = "Sets the brightness of UI, HUD, and Ashita overlays in nits",
    .min = 48.f,
    .max = 500.f,
    .is_enabled = []() { return output_mode_setting->GetValue() != 0.f; },
};

renodx::utils::settings::Settings settings = {
    new renodx::utils::settings::Setting{
        .key = "SettingsMode",
        .binding = &current_settings_mode,
        .value_type = renodx::utils::settings::SettingValueType::INTEGER,
        .default_value = 0.f,
        .can_reset = false,
        .label = "Settings Mode",
        .labels = {"Simple", "Intermediate", "Advanced"},
        .is_global = true,
    },
    output_mode_setting,
    new renodx::utils::settings::Setting{
        .key = "ToneMapType",
        .binding = &shader_injection.tone_map_type,
        .value_type = renodx::utils::settings::SettingValueType::INTEGER,
        .default_value = 3.f,
        .can_reset = true,
        .label = "Tone Mapper",
        .section = "Tone Mapping",
        .tooltip = "Sets the tone mapper type",
        .labels = {"Vanilla", "None", "ACES", "RenoDRT"},
        .is_visible = []() { return current_settings_mode >= 1.f; },
    },
    new renodx::utils::settings::Setting{
        .key = "ToneMapMethod",
        .binding = &shader_injection.tone_map_method,
        .value_type = renodx::utils::settings::SettingValueType::INTEGER,
        .default_value = 0.f,
        .can_reset = true,
        .label = "RenoDRT Method",
        .section = "Tone Mapping",
        .tooltip = "Neutwo stays 1:1 through mid-highlights; Reinhard rolls off earlier.",
        .labels = {"Neutwo", "Reinhard"},
        .is_enabled = []() { return shader_injection.tone_map_type == 3.f; },
        .parse = [](float value) { return (value == 0.f ? RENO_DRT_METHOD_NEUTWO : RENO_DRT_METHOD_REINHARD); },
    },
    tone_map_peak_nits_setting,
    tone_map_game_nits_setting,
    tone_map_ui_nits_setting,
    new renodx::utils::settings::Setting{
        .key = "GammaCorrection",
        .binding = &shader_injection.gamma_correction,
        .value_type = renodx::utils::settings::SettingValueType::INTEGER,
        .default_value = 1.f,
        .label = "Gamma Correction",
        .section = "Tone Mapping",
        .tooltip = "Emulates a display EOTF.",
        .labels = {"Off", "2.2", "BT.1886"},
        .is_visible = []() { return current_settings_mode >= 1.f; },
    },
    new renodx::utils::settings::Setting{
        .key = "ToneMapScaling",
        .binding = &shader_injection.tone_map_per_channel,
        .value_type = renodx::utils::settings::SettingValueType::INTEGER,
        .default_value = 0.f,
        .label = "Scaling",
        .section = "Tone Mapping",
        .tooltip = "Luminance scales colors consistently while per-channel saturates and blows out sooner",
        .labels = {"Luminance", "Per Channel"},
        .is_enabled = []() { return shader_injection.tone_map_type >= 1.f; },
        .is_visible = []() { return current_settings_mode >= 2.f; },
    },
    new renodx::utils::settings::Setting{
        .key = "ToneMapWorkingColorSpace",
        .binding = &shader_injection.tone_map_working_color_space,
        .value_type = renodx::utils::settings::SettingValueType::INTEGER,
        .default_value = 0.f,
        .label = "Working Color Space",
        .section = "Tone Mapping",
        .labels = {"BT709", "BT2020", "AP1"},
        .is_enabled = []() { return shader_injection.tone_map_type >= 1.f; },
        .is_visible = []() { return current_settings_mode >= 2.f; },
    },
    new renodx::utils::settings::Setting{
        .key = "ToneMapHueProcessor",
        .binding = &shader_injection.tone_map_hue_processor,
        .value_type = renodx::utils::settings::SettingValueType::INTEGER,
        .default_value = 0.f,
        .label = "Hue Processor",
        .section = "Tone Mapping",
        .tooltip = "Selects hue processor",
        .labels = {"OKLab", "ICtCp", "darkTable UCS"},
        .is_enabled = []() { return shader_injection.tone_map_type >= 1.f; },
        .is_visible = []() { return current_settings_mode >= 2.f; },
    },
    new renodx::utils::settings::Setting{
        .key = "ToneMapHueCorrection",
        .binding = &shader_injection.tone_map_hue_correction,
        .default_value = 100.f,
        .label = "Hue Correction",
        .section = "Tone Mapping",
        .tooltip = "Hue retention strength.",
        .min = 0.f,
        .max = 100.f,
        .is_enabled = []() { return shader_injection.tone_map_type >= 1.f; },
        .parse = [](float value) { return value * 0.01f; },
        .is_visible = []() { return current_settings_mode >= 2.f; },
    },
    new renodx::utils::settings::Setting{
        .key = "ToneMapHueShift",
        .binding = &shader_injection.tone_map_hue_shift,
        .default_value = 50.f,
        .label = "Hue Shift",
        .section = "Tone Mapping",
        .tooltip = "Hue-shift emulation strength.",
        .min = 0.f,
        .max = 100.f,
        .is_enabled = []() { return shader_injection.tone_map_type >= 1.f; },
        .parse = [](float value) { return value * 0.01f; },
        .is_visible = []() { return current_settings_mode >= 1.f; },
    },
    new renodx::utils::settings::Setting{
        .key = "ToneMapClampColorSpace",
        .binding = &shader_injection.tone_map_clamp_color_space,
        .value_type = renodx::utils::settings::SettingValueType::INTEGER,
        .default_value = 0.f,
        .label = "Clamp Color Space",
        .section = "Tone Mapping",
        .labels = {"None", "BT709", "BT2020", "AP1"},
        .is_enabled = []() { return shader_injection.tone_map_type >= 1.f; },
        .parse = [](float value) { return value - 1.f; },
        .is_visible = []() { return current_settings_mode >= 2.f; },
    },
    new renodx::utils::settings::Setting{
        .key = "ToneMapClampPeak",
        .binding = &shader_injection.tone_map_clamp_peak,
        .value_type = renodx::utils::settings::SettingValueType::INTEGER,
        .default_value = 0.f,
        .label = "Clamp Peak",
        .section = "Tone Mapping",
        .labels = {"None", "BT709", "BT2020", "AP1"},
        .is_enabled = []() { return shader_injection.tone_map_type >= 1.f; },
        .parse = [](float value) { return value - 1.f; },
        .is_visible = []() { return current_settings_mode >= 2.f; },
    },
    new renodx::utils::settings::Setting{
        .key = "ColorGradeExposure",
        .binding = &shader_injection.tone_map_exposure,
        .default_value = 1.f,
        .label = "Exposure",
        .section = "Color Grading",
        .max = 2.f,
        .format = "%.2f",
        .is_visible = []() { return current_settings_mode >= 1.f; },
    },
    new renodx::utils::settings::Setting{
        .key = "ColorGradeHighlights",
        .binding = &shader_injection.tone_map_highlights,
        .default_value = 50.f,
        .label = "Highlights",
        .section = "Color Grading",
        .max = 100.f,
        .parse = [](float value) { return value * 0.02f; },
        .is_visible = []() { return current_settings_mode >= 1.f; },
    },
    new renodx::utils::settings::Setting{
        .key = "ColorGradeShadows",
        .binding = &shader_injection.tone_map_shadows,
        .default_value = 50.f,
        .label = "Shadows",
        .section = "Color Grading",
        .max = 100.f,
        .parse = [](float value) { return value * 0.02f; },
        .is_visible = []() { return current_settings_mode >= 1.f; },
    },
    new renodx::utils::settings::Setting{
        .key = "ColorGradeContrast",
        .binding = &shader_injection.tone_map_contrast,
        .default_value = 50.f,
        .label = "Contrast",
        .section = "Color Grading",
        .max = 100.f,
        .parse = [](float value) { return value * 0.02f; },
    },
    new renodx::utils::settings::Setting{
        .key = "ColorGradeSaturation",
        .binding = &shader_injection.tone_map_saturation,
        .default_value = 50.f,
        .label = "Saturation",
        .section = "Color Grading",
        .max = 100.f,
        .parse = [](float value) { return value * 0.02f; },
    },
    new renodx::utils::settings::Setting{
        .key = "ColorGradeHighlightSaturation",
        .binding = &shader_injection.tone_map_highlight_saturation,
        .default_value = 50.f,
        .label = "Highlight Saturation",
        .section = "Color Grading",
        .tooltip = "Adds or removes highlight color.",
        .max = 100.f,
        .is_enabled = []() { return shader_injection.tone_map_type >= 1.f; },
        .parse = [](float value) { return value * 0.02f; },
        .is_visible = []() { return current_settings_mode >= 1.f; },
    },
    new renodx::utils::settings::Setting{
        .key = "ColorGradeBlowout",
        .binding = &shader_injection.tone_map_blowout,
        .default_value = 0.f,
        .label = "Blowout",
        .section = "Color Grading",
        .tooltip = "Controls highlight desaturation due to overexposure.",
        .max = 100.f,
        .parse = [](float value) { return value * 0.01f; },
    },
    new renodx::utils::settings::Setting{
        .key = "ColorGradeFlare",
        .binding = &shader_injection.tone_map_flare,
        .default_value = 0.f,
        .label = "Flare",
        .section = "Color Grading",
        .tooltip = "Flare/Glare Compensation",
        .max = 100.f,
        .is_enabled = []() { return shader_injection.tone_map_type == 3.f; },
        .parse = [](float value) { return value * 0.02f; },
    },
};

void OnPresetOff() {
  renodx::utils::settings::UpdateSetting("ToneMapType", 0.f);
  renodx::utils::settings::UpdateSetting("ToneMapPeakNits", 203.f);
  renodx::utils::settings::UpdateSetting("ToneMapGameNits", 203.f);
  renodx::utils::settings::UpdateSetting("ToneMapUINits", 203.f);
  renodx::utils::settings::UpdateSetting("GammaCorrection", 0.f);
  renodx::utils::settings::UpdateSetting("ColorGradeExposure", 1.f);
  renodx::utils::settings::UpdateSetting("ColorGradeHighlights", 50.f);
  renodx::utils::settings::UpdateSetting("ColorGradeShadows", 50.f);
  renodx::utils::settings::UpdateSetting("ColorGradeContrast", 50.f);
  renodx::utils::settings::UpdateSetting("ColorGradeSaturation", 50.f);
  renodx::utils::settings::UpdateSetting("ColorGradeHighlightSaturation", 50.f);
  renodx::utils::settings::UpdateSetting("ColorGradeBlowout", 0.f);
  renodx::utils::settings::UpdateSetting("ColorGradeFlare", 0.f);
}

void OnPresent(reshade::api::command_queue* queue,
               reshade::api::swapchain* swapchain,
               const reshade::api::rect* source_rect,
               const reshade::api::rect* dest_rect,
               uint32_t dirty_rect_count,
               const reshade::api::rect* dirty_rects) {
  if (swapchain == nullptr || !renodx::mods::swapchain::IsUpgraded(swapchain)) return;

  const auto back_buffer_desc = swapchain->get_device()->get_resource_desc(swapchain->get_current_back_buffer());
  swapchain_size.store(
      (static_cast<uint64_t>(back_buffer_desc.texture.width) << 32u) | back_buffer_desc.texture.height,
      std::memory_order_relaxed);

  const bool is_hdr10 = renodx::mods::swapchain::target_format == reshade::api::format::r10g10b10a2_unorm;
  const bool is_hdr_output = output_mode_setting->GetValue() != 0.f;

  reshade::api::color_space desired_color_space = reshade::api::color_space::extended_srgb_linear;
  if (is_hdr_output) {
    shader_injection.peak_white_nits = tone_map_peak_nits_setting->GetValue();
    shader_injection.diffuse_white_nits = tone_map_game_nits_setting->GetValue();
    shader_injection.graphics_white_nits = tone_map_ui_nits_setting->GetValue();
    shader_injection.swap_chain_output_preset = (is_hdr10 ? SWAP_CHAIN_OUTPUT_PRESET_HDR10 : SWAP_CHAIN_OUTPUT_PRESET_SCRGB);
    desired_color_space = (is_hdr10
                               ? reshade::api::color_space::hdr10_st2084
                               : reshade::api::color_space::extended_srgb_linear);
  } else {
    shader_injection.peak_white_nits = 1.f;
    shader_injection.diffuse_white_nits = 1.f;
    shader_injection.graphics_white_nits = 1.f;
    shader_injection.swap_chain_output_preset = (is_hdr10 ? SWAP_CHAIN_OUTPUT_PRESET_SDR : SWAP_CHAIN_OUTPUT_PRESET_SCRGB);
    desired_color_space = (is_hdr10
                               ? reshade::api::color_space::srgb_nonlinear
                               : reshade::api::color_space::extended_srgb_linear);
  }

  if (!current_color_space.has_value() || current_color_space.value() != desired_color_space) {
    renodx::utils::swapchain::ChangeColorSpace(swapchain, desired_color_space);
    current_color_space = desired_color_space;
  }
}

bool OnCreateSampler(reshade::api::device* device, reshade::api::sampler_desc& desc) {
  // With dgVoodoo2 Filtering=appdriven, upgrade mipmapped 3D samplers (max_lod > 0: 0x1, 0x5,
  // 0x15) and bilinear samplers (0x14, including the 4096x4096 -> 3840x2160 scene downsample
  // blit) to 16x anisotropic filtering, while leaving all MAG=POINT UI samplers (0x0, 0x10:
  // map, slider brackets, logo, text) untouched.
  const bool is_mipmapped = (desc.max_lod > 0.f);
  const bool is_bilinear = (desc.filter == reshade::api::filter_mode::min_mag_linear_mip_point);
  if (!is_mipmapped && !is_bilinear) return false;

  desc.filter = reshade::api::filter_mode::anisotropic;
  desc.max_anisotropy = 16.f;
  return true;
}

bool OnCreatePipeline(reshade::api::device* device,
                      reshade::api::pipeline_layout layout,
                      uint32_t subobject_count,
                      const reshade::api::pipeline_subobject* subobjects) {
  bool is_additive_ui_text_ps = false;
  reshade::api::blend_desc* blend_desc = nullptr;

  for (uint32_t i = 0u; i < subobject_count; ++i) {
    if (subobjects[i].type == reshade::api::pipeline_subobject_type::pixel_shader) {
      const auto* shader_desc = static_cast<const reshade::api::shader_desc*>(subobjects[i].data);
      if (shader_desc != nullptr && shader_desc->code != nullptr && shader_desc->code_size > 0u) {
        const uint32_t hash = renodx::utils::hash::ComputeCRC32(
            static_cast<const uint8_t*>(shader_desc->code), shader_desc->code_size);
        if (hash == ADDITIVE_UI_TEXT_PS_HASH) {
          is_additive_ui_text_ps = true;
        }
      }
    } else if (subobjects[i].type == reshade::api::pipeline_subobject_type::blend_state) {
      blend_desc = static_cast<reshade::api::blend_desc*>(subobjects[i].data);
    }
  }

  if (!is_additive_ui_text_ps || blend_desc == nullptr) return false;

  // FFXI's high-res text pass (0x575CF9B6) uses ONE+ONE additive blending directly onto the
  // float16 display buffer. In UNORM that hardware-clamped at 1.0, but in RGBA16F it sums past
  // 1.0 and blooms anti-aliased glyph edges over bright transparent chat backgrounds. Switching
  // to MAX blend preserves 3D HDR where text is black (0) while capping text edges cleanly.
  if (blend_desc->blend_enable[0]
      && blend_desc->source_color_blend_factor[0] == reshade::api::blend_factor::one
      && blend_desc->dest_color_blend_factor[0] == reshade::api::blend_factor::one
      && blend_desc->color_blend_op[0] == reshade::api::blend_op::add) {
    blend_desc->color_blend_op[0] = reshade::api::blend_op::max;
    reshade::log::message(reshade::log::level::info,
                          "[RenoDX FFXI] Overrode 0x575CF9B6 ONE+ONE additive blend to MAX.");
    return true;
  }

  return false;
}

bool initialized = false;

}  // namespace

extern "C" __declspec(dllexport) constexpr const char* NAME = "RenoDX for Final Fantasy XI";
extern "C" __declspec(dllexport) constexpr const char* DESCRIPTION = "RenoDX for Final Fantasy XI (dgVoodoo2 D3D12 + Ashita 4)";

BOOL APIENTRY DllMain(HMODULE h_module, DWORD fdw_reason, LPVOID lpv_reserved) {
  switch (fdw_reason) {
    case DLL_PROCESS_ATTACH:
      if (!reshade::register_addon(h_module)) return FALSE;

      if (!initialized) {
        renodx::mods::shader::force_pipeline_cloning = true;
        renodx::mods::shader::expected_constant_buffer_space = 50;
        renodx::mods::shader::expected_constant_buffer_index = 13;
        renodx::mods::shader::allow_multiple_push_constants = true;

        renodx::mods::swapchain::expected_constant_buffer_index = 13;
        renodx::mods::swapchain::expected_constant_buffer_space = 50;
        renodx::mods::swapchain::use_resource_cloning = true;
        renodx::mods::swapchain::SetUseHDR10(true);
        // dgVoodoo2 Default3DRenderFormat=argb16161616 allocates 64-bit r16g16b16a16_typeless
        // resources with r16g16b16a16_unorm views. Upgrade only full-size display buffers and
        // 3D scene buffers (>= 1024x720) to r16g16b16a16_float so the 960x540 UI buffer stays
        // native UNORM and tiny dynamic textures are left untouched. Using min_dimensions instead
        // of BACK_BUFFER also handles dgVoodoo2 creating the display buffer before the final
        // swapchain resize completes.
        renodx::mods::swapchain::swap_chain_upgrade_targets.push_back({
            .old_format = reshade::api::format::r16g16b16a16_typeless,
            .new_format = reshade::api::format::r16g16b16a16_typeless,
            .dimensions = {
                .width = renodx::utils::resource::ResourceUpgradeInfo::ANY,
                .height = renodx::utils::resource::ResourceUpgradeInfo::ANY,
            },
            .min_dimensions = {.width = 1024, .height = 720},
        });
        renodx::mods::swapchain::swap_chain_proxy_shaders = {
            {
                reshade::api::device_api::d3d11,
                {
                    .vertex_shader = __swap_chain_proxy_vertex_shader_dx11,
                    .pixel_shader = __swap_chain_proxy_pixel_shader_dx11,
                },
            },
            {
                reshade::api::device_api::d3d12,
                {
                    .vertex_shader = __swap_chain_proxy_vertex_shader_dx12,
                    .pixel_shader = __swap_chain_proxy_pixel_shader_dx12,
                },
            },
        };

        reshade::register_event<reshade::addon_event::create_sampler>(OnCreateSampler);
        reshade::register_event<reshade::addon_event::create_pipeline>(OnCreatePipeline);
        reshade::register_event<reshade::addon_event::present>(OnPresent);
        initialized = true;
      }
      break;
    case DLL_PROCESS_DETACH:
      reshade::unregister_event<reshade::addon_event::create_sampler>(OnCreateSampler);
      reshade::unregister_event<reshade::addon_event::create_pipeline>(OnCreatePipeline);
      reshade::unregister_event<reshade::addon_event::present>(OnPresent);
      reshade::unregister_addon(h_module);
      break;
  }

  renodx::utils::settings::Use(fdw_reason, &settings, &OnPresetOff);
  renodx::mods::swapchain::Use(fdw_reason, &shader_injection);
  renodx::mods::shader::Use(fdw_reason, custom_shaders, &shader_injection);

  return TRUE;
}
