/*
 * Copyright (C) 2026 Carlos Lopez
 * SPDX-License-Identifier: MIT
 */

#define ImTextureID ImU64

#define DEBUG_LEVEL_0

#include <d3d12.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <format>
#include <mutex>
#include <optional>
#include <span>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

#include <deps/imgui/imgui.h>
#include <include/reshade.hpp>

#include <embed/shaders.h>

#include "../../mods/shader.hpp"
#include "../../mods/swapchain.hpp"
#include "../../utils/bitwise.hpp"
#include "../../utils/command_action.hpp"
#include "../../utils/constants.hpp"
#include "../../utils/data.hpp"
#include "../../utils/descriptor.hpp"
#include "../../utils/hash.hpp"
#include "../../utils/log.hpp"
#include "../../utils/pipeline.hpp"
#include "../../utils/pipeline_layout.hpp"
#include "../../utils/resource.hpp"
#include "../../utils/settings.hpp"
#include "../../utils/state.hpp"
#include "../../utils/swapchain.hpp"
#include "./scene_split.hpp"
#include "./settings_ui.hpp"
#include "./shared.h"

namespace {

constexpr float SWAP_CHAIN_OUTPUT_PRESET_SDR = 0.f;
constexpr float SWAP_CHAIN_OUTPUT_PRESET_HDR10 = 1.f;
constexpr float GAMMA_CORRECTION_OFF = 0.f;
constexpr float GAMMA_CORRECTION_2_2 = 1.f;
constexpr float RENO_DRT_METHOD_REINHARD = 1.f;
constexpr float RENO_DRT_METHOD_NEUTWO = 3.f;
constexpr float TONE_MAP_TYPE_PRISM = 4.f;
constexpr float SCENE_BLIT_MODE_NONE = 0.f;
constexpr float SCENE_BLIT_MODE_DISPLAY = 1.f;
constexpr float SCENE_BLIT_MODE_SDR = 2.f;
constexpr float SCENE_BLIT_MODE_UI_BACKGROUND = 3.f;
constexpr float SCENE_BLIT_MODE_UI_SCALED = 4.f;
constexpr float SCENE_TEXT_MODE_NONE = 0.f;
constexpr float SCENE_TEXT_MODE_ALPHA = 1.f;
constexpr float SCENE_TEXT_MODE_MAX = 2.f;
constexpr uint32_t SCENE_BLIT_PS_HASH = 0x8C5BA69Fu;
constexpr uint32_t INTERFACE_PS_HASH = 0x607B2AA1u;
constexpr uint32_t INTERFACE_FILL_PS_HASH = 0xBCE32EDAu;
constexpr uint32_t INTERFACE_COMPOSITE_PS_HASH = 0x41CE20BCu;
constexpr uint32_t UI_HEADROOM_PAUSE_FRAMES = 60u;
// Indexed by the Anisotropic Filtering setting. The first entry is Off.
constexpr float ANISOTROPY_LEVELS[] = {0.f, 4.f, 8.f, 16.f};

ShaderInjectData shader_injection;

float current_settings_mode = 0.f;
std::optional<bool> detected_display_hdr;
std::atomic<uint64_t> swapchain_size = 0u;
// Resource last blitted to the display buffer. Identifies the Scene Buffer when size alone is ambiguous.
std::atomic<uint64_t> scene_buffer_handle = 0u;
// Target of this frame's display blit, or 0 before it.
std::atomic<uint64_t> display_buffer_handle = 0u;
// True when this frame drew into a window-sized Scene Buffer. Without a display blit in the same frame, the known Scene
// Buffer is probably the display buffer.
std::atomic<bool> has_window_sized_scene_draw = false;
// Replaces the game's UI buffer. Text shadows need the UNORM clamp at 0 after every layer, and the game's buffer is
// upgraded to float16 when it is large.
struct InterfaceBuffer {
  reshade::api::device* device = nullptr;
  reshade::api::resource resource = {0u};  // 2 array slices (0: interface, 1: scene copy). 0 until the next scene copy.
  reshade::api::resource_view rtv = {0u};
  reshade::api::resource_view srv = {0u};
  reshade::api::resource_view array_srv = {0u};
  bool has_failed = false;
  bool can_scale = false;  // The composite has pipelines for headroom.
  bool is_scaled = false;  // Holds RGB divided by UI_HEADROOM. Contents can outlive a frame, so only a copy changes it.
};
struct InterfaceCompositePipelines {
  reshade::api::device* device = nullptr;
  std::array<reshade::api::pipeline, 2u> pipelines = {};  // MIN, then MAX. 0 when creation failed.
};
// Stands in for the display buffer while the game draws the interface straight onto it.
struct DisplayCopy {
  reshade::api::resource display = {0u};
  reshade::api::resource_view display_rtv = {0u};
  reshade::api::resource_view display_srv = {0u};
  InterfaceBuffer buffer;
};
struct DisplayCopyPipelines {
  reshade::api::device* device = nullptr;
  reshade::api::pipeline fill = {0u};
  std::array<reshade::api::pipeline, 2u> composite = {};  // MIN, then MAX.
  reshade::api::sampler sampler = {0u};
  reshade::api::resource constant_buffer = {0u};
};
std::mutex interface_mutex;
// By the handle of the game's UI buffer.
std::unordered_map<uint64_t, InterfaceBuffer> interface_buffers;
// By the handle of the game's pipeline.
std::unordered_map<uint64_t, InterfaceCompositePipelines> interface_composite_pipelines;
std::unordered_map<uint64_t, DisplayCopy> display_copies;                   // By the display buffer.
std::unordered_map<uint64_t, DisplayCopyPipelines> display_copy_pipelines;  // By the pipeline layout.
// Set for the session when a blend or composite pipeline cannot work with headroom.
std::atomic<bool> is_ui_headroom_blocked = false;
std::atomic<bool> is_display_copy_blocked = false;  // For the session, after a failed composite.
// Counts down after an unsupported draw writes the redirected UI buffer.
std::atomic<uint32_t> ui_headroom_pause_frames = 0u;
std::atomic<bool> has_logged_unsupported_interface_draw = false;

std::optional<InterfaceBuffer> GetInterfaceBuffer(reshade::api::resource resource) {
  const std::scoped_lock lock(interface_mutex);
  const auto found = interface_buffers.find(resource.handle);
  if (found == interface_buffers.end()) return std::nullopt;
  return found->second;
}

void DestroyInterfaceBuffer(const InterfaceBuffer& buffer) {
  if (buffer.rtv.handle != 0u) buffer.device->destroy_resource_view(buffer.rtv);
  if (buffer.srv.handle != 0u) buffer.device->destroy_resource_view(buffer.srv);
  if (buffer.array_srv.handle != 0u) buffer.device->destroy_resource_view(buffer.array_srv);
  if (buffer.resource.handle != 0u) buffer.device->destroy_resource(buffer.resource);
}

void DestroyDisplayCopy(const DisplayCopy& copy) {
  if (copy.display_rtv.handle != 0u) copy.buffer.device->destroy_resource_view(copy.display_rtv);
  if (copy.display_srv.handle != 0u) copy.buffer.device->destroy_resource_view(copy.display_srv);
  DestroyInterfaceBuffer(copy.buffer);
}

// Interface state of one command list, so a layer draw needs no lock and no resource lookup.
struct __declspec(uuid("5f0c1a52-3b7e-4d1c-9a86-0e7c2d94b8f1")) InterfaceListState {
  reshade::api::resource target = {0u};        // The game's only render target, or 0.
  reshade::api::resource addon_buffer = {0u};  // The addon's UI buffer bound in its place, or 0.
  bool is_redirected = false;                  // The addon's buffer is bound in its place.
  bool is_scaled = false;                      // That buffer holds RGB divided by UI_HEADROOM.
  bool needs_scene_copy = false;               // Slice 0 holds the scene copy and has not been copied to slice 1 yet.
  bool has_copy_failed = false;                // Not tried again until the next bind.
  std::optional<DisplayCopy> display_copy;     // Open from the first layer to the next other draw.
  // The game's state, to restore after the addon's own draws.
  bool has_viewport = false;
  reshade::api::viewport viewport = {};
  bool has_scissor_rect = false;
  reshade::api::rect scissor_rect = {};
  reshade::api::primitive_topology topology = reshade::api::primitive_topology::undefined;
};

void CopySceneSlice(reshade::api::command_list* cmd_list, InterfaceListState* list) {
  if (!list->needs_scene_copy) return;
  list->needs_scene_copy = false;
  if (list->addon_buffer.handle == 0u) return;

  auto* native_list = reinterpret_cast<ID3D12GraphicsCommandList*>(static_cast<uintptr_t>(cmd_list->get_native()));
  auto* resource = reinterpret_cast<ID3D12Resource*>(static_cast<uintptr_t>(list->addon_buffer.handle));
  const D3D12_RESOURCE_BARRIER before[2] = {
      {.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
       .Transition = {resource, 0u, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE}},
      {.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
       .Transition = {resource, 1u, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_DEST}},
  };
  native_list->ResourceBarrier(2u, before);
  const D3D12_TEXTURE_COPY_LOCATION dst = {
      .pResource = resource,
      .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX,
      .SubresourceIndex = 1u,
  };
  const D3D12_TEXTURE_COPY_LOCATION src = {
      .pResource = resource,
      .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX,
      .SubresourceIndex = 0u,
  };
  native_list->CopyTextureRegion(&dst, 0u, 0u, 0u, &src, nullptr);
  const D3D12_RESOURCE_BARRIER after[2] = {
      {.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
       .Transition = {resource, 0u, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET}},
      {.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
       .Transition = {resource, 1u, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_RENDER_TARGET}},
  };
  native_list->ResourceBarrier(2u, after);
}

// Gives the addon's buffer the size of the game's. The only place that sets the size.
bool CreateInterfaceBuffer(reshade::api::device* device, reshade::api::resource game_resource,
                           uint16_t slice_count, InterfaceBuffer* buffer) {
  constexpr auto FORMAT = reshade::api::format::r16g16b16a16_unorm;
  const auto game_desc = device->get_resource_desc(game_resource);
  const reshade::api::resource_desc desc(
      game_desc.texture.width, game_desc.texture.height, slice_count, 1u, FORMAT, 1u,
      reshade::api::memory_heap::gpu_only,
      reshade::api::resource_usage::render_target | reshade::api::resource_usage::shader_resource
          | reshade::api::resource_usage::copy_source | reshade::api::resource_usage::copy_dest);
  const reshade::api::resource_view_desc rtv_desc =
      (slice_count > 1u)
          ? reshade::api::resource_view_desc(reshade::api::resource_view_type::texture_2d_array, FORMAT, 0u, 1u, 0u, 1u)
          : reshade::api::resource_view_desc(FORMAT);
  const reshade::api::resource_view_desc srv_desc(FORMAT);
  const reshade::api::resource_view_desc array_srv_desc(
      reshade::api::resource_view_type::texture_2d_array, FORMAT, 0u, 1u, 0u, slice_count);
  buffer->device = device;
  if (device->create_resource(desc, nullptr, reshade::api::resource_usage::render_target, &buffer->resource)
      && device->create_resource_view(buffer->resource, reshade::api::resource_usage::render_target, rtv_desc,
                                      &buffer->rtv)
      && device->create_resource_view(buffer->resource, reshade::api::resource_usage::shader_resource, srv_desc,
                                      &buffer->srv)
      && (slice_count < 2u
          || device->create_resource_view(buffer->resource, reshade::api::resource_usage::shader_resource,
                                          array_srv_desc, &buffer->array_srv))) {
    return true;
  }
  DestroyInterfaceBuffer(*buffer);
  *buffer = {.device = device, .has_failed = true};
  reshade::log::message(reshade::log::level::error, "Failed to create the UI buffer.");
  return false;
}

// Vanilla, SDR output and a peak at or below UI white keep the original interface.
bool IsHeadroomWanted() {
  return shader_injection.tone_map_type != 0.f
         && shader_injection.peak_white_nits > shader_injection.graphics_white_nits;
}
// Samplers keep the state they are created with. DllMain copies this setting here once, before the device exists, so
// changing it cannot mix old and new state in one session.
float active_anisotropic_filtering = 0.f;

auto* split_scene_command_list_setting = new renodx::utils::settings::Setting{
    .key = "DevSplitSceneCommandList",
    .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
    .default_value = 0.f,
    .can_reset = false,
    .label = "[Dev] Split Scene Command List",
    .section = "Graphics",
    .tooltip = "Developer test. Submits the 3D scene to the GPU before the interface is drawn. The image should not change.\n"
               "If this was off when the game started, restart the game after turning it on.",
    .is_global = true,
    .is_visible = []() { return current_settings_mode >= 2.f; },
};

auto* helper_round_trip_setting = new renodx::utils::settings::Setting{
    .key = "DevHelperRoundTrip",
    .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
    .default_value = 0.f,
    .can_reset = false,
    .label = "[Dev] Helper Round Trip",
    .section = "Graphics",
    .tooltip = "Developer test. Sends the 3D scene through renodx-ffxi-helper.exe and back. The image should not change.\n"
               "Needs [Dev] Split Scene Command List. If the helper stopped, turn this off and on to try again.",
    .is_enabled = []() { return split_scene_command_list_setting->GetValue() != 0.f; },
    .is_global = true,
    .is_visible = []() { return current_settings_mode >= 2.f; },
};

auto* helper_mode_setting = new renodx::utils::settings::Setting{
    .key = "DevHelperMode",
    .value_type = renodx::utils::settings::SettingValueType::INTEGER,
    .default_value = 0.f,
    .can_reset = false,
    .label = "[Dev] Helper Mode",
    .section = "Graphics",
    .tooltip = "Developer test. Selects what the helper returns.\n"
               "Copy returns the 3D scene unchanged.\n"
               "Depth Debug shows the scene depth. The farthest depth is magenta.\n"
               "Motion Debug shows camera and character motion. The color is the direction and the brightness is the speed.\n"
               "DLAA anti-aliases the 3D scene. It needs an NVIDIA RTX GPU and nvngx_dlss.dll beside the helper.\n"
               "Needs [Dev] Helper Round Trip.",
    .labels = {"Copy", "Depth Debug", "Motion Debug", "DLAA"},
    .is_enabled = []() {
      return split_scene_command_list_setting->GetValue() != 0.f && helper_round_trip_setting->GetValue() != 0.f;
    },
    .is_global = true,
    .is_visible = []() { return current_settings_mode >= 2.f; },
};

auto* nameplates_after_dlaa_setting = new renodx::utils::settings::Setting{
    .key = "DevNameplatesAfterDLAA",
    .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
    .default_value = 1.f,
    .can_reset = false,
    .label = "[Dev] Draw Nameplates After DLAA",
    .section = "Graphics",
    .tooltip = "Developer test. Keeps character names and damage numbers as sharp and bright as without DLAA.\n"
               "Off sends them through DLAA with the 3D scene, which makes them softer.\n"
               "Needs [Dev] Helper Mode at DLAA.",
    .is_enabled = []() {
      return split_scene_command_list_setting->GetValue() != 0.f && helper_round_trip_setting->GetValue() != 0.f
             && helper_mode_setting->GetValue() == static_cast<float>(ffxi_helper::HelperMode::DLAA);
    },
    .is_global = true,
    .is_visible = []() { return current_settings_mode >= 2.f; },
};

auto* object_motion_setting = new renodx::utils::settings::Setting{
    .key = "DevObjectMotion",
    .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
    .default_value = 1.f,
    .can_reset = false,
    .label = "[Dev] Object Motion Vectors",
    .section = "Graphics",
    .tooltip = "Developer test. Lets DLAA and Motion Debug follow how characters and moving scenery move.\n"
               "Needs [Dev] Helper Mode at Motion Debug or DLAA.",
    .is_enabled = []() {
      const float helper_mode = helper_mode_setting->GetValue();
      return split_scene_command_list_setting->GetValue() != 0.f && helper_round_trip_setting->GetValue() != 0.f
             && (helper_mode == static_cast<float>(ffxi_helper::HelperMode::DEBUG_MOTION)
                 || helper_mode == static_cast<float>(ffxi_helper::HelperMode::DLAA));
    },
    .is_global = true,
    .is_visible = []() { return current_settings_mode >= 2.f; },
};

// Must be the callback of every shader that reads custom_scene_text_mode, so no draw sees a stale value.
bool OnReplaceSceneText(reshade::api::command_list* cmd_list) {
  shader_injection.custom_scene_text_mode = SCENE_TEXT_MODE_NONE;

  // World draws can share these pixel shaders but use a different vertex shader.
  const uint32_t vertex_shader_hash = renodx::utils::state::GetCurrentShaderHash(
      cmd_list, reshade::api::pipeline_stage::vertex_shader);
  if (vertex_shader_hash != ffxi_split::SCREEN_SPACE_VS_HASH) return true;

  shader_injection.custom_scene_text_mode = SCENE_TEXT_MODE_ALPHA;
  if (nameplates_after_dlaa_setting->GetValue() != 0.f && nameplates_after_dlaa_setting->is_enabled()) {
    const auto target = renodx::utils::resource::GetResourceFromView(
        cmd_list->get_device(), renodx::utils::state::GetRenderTarget(cmd_list, 0u));
    ffxi_split::TrySplit(cmd_list, ffxi_split::SplitPoint::SCENE_TEXT, target, ffxi_helper::HelperMode::DLAA);
  }

  const auto* pipeline_info = renodx::utils::state::GetBoundPipelineInfo(
      cmd_list, reshade::api::pipeline_stage::pixel_shader);
  if (pipeline_info == nullptr) return true;

  for (const auto& subobject : pipeline_info->details.subobjects) {
    if (subobject.type != reshade::api::pipeline_subobject_type::blend_state) continue;
    const auto* blend_desc = static_cast<const reshade::api::blend_desc*>(subobject.data);
    // OnCreatePipeline switches the additive damage number pipeline to MAX.
    if (blend_desc->blend_enable[0] && blend_desc->color_blend_op[0] == reshade::api::blend_op::max) {
      shader_injection.custom_scene_text_mode = SCENE_TEXT_MODE_MAX;
    }
  }
  return true;
}

struct TextureSlot {
  uint32_t parameter = 0u;
  uint32_t binding = 0u;
  reshade::api::descriptor_table table = {0u};
};

// Finds the descriptor of t0 in the game's tables.
std::optional<TextureSlot> FindTextureSlot(const renodx::utils::state::BoundDescriptorTables& tables) {
  std::optional<TextureSlot> slot;
  renodx::utils::pipeline_layout::GetPipelineLayoutData(tables.layout, [&](const auto* layout_data) {
    for (const auto& [parameter, table] : tables.tables.entries()) {
      if (parameter >= layout_data->params.size() || table.handle == 0u) continue;
      const auto& param = layout_data->params[parameter];
      if (param.type != reshade::api::pipeline_layout_param_type::descriptor_table) continue;
      for (const auto& range : std::span(param.descriptor_table.ranges, param.descriptor_table.count)) {
        if (range.type != reshade::api::descriptor_type::shader_resource_view
            || !renodx::utils::bitwise::HasAnyFlag(range.visibility, reshade::api::shader_stage::pixel)
            || range.dx_register_space != 0u || range.dx_register_index != 0u) {
          continue;
        }
        slot = {.parameter = static_cast<uint32_t>(parameter), .binding = range.binding, .table = table};
      }
    }
  });
  return slot;
}

// Fills the addon's buffer from the display, or composites it back. Restores the game's state except the render target.
// Returns false before any change when the list has no usable state.
bool DrawDisplayCopy(reshade::api::command_list* cmd_list, const InterfaceListState& list, const DisplayCopy& copy,
                     bool is_fill) {
  auto* device = cmd_list->get_device();
  const auto tables = renodx::utils::state::CopyBoundDescriptorTables(
      cmd_list, renodx::utils::state::PipelineBindPoint::GRAPHICS);
  if (!tables.has_value() || !tables->known) return false;
  const auto slot = FindTextureSlot(*tables);
  const auto* layout_data = renodx::utils::pipeline_layout::GetPipelineLayoutData(tables->layout);
  const auto game_pipeline = renodx::utils::state::GetBoundShaderPipeline(
      cmd_list, reshade::api::pipeline_stage::pixel_shader);
  // Another layout would drop every root argument of the game.
  if (!slot.has_value() || layout_data == nullptr || layout_data->injection_index < 0
      || layout_data->injection_layout.handle != tables->layout.handle || game_pipeline.handle == 0u
      || !list.has_viewport || !list.has_scissor_rect
      || list.topology == reshade::api::primitive_topology::undefined) {
    return false;
  }

  struct DescriptorTablePush {
    uint32_t parameter = 0u;
    uint32_t binding = 0u;
    reshade::api::descriptor_type type = reshade::api::descriptor_type::sampler;
  };
  std::vector<DescriptorTablePush> other_tables;
  for (const auto& [parameter, table] : tables->tables.entries()) {
    if (table.handle == 0u || parameter == slot->parameter) continue;
    if (parameter >= layout_data->params.size()) {
      if (is_fill) return false;
      continue;
    }
    const auto& param = layout_data->params[parameter];
    if (param.type != reshade::api::pipeline_layout_param_type::descriptor_table
        || param.descriptor_table.count == 0u || param.descriptor_table.ranges == nullptr) {
      if (is_fill) return false;
      continue;
    }
    const auto& range = param.descriptor_table.ranges[0];
    if (range.type == reshade::api::descriptor_type::shader_resource_view
        || range.type == reshade::api::descriptor_type::texture_shader_resource_view) {
      other_tables.push_back({.parameter = static_cast<uint32_t>(parameter),
                              .binding = range.binding,
                              .type = reshade::api::descriptor_type::texture_shader_resource_view});
    } else if (range.type == reshade::api::descriptor_type::sampler) {
      other_tables.push_back({.parameter = static_cast<uint32_t>(parameter),
                              .binding = range.binding,
                              .type = reshade::api::descriptor_type::sampler});
    } else if (range.type == reshade::api::descriptor_type::constant_buffer) {
      other_tables.push_back({.parameter = static_cast<uint32_t>(parameter),
                              .binding = range.binding,
                              .type = reshade::api::descriptor_type::constant_buffer});
    } else {
      // Composite must not lose the interface; the addon's shaders read only t0 and the injected constants.
      if (is_fill) return false;
    }
  }

  DisplayCopyPipelines pipelines;
  {
    const std::scoped_lock lock(interface_mutex);
    const auto [entry, is_new] = display_copy_pipelines.try_emplace(tables->layout.handle);
    if (is_new) {
      entry->second.device = device;
      const auto create = [&](std::span<const uint8_t> pixel_shader, reshade::api::format format,
                              std::optional<reshade::api::blend_op> color_op) {
        renodx::utils::pipeline::PipelineSubobjects options = {
            .vertex_shader = __swap_chain_proxy_vertex_shader_dx12,
            .pixel_shader = pixel_shader,
        };
        options.render_target_formats = {format};
        if (color_op.has_value()) {
          auto& blend = options.blend_states[0];
          blend.blend_enable[0] = true;
          blend.source_color_blend_factor[0] = reshade::api::blend_factor::one;
          blend.dest_color_blend_factor[0] = reshade::api::blend_factor::one;
          blend.color_blend_op[0] = *color_op;
          // Alpha is replaced.
          blend.source_alpha_blend_factor[0] = reshade::api::blend_factor::one;
          blend.dest_alpha_blend_factor[0] = reshade::api::blend_factor::zero;
          blend.alpha_blend_op[0] = reshade::api::blend_op::add;
        }
        return renodx::utils::pipeline::CreateRenderPipeline(device, tables->layout, options);
      };
      entry->second.fill = create(__interface_fill, reshade::api::format::r16g16b16a16_unorm, std::nullopt);
      entry->second.composite = {
          create(__interface_display_min, reshade::api::format::r16g16b16a16_float, reshade::api::blend_op::min),
          create(__interface_display_max, reshade::api::format::r16g16b16a16_float, reshade::api::blend_op::max),
      };
      device->create_sampler(
          reshade::api::sampler_desc{.filter = reshade::api::filter_mode::min_mag_linear_mip_point},
          &entry->second.sampler);
      if (device->create_resource(
              reshade::api::resource_desc(256u, reshade::api::memory_heap::cpu_to_gpu,
                                          reshade::api::resource_usage::constant_buffer),
              nullptr, reshade::api::resource_usage::cpu_access, &entry->second.constant_buffer)) {
        void* mapped = nullptr;
        if (device->map_buffer_region(entry->second.constant_buffer, 0u, 256u, reshade::api::map_access::write_only,
                                      &mapped)) {
          std::memset(mapped, 0, 256u);
          device->unmap_buffer_region(entry->second.constant_buffer);
        } else {
          device->destroy_resource(entry->second.constant_buffer);
          entry->second.constant_buffer = {0u};
        }
      }
    }
    pipelines = entry->second;
  }
  if (pipelines.fill.handle == 0u || pipelines.composite[0].handle == 0u || pipelines.composite[1].handle == 0u
      || pipelines.sampler.handle == 0u || pipelines.constant_buffer.handle == 0u) {
    return false;
  }

  const auto source = is_fill ? copy.display : copy.buffer.resource;
  const auto& source_view = is_fill ? copy.display_srv : copy.buffer.srv;
  const auto& target_view = is_fill ? copy.buffer.rtv : copy.display_rtv;
  cmd_list->barrier(source, reshade::api::resource_usage::render_target,
                    reshade::api::resource_usage::shader_resource_pixel);
  cmd_list->bind_render_targets_and_depth_stencil(1u, &target_view, {0u});

  shader_injection.custom_is_scene_blit = copy.buffer.is_scaled ? SCENE_BLIT_MODE_UI_SCALED : SCENE_BLIT_MODE_NONE;
  renodx::utils::constants::PushShaderInjections(
      cmd_list, tables->layout, static_cast<uint32_t>(layout_data->injection_index), false,
      {reinterpret_cast<float*>(&shader_injection), sizeof(shader_injection) / sizeof(float)},
      layout_data->injection_constant_buffer_offset);
  // Uses ReShade's own descriptor heaps. The game's table belongs to a game draw and must not change.
  cmd_list->push_descriptors(reshade::api::shader_stage::all_graphics, tables->layout, slot->parameter,
                             {.binding = slot->binding,
                              .count = 1u,
                              .type = reshade::api::descriptor_type::texture_shader_resource_view,
                              .descriptors = &source_view});
  const std::array<reshade::api::buffer_range, 2u> constant_buffer_ranges = {{
      {.buffer = pipelines.constant_buffer, .offset = 0u, .size = 256u},
      {.buffer = pipelines.constant_buffer, .offset = 0u, .size = 256u},
  }};
  // Keep every other bound table in ReShade's current heaps too, so no table points into the game's heap.
  for (const auto& table_push : other_tables) {
    const void* descriptor = nullptr;
    uint32_t count = 1u;
    if (table_push.type == reshade::api::descriptor_type::sampler) {
      descriptor = &pipelines.sampler;
    } else if (table_push.type == reshade::api::descriptor_type::constant_buffer) {
      descriptor = constant_buffer_ranges.data();
      // ReShade D3D12 treats a single constant_buffer at binding 0 as a root CBV, not a descriptor table.
      if (table_push.binding == 0u) count = 2u;
    } else {
      descriptor = &source_view;
    }
    cmd_list->push_descriptors(reshade::api::shader_stage::all_graphics, tables->layout, table_push.parameter,
                               {.binding = table_push.binding,
                                .count = count,
                                .type = table_push.type,
                                .descriptors = descriptor});
  }

  const auto desc = device->get_resource_desc(copy.display);
  const reshade::api::viewport viewport = {
      .width = static_cast<float>(desc.texture.width),
      .height = static_cast<float>(desc.texture.height),
      .max_depth = 1.f,
  };
  const reshade::api::rect scissor_rect = {
      .right = static_cast<int32_t>(desc.texture.width),
      .bottom = static_cast<int32_t>(desc.texture.height),
  };
  const auto set_topology = [&](reshade::api::primitive_topology topology) {
    const auto state = reshade::api::dynamic_state::primitive_topology;
    const auto value = static_cast<uint32_t>(topology);
    cmd_list->bind_pipeline_states(1u, &state, &value);
  };
  // ReShade's bind_pipeline would also change the blend factor.
  auto* native_list = reinterpret_cast<ID3D12GraphicsCommandList*>(static_cast<uintptr_t>(cmd_list->get_native()));
  const auto set_pipeline = [&](reshade::api::pipeline pipeline) {
    native_list->SetPipelineState(reinterpret_cast<ID3D12PipelineState*>(static_cast<uintptr_t>(pipeline.handle)));
  };

  cmd_list->bind_viewports(0u, 1u, &viewport);
  cmd_list->bind_scissor_rects(0u, 1u, &scissor_rect);
  set_topology(reshade::api::primitive_topology::triangle_list);
  if (is_fill) {
    set_pipeline(pipelines.fill);
    cmd_list->draw(3u, 1u, 0u, 0u);
  } else {
    for (const auto& pipeline : pipelines.composite) {
      set_pipeline(pipeline);
      cmd_list->draw(3u, 1u, 0u, 0u);
    }
  }

  set_pipeline(game_pipeline);
  set_topology(list.topology);
  cmd_list->bind_viewports(0u, 1u, &list.viewport);
  cmd_list->bind_scissor_rects(0u, 1u, &list.scissor_rect);
  // Also brings back the game's descriptor heaps.
  for (const auto& [parameter, table] : tables->tables.entries()) {
    if (table.handle == 0u) continue;
    cmd_list->bind_descriptor_tables(reshade::api::shader_stage::all_graphics, tables->layout,
                                     static_cast<uint32_t>(parameter), 1u, &table);
  }
  cmd_list->barrier(source, reshade::api::resource_usage::shader_resource_pixel,
                    reshade::api::resource_usage::render_target);
  return true;
}

bool OnInterfaceLayer(reshade::api::command_list* cmd_list) {
  auto* list = renodx::utils::data::Get<InterfaceListState>(cmd_list);
  if (list != nullptr && !list->is_redirected && !list->has_copy_failed && list->target.handle != 0u
      && list->target.handle == display_buffer_handle.load(std::memory_order_relaxed)) {
    list->has_copy_failed = true;
    // Without scaling, the copy clips the whole screen at UI white. Only Preset Off guarantees display <= 1.
    const bool is_scaled = renodx::utils::settings::preset_index != 0;
    // Without headroom, the copy would clip highlights on the whole screen.
    if (!is_display_copy_blocked.load(std::memory_order_relaxed)
        && (!is_scaled
            || (!is_ui_headroom_blocked.load(std::memory_order_relaxed)
                && ui_headroom_pause_frames.load(std::memory_order_relaxed) == 0u))
        && list->has_viewport && list->has_scissor_rect
        && list->topology != reshade::api::primitive_topology::undefined) {
      bool is_supported = false;
      renodx::utils::resource::GetLiveResourceInfo(
          list->target, [&](const renodx::utils::resource::ResourceInfo& info) {
            is_supported = info.upgraded && info.desc.texture.samples == 1u
                           && info.desc.texture.format == reshade::api::format::r16g16b16a16_typeless;
          });
      if (is_supported) {
        auto* device = cmd_list->get_device();
        DisplayCopy copy;
        bool has_copy = false;
        {
          const std::scoped_lock lock(interface_mutex);
          const auto [entry, is_new] = display_copies.try_emplace(list->target.handle);
          auto& known = entry->second;
          if (is_new) {
            known.display = list->target;
            const reshade::api::resource_view_desc view_desc(reshade::api::format::r16g16b16a16_float);
            if (CreateInterfaceBuffer(device, known.display, 1u, &known.buffer)
                && (!device->create_resource_view(known.display, reshade::api::resource_usage::render_target, view_desc,
                                                  &known.display_rtv)
                    || !device->create_resource_view(known.display, reshade::api::resource_usage::shader_resource,
                                                     view_desc, &known.display_srv))) {
              known.buffer.has_failed = true;
            }
          }
          if (!known.buffer.has_failed) {
            copy = known;
            has_copy = true;
          }
        }
        if (has_copy) {
          copy.buffer.is_scaled = is_scaled;
          if (DrawDisplayCopy(cmd_list, *list, copy, true)) {
            cmd_list->bind_render_targets_and_depth_stencil(1u, &copy.buffer.rtv,
                                                            renodx::utils::swapchain::GetDepthStencil(cmd_list));
            list->display_copy = copy;
            list->addon_buffer = copy.buffer.resource;
            list->is_redirected = true;
            list->is_scaled = is_scaled;
            list->has_copy_failed = false;
          }
        }
      }
    }
  }
  shader_injection.custom_is_scene_blit =
      (list != nullptr && list->is_scaled) ? SCENE_BLIT_MODE_UI_SCALED : SCENE_BLIT_MODE_NONE;
  return true;
}

renodx::mods::shader::CustomShaders custom_shaders = {
    CustomShaderEntryCallback(0x8C5BA69F, [](reshade::api::command_list* cmd_list) {
      shader_injection.custom_is_scene_blit = SCENE_BLIT_MODE_NONE;

      const uint64_t packed_size = swapchain_size.load(std::memory_order_relaxed);
      const uint32_t swapchain_width = static_cast<uint32_t>(packed_size >> 32u);
      const uint32_t swapchain_height = static_cast<uint32_t>(packed_size & 0xFFFFFFFFu);
      if (swapchain_width == 0u || swapchain_height == 0u) return true;

      const auto& rtvs = renodx::utils::swapchain::GetRenderTargets(cmd_list);
      if (rtvs.empty()) return true;

      auto* device = cmd_list->get_device();
      const auto target = renodx::utils::resource::GetResourceFromView(device, rtvs[0]);
      if (target.handle == 0u) return true;

      uint32_t target_width = 0u;
      uint32_t target_height = 0u;
      renodx::utils::resource::GetLiveResourceInfo(target, [&](const renodx::utils::resource::ResourceInfo& info) {
        target_width = info.desc.texture.width;
        target_height = info.desc.texture.height;
      });

      const uint64_t current_scene_buffer = scene_buffer_handle.load(std::memory_order_relaxed);
      const bool is_scene_buffer = (target.handle == current_scene_buffer);
      const bool is_window_sized = (target_width == swapchain_width && target_height == swapchain_height);
      // Depth of field and cross-fades draw a copy of the scene back into the Scene Buffer, like the display blit does
      // into the display buffer.
      const bool is_scene_sized = is_scene_buffer
                                  || (!is_window_sized
                                      && (target_width == target_height || target_width >= swapchain_width));
      if (is_scene_buffer && is_window_sized) {
        has_window_sized_scene_draw.store(true, std::memory_order_relaxed);
      }
      const uint64_t display_buffer = display_buffer_handle.load(std::memory_order_relaxed);
      // A copy into a buffer in use must be found in every case, or it would leave unscaled contents marked as scaled.
      const auto target_buffer = GetInterfaceBuffer(target);
      const bool can_be_ui_copy = (display_buffer != 0u && target.handle != display_buffer)
                                  || (target_buffer.has_value() && target_buffer->resource.handle != 0u);
      // Most draws are 3D draws into a larger Scene Buffer. They need no more checks.
      if (is_scene_sized && !can_be_ui_copy) return true;

      const auto source_view = renodx::utils::state::GetBoundResourceView(
          cmd_list, reshade::api::shader_stage::pixel, reshade::api::descriptor_type::shader_resource_view, 0u);
      const auto source = renodx::utils::resource::GetResourceFromView(device, source_view);
      const bool is_screen_space = renodx::utils::state::GetCurrentShaderHash(
                                       cmd_list, reshade::api::pipeline_stage::vertex_shader)
                                   == ffxi_split::SCREEN_SPACE_VS_HASH;

      // After the display blit, the game copies the same scene behind the interface. The UI buffer can have any size.
      if (can_be_ui_copy && is_screen_space && source.handle != 0u && source.handle == current_scene_buffer) {
        bool is_scaled = false;
        auto* list = renodx::utils::data::Get<InterfaceListState>(cmd_list);
        if (list != nullptr) {
          const std::scoped_lock lock(interface_mutex);
          const auto found = interface_buffers.find(target.handle);
          if (found != interface_buffers.end() && !found->second.has_failed) {
            auto& buffer = found->second;
            if (buffer.resource.handle == 0u && CreateInterfaceBuffer(device, target, 2u, &buffer)) {
              // Later binds go through OnBindRenderTargets.
              cmd_list->bind_render_targets_and_depth_stencil(
                  1u, &buffer.rtv, renodx::utils::swapchain::GetDepthStencil(cmd_list));
            }
            buffer.is_scaled = buffer.resource.handle != 0u && buffer.can_scale && IsHeadroomWanted()
                               && !is_ui_headroom_blocked.load(std::memory_order_relaxed)
                               && ui_headroom_pause_frames.load(std::memory_order_relaxed) == 0u;
            is_scaled = buffer.is_scaled;
            list->addon_buffer = buffer.resource;
            list->is_redirected = buffer.resource.handle != 0u;
            list->is_scaled = is_scaled;
            list->needs_scene_copy = is_scaled;
          }
        }
        shader_injection.custom_is_scene_blit = is_scaled ? SCENE_BLIT_MODE_UI_SCALED : SCENE_BLIT_MODE_UI_BACKGROUND;
        return true;
      }
      if (is_scene_sized) return true;

      if (is_window_sized) {
        bool is_source_known = false;
        bool is_source_upgraded = false;
        if (source.handle != 0u && source.handle != target.handle) {
          is_source_known = renodx::utils::resource::GetLiveResourceInfo(source, [&](const renodx::utils::resource::ResourceInfo& info) {
            is_source_upgraded = info.upgraded && !GetInterfaceBuffer(source).has_value();
          });
        }

        // With a window-sized Scene Buffer, 3D draws can sample another scene target into it like the display blit does.
        // Only the blit is drawn in screen space.
        if (is_screen_space && is_source_upgraded) {
          scene_buffer_handle.store(source.handle, std::memory_order_relaxed);
        }
        // An unresolved descriptor falls back to size-only detection so the scene is still tone mapped.
        if (is_screen_space && (is_source_upgraded || !is_source_known)) {
          shader_injection.custom_is_scene_blit = SCENE_BLIT_MODE_DISPLAY;
          display_buffer_handle.store(target.handle, std::memory_order_relaxed);
          if (source.handle != 0u && split_scene_command_list_setting->GetValue() != 0.f) {
            // An unknown source may no longer exist, so only a known one is passed on.
            const bool use_helper = is_source_upgraded && helper_round_trip_setting->GetValue() != 0.f;
            const auto helper_mode = static_cast<ffxi_helper::HelperMode>(
                static_cast<uint32_t>(helper_mode_setting->GetValue()));
            ffxi_split::TrySplit(cmd_list, ffxi_split::SplitPoint::SCENE_BLIT,
                                 (use_helper ? source : reshade::api::resource{0u}), helper_mode);
          }
        } else if (!is_source_upgraded) {
          shader_injection.custom_is_scene_blit = SCENE_BLIT_MODE_SDR;
        }
      } else {
        shader_injection.custom_is_scene_blit = SCENE_BLIT_MODE_SDR;
      }
      return true;
    }),
    CustomShaderEntryCallback(0x607B2AA1, &OnInterfaceLayer),
    CustomShaderEntryCallback(0xBCE32EDA, &OnInterfaceLayer),
    CustomShaderEntry(0x4B592F3A),
    CustomShaderEntry(0x4D0594FE),
    CustomShaderEntry(0x18587776),
    CustomShaderEntry(0x5B565211),
    CustomShaderEntryCallback(0x020AB888, &OnReplaceSceneText),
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
    CustomShaderEntryCallback(0xA468F74B, &OnReplaceSceneText),
    CustomShaderEntry(0xB69C7584),
};

auto* output_mode_setting = new renodx::utils::settings::Setting{
    .key = "OutputMode",
    .value_type = renodx::utils::settings::SettingValueType::INTEGER,
    .default_value = SWAP_CHAIN_OUTPUT_PRESET_HDR10,
    .can_reset = false,
    .label = "Output Mode",
    .section = "Display Output",
    .tooltip = "Selects SDR or HDR10 display output.",
    .labels = {"SDR", "HDR10"},
    .is_global = true,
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

auto* tone_map_type_setting = new renodx::utils::settings::Setting{
    .key = "ToneMapType",
    .binding = &shader_injection.tone_map_type,
    .value_type = renodx::utils::settings::SettingValueType::INTEGER,
    .default_value = TONE_MAP_TYPE_PRISM,
    .can_reset = true,
    .label = "Tone Mapper",
    .section = "Tone Mapping",
    .tooltip = "Sets the tone mapper type",
    .labels = {"Vanilla", "None", "ACES", "RenoDRT", "Prism"},
    .is_visible = []() { return current_settings_mode >= 1.f; },
};

auto* gamma_correction_setting = new renodx::utils::settings::Setting{
    .key = "GammaCorrection",
    .binding = &shader_injection.gamma_correction,
    .value_type = renodx::utils::settings::SettingValueType::INTEGER,
    .default_value = GAMMA_CORRECTION_2_2,
    .label = "Gamma Correction",
    .section = "Tone Mapping",
    .tooltip = "Emulates a display EOTF.",
    .labels = {"Off", "2.2", "BT.1886"},
    .is_enabled = []() { return output_mode_setting->GetValue() != 0.f; },
    .is_visible = []() { return current_settings_mode >= 1.f; },
};

auto* anisotropic_filtering_setting = new renodx::utils::settings::Setting{
    .key = "AnisotropicFiltering",
    .value_type = renodx::utils::settings::SettingValueType::INTEGER,
    .default_value = 3.f,
    .label = "Anisotropic Filtering",
    .section = "Graphics",
    .tooltip = "Keeps distant and angled textures sharp. Higher levels are sharper.\n"
               "Off uses the game's own texture filtering.\n"
               "Restart the game to apply.",
    .labels = {"Off", "4x", "8x", "16x"},
    .is_global = true,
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
    new renodx::utils::settings::Setting{
        .value_type = renodx::utils::settings::SettingValueType::LABEL,
        .can_reset = false,
        .label = "4GB Patch Missing",
        .section = "Memory",
        .labels = {"Apply NTCore's 4GB Patch to pol.exe and restart. The game can run out of memory and crash without it."},
        .is_visible = []() { return ffxi_ui::is_memory_limited; },
    },
    output_mode_setting,
    tone_map_type_setting,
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
        .is_visible = []() { return shader_injection.tone_map_type != TONE_MAP_TYPE_PRISM; },
    },
    tone_map_peak_nits_setting,
    tone_map_game_nits_setting,
    tone_map_ui_nits_setting,
    gamma_correction_setting,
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
        .is_visible = []() { return current_settings_mode >= 2.f && shader_injection.tone_map_type != TONE_MAP_TYPE_PRISM; },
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
        .is_visible = []() { return current_settings_mode >= 2.f && shader_injection.tone_map_type != TONE_MAP_TYPE_PRISM; },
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
        .is_visible = []() { return current_settings_mode >= 2.f && shader_injection.tone_map_type != TONE_MAP_TYPE_PRISM; },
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
        .is_visible = []() { return current_settings_mode >= 2.f && shader_injection.tone_map_type != TONE_MAP_TYPE_PRISM; },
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
        .is_visible = []() { return current_settings_mode >= 1.f && shader_injection.tone_map_type != TONE_MAP_TYPE_PRISM; },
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
        .is_visible = []() { return current_settings_mode >= 2.f && shader_injection.tone_map_type != TONE_MAP_TYPE_PRISM; },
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
        .is_visible = []() { return current_settings_mode >= 2.f && shader_injection.tone_map_type != TONE_MAP_TYPE_PRISM; },
    },
    new renodx::utils::settings::Setting{
        .key = "PrismPrimaries",
        .binding = &shader_injection.prism_primaries,
        .value_type = renodx::utils::settings::SettingValueType::INTEGER,
        .default_value = 1.f,
        .label = "Primaries",
        .section = "Tone Mapping",
        .tooltip = "Selects Prism Default filmic primaries or Neutral hue-preserving primaries.",
        .labels = {"Prism Default", "Neutral"},
        .is_visible = []() { return current_settings_mode >= 1.f && shader_injection.tone_map_type == TONE_MAP_TYPE_PRISM; },
    },
    new renodx::utils::settings::Setting{
        .key = "PrismShoulder",
        .binding = &shader_injection.prism_shoulder,
        .value_type = renodx::utils::settings::SettingValueType::INTEGER,
        .default_value = 1.f,
        .label = "Shoulder",
        .section = "Tone Mapping",
        .tooltip = "Reinhard rolls off highlights earlier; C-Infinity Rolloff stays closer to 1:1 before rolling off.",
        .labels = {"Reinhard", "C-Infinity Rolloff"},
        .is_visible = []() { return current_settings_mode >= 1.f && shader_injection.tone_map_type == TONE_MAP_TYPE_PRISM; },
    },
    new renodx::utils::settings::Setting{
        .key = "PrismCompressionStrength",
        .binding = &shader_injection.prism_compression_strength,
        .default_value = 1.5f,
        .label = "Compression Strength",
        .section = "Tone Mapping",
        .tooltip = "Higher values compress highlights more.",
        .min = 1.f,
        .max = 5.f,
        .format = "%.2f",
        .is_visible = []() { return current_settings_mode >= 1.f && shader_injection.tone_map_type == TONE_MAP_TYPE_PRISM
                   && shader_injection.prism_shoulder != 0.f; },
    },
    new renodx::utils::settings::Setting{
        .key = "PrismWhiteClip",
        .binding = &shader_injection.prism_white_clip,
        .default_value = 100.f,
        .label = "White Clip",
        .section = "Tone Mapping",
        .tooltip = "Scene brightness that reaches peak brightness.",
        .min = 1.f,
        .max = 100.f,
        .format = "%.0f",
        .is_visible = []() { return current_settings_mode >= 1.f && shader_injection.tone_map_type == TONE_MAP_TYPE_PRISM; },
    },
    new renodx::utils::settings::Setting{
        .key = "PrismInputGamut",
        .binding = &shader_injection.prism_input_gamut,
        .value_type = renodx::utils::settings::SettingValueType::INTEGER,
        .default_value = 0.f,
        .label = "Input Gamut",
        .section = "Tone Mapping",
        .tooltip = "Limits the game's colors to this gamut before tone mapping.",
        .labels = {"BT709", "Display P3", "BT2020"},
        .is_visible = []() { return current_settings_mode >= 2.f && shader_injection.tone_map_type == TONE_MAP_TYPE_PRISM; },
    },
    new renodx::utils::settings::Setting{
        .key = "PrismOutputGamut",
        .binding = &shader_injection.prism_output_gamut,
        .value_type = renodx::utils::settings::SettingValueType::INTEGER,
        .default_value = 0.f,
        .label = "Output Gamut",
        .section = "Tone Mapping",
        .tooltip = "Limits the tone mapped colors to this gamut. SDR output always uses BT709.",
        .labels = {"BT709", "Display P3", "BT2020"},
        .is_enabled = []() { return output_mode_setting->GetValue() != 0.f; },
        .is_visible = []() { return current_settings_mode >= 2.f && shader_injection.tone_map_type == TONE_MAP_TYPE_PRISM; },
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
        .key = "PrismHighlightDefinition",
        .binding = &shader_injection.prism_highlight_definition,
        .default_value = 50.f,
        .label = "Highlight Definition",
        .section = "Color Grading",
        .tooltip = "Adjusts contrast within highlights.",
        .max = 100.f,
        .parse = [](float value) { return value * 0.02f; },
        .is_visible = []() { return current_settings_mode >= 1.f && shader_injection.tone_map_type == TONE_MAP_TYPE_PRISM; },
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
        .key = "PrismShadowSoftness",
        .binding = &shader_injection.prism_shadow_softness,
        .default_value = 50.f,
        .label = "Shadow Softness",
        .section = "Color Grading",
        .tooltip = "Adjusts contrast within shadows. Higher values are softer.",
        .max = 100.f,
        .parse = [](float value) { return value * 0.02f; },
        .is_visible = []() { return current_settings_mode >= 1.f && shader_injection.tone_map_type == TONE_MAP_TYPE_PRISM; },
    },
    new renodx::utils::settings::Setting{
        .key = "PrismDeepShadow",
        .binding = &shader_injection.prism_deep_shadow,
        .default_value = 0.f,
        .label = "Deep Shadow",
        .section = "Color Grading",
        .tooltip = "Darkens the deepest shadows.",
        .max = 100.f,
        .parse = [](float value) { return std::pow(std::clamp(value * 0.01f, 0.f, 1.f), 5.f); },
        .is_visible = []() { return current_settings_mode >= 1.f && shader_injection.tone_map_type == TONE_MAP_TYPE_PRISM; },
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
        .key = "PrismAttenuation",
        .binding = &shader_injection.prism_attenuation,
        .default_value = 50.f,
        .label = "Attenuation",
        .section = "Color Grading",
        .tooltip = "Controls how quickly bright colors lose saturation. Higher values fade to white sooner.",
        .max = 100.f,
        .parse = [](float value) { return value * 0.01f; },
        .is_visible = []() { return current_settings_mode >= 1.f && shader_injection.tone_map_type == TONE_MAP_TYPE_PRISM; },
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
        .is_visible = []() { return shader_injection.tone_map_type != TONE_MAP_TYPE_PRISM; },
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
        .is_visible = []() { return shader_injection.tone_map_type != TONE_MAP_TYPE_PRISM; },
    },
    anisotropic_filtering_setting,
    split_scene_command_list_setting,
    helper_round_trip_setting,
    helper_mode_setting,
    nameplates_after_dlaa_setting,
    object_motion_setting,
    new renodx::utils::settings::Setting{
        .value_type = renodx::utils::settings::SettingValueType::LABEL,
        .can_reset = false,
        .label = "Restart Required",
        .section = "Graphics",
        .labels = {"Restart the game to apply your changes."},
        .is_visible = []() {
          return anisotropic_filtering_setting->GetValue() != active_anisotropic_filtering;
        },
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

void SyncOutputMode() {
  const bool is_hdr_output = output_mode_setting->GetValue() != 0.f;
  gamma_correction_setting->default_value = is_hdr_output ? GAMMA_CORRECTION_2_2 : GAMMA_CORRECTION_OFF;
  if (is_hdr_output) {
    shader_injection.peak_white_nits = tone_map_peak_nits_setting->GetValue();
    shader_injection.diffuse_white_nits = tone_map_game_nits_setting->GetValue();
    shader_injection.graphics_white_nits = tone_map_ui_nits_setting->GetValue();
    shader_injection.gamma_correction = gamma_correction_setting->GetValue();
    shader_injection.swap_chain_output_preset = SWAP_CHAIN_OUTPUT_PRESET_HDR10;
  } else {
    shader_injection.peak_white_nits = 1.f;
    shader_injection.diffuse_white_nits = 1.f;
    shader_injection.graphics_white_nits = 1.f;
    shader_injection.gamma_correction = GAMMA_CORRECTION_OFF;
    shader_injection.swap_chain_output_preset = SWAP_CHAIN_OUTPUT_PRESET_SDR;
  }

  // mods::swapchain applies the requested space later in this present and again on every swapchain init.
  const auto output_color_space = (is_hdr_output
                                       ? reshade::api::color_space::hdr10_st2084
                                       : reshade::api::color_space::srgb_nonlinear);
  if (!renodx::mods::swapchain::set_color_space
      || renodx::mods::swapchain::target_color_space != output_color_space) {
    renodx::mods::swapchain::SetColorSpace(output_color_space);
  }
}

void DetectDisplayOutputMode(reshade::api::swapchain* swapchain) {
  if (swapchain == nullptr) return;
  const auto display_info = renodx::utils::swapchain::GetDisplayInfo(swapchain);
  if (!display_info.display_config.has_value()) return;

  const bool is_display_hdr = display_info.hdr_supported && display_info.hdr_enabled;
  if (detected_display_hdr.has_value() && *detected_display_hdr == is_display_hdr) return;
  detected_display_hdr = is_display_hdr;

  const float detected_output_mode = is_display_hdr ? SWAP_CHAIN_OUTPUT_PRESET_HDR10 : SWAP_CHAIN_OUTPUT_PRESET_SDR;
  {
    const std::unique_lock lock(renodx::utils::mutex::global_mutex);
    output_mode_setting->default_value = detected_output_mode;
    output_mode_setting->Set(detected_output_mode)->Write();
    gamma_correction_setting->default_value = is_display_hdr ? GAMMA_CORRECTION_2_2 : GAMMA_CORRECTION_OFF;
    if (!renodx::utils::settings::IsPresetOff()) {
      const auto preset_name = renodx::utils::settings::GetCurrentPresetName();
      if (!preset_name.empty()) {
        int saved_value = 0;
        if (!reshade::get_config_value(nullptr, preset_name.c_str(), gamma_correction_setting->key.c_str(),
                                       saved_value)) {
          gamma_correction_setting->Set(gamma_correction_setting->default_value)->Write();
        }
      }
    }
  }

  renodx::utils::log::i(is_display_hdr
                            ? "Display HDR is active; using HDR10 output (default Gamma Correction: 2.2)."
                            : "Display is in SDR mode; using SDR output (Gamma Correction off).");
}

void OnInitSwapchain(reshade::api::swapchain* swapchain, bool resize) {
  (void)resize;
  DetectDisplayOutputMode(swapchain);
  if (detected_display_hdr.has_value()) {
    SyncOutputMode();
  }
}

void OnPresent(reshade::api::command_queue* queue,
               reshade::api::swapchain* swapchain,
               const reshade::api::rect* source_rect,
               const reshade::api::rect* dest_rect,
               uint32_t dirty_rect_count,
               const reshade::api::rect* dirty_rects) {
  const bool has_display_blit = display_buffer_handle.exchange(0u, std::memory_order_relaxed) != 0u;
  if (has_window_sized_scene_draw.exchange(false, std::memory_order_relaxed) && !has_display_blit) {
    scene_buffer_handle.store(0u, std::memory_order_relaxed);
  }
  uint32_t pause_frames = ui_headroom_pause_frames.load(std::memory_order_relaxed);
  while (pause_frames > 0u
         && !ui_headroom_pause_frames.compare_exchange_weak(pause_frames, pause_frames - 1u,
                                                            std::memory_order_relaxed)) {
  }

  ffxi_split::UpdateHelperRoundTrip(
      split_scene_command_list_setting->GetValue() != 0.f && helper_round_trip_setting->GetValue() != 0.f,
      object_motion_setting->GetValue() != 0.f,
      helper_mode_setting->GetValue() == static_cast<float>(ffxi_helper::HelperMode::DLAA));

  if (swapchain == nullptr || !renodx::mods::swapchain::IsUpgraded(swapchain)) return;

  const auto back_buffer_desc = swapchain->get_device()->get_resource_desc(swapchain->get_current_back_buffer());
  swapchain_size.store(
      (static_cast<uint64_t>(back_buffer_desc.texture.width) << 32u) | back_buffer_desc.texture.height,
      std::memory_order_relaxed);

  if (!detected_display_hdr.has_value()) {
    DetectDisplayOutputMode(swapchain);
  }
  SyncOutputMode();
}

bool OnCreateSampler(reshade::api::device* device, reshade::api::sampler_desc& desc) {
  if (active_anisotropic_filtering == 0.f) return false;

  // With dgVoodoo2 Filtering=appdriven, two groups of samplers become anisotropic:
  // - Every mipmapped sampler (max_lod > 0), including 0x1, which is MAG=POINT in the original.
  // - Every bilinear sampler (0x14), including the 4096x4096 -> 3840x2160 scene downsample blit and
  //   any UI draw that uses one.
  // Point samplers without mips (0x0, 0x10: map, slider brackets, logo, text) are untouched.
  const bool is_mipmapped = (desc.max_lod > 0.f);
  const bool is_bilinear = (desc.filter == reshade::api::filter_mode::min_mag_linear_mip_point);
  if (!is_mipmapped && !is_bilinear) return false;

  desc.filter = reshade::api::filter_mode::anisotropic;
  desc.max_anisotropy = ANISOTROPY_LEVELS[static_cast<uint32_t>(active_anisotropic_filtering)];
  return true;
}

// A color as blend factor would be scaled twice, or not at all.
bool HasColorBlendFactor(const reshade::api::blend_desc& blend_desc) {
  const auto is_color = [](reshade::api::blend_factor factor) {
    return factor == reshade::api::blend_factor::source_color
           || factor == reshade::api::blend_factor::one_minus_source_color
           || factor == reshade::api::blend_factor::dest_color
           || factor == reshade::api::blend_factor::one_minus_dest_color;
  };
  return is_color(blend_desc.source_color_blend_factor[0]) || is_color(blend_desc.dest_color_blend_factor[0]);
}

bool OnCreatePipeline(reshade::api::device* device,
                      reshade::api::pipeline_layout layout,
                      uint32_t subobject_count,
                      const reshade::api::pipeline_subobject* subobjects) {
  uint32_t vertex_shader_hash = 0u;
  uint32_t pixel_shader_hash = 0u;
  reshade::api::blend_desc* blend_desc = nullptr;

  for (uint32_t i = 0u; i < subobject_count; ++i) {
    const auto type = subobjects[i].type;
    if (type == reshade::api::pipeline_subobject_type::blend_state) {
      blend_desc = static_cast<reshade::api::blend_desc*>(subobjects[i].data);
    } else if (type == reshade::api::pipeline_subobject_type::vertex_shader
               || type == reshade::api::pipeline_subobject_type::pixel_shader) {
      const auto* shader_desc = static_cast<const reshade::api::shader_desc*>(subobjects[i].data);
      if (shader_desc == nullptr || shader_desc->code == nullptr || shader_desc->code_size == 0u) continue;

      const uint32_t hash = renodx::utils::hash::ComputeCRC32(
          static_cast<const uint8_t*>(shader_desc->code), shader_desc->code_size);
      if (type == reshade::api::pipeline_subobject_type::vertex_shader) {
        vertex_shader_hash = hash;
      } else {
        pixel_shader_hash = hash;
      }
    }
  }

  if (blend_desc == nullptr || !blend_desc->blend_enable[0]) return false;

  if (pixel_shader_hash == INTERFACE_PS_HASH) {
    if (HasColorBlendFactor(*blend_desc)
        && !is_ui_headroom_blocked.exchange(true, std::memory_order_relaxed)) {
      reshade::log::message(reshade::log::level::warning,
                            "Highlights behind the interface are off until restart. Unsupported interface blend.");
    }
    return false;
  }

  // Damage numbers add SRC_ALPHA+ONE onto the float16 Scene Buffer, so the sum with the scene passes
  // 1.0 and becomes an HDR highlight. MAX ignores blend factors, so 0xA468F74B multiplies by alpha.
  if (pixel_shader_hash == ffxi_split::DAMAGE_NUMBER_PS_HASH
      && vertex_shader_hash == ffxi_split::SCREEN_SPACE_VS_HASH
      && blend_desc->source_color_blend_factor[0] == reshade::api::blend_factor::source_alpha
      && blend_desc->dest_color_blend_factor[0] == reshade::api::blend_factor::one
      && blend_desc->color_blend_op[0] == reshade::api::blend_op::add) {
    blend_desc->color_blend_op[0] = reshade::api::blend_op::max;
    reshade::log::message(reshade::log::level::info,
                          "Overrode 0xA468F74B SRC_ALPHA+ONE additive blend to MAX.");
    return true;
  }

  return false;
}

void OnInitCommandList(reshade::api::command_list* cmd_list) {
  renodx::utils::data::Create<InterfaceListState>(cmd_list);
}

void OnDestroyCommandList(reshade::api::command_list* cmd_list) {
  renodx::utils::data::Delete<InterfaceListState>(cmd_list);
}

void OnResetCommandList(reshade::api::command_list* cmd_list) {
  auto* list = renodx::utils::data::Get<InterfaceListState>(cmd_list);
  if (list != nullptr) *list = {};
}

void OnBindRenderTargets(reshade::api::command_list* cmd_list, uint32_t count, const reshade::api::resource_view* rtvs,
                         reshade::api::resource_view dsv) {
  auto* list = renodx::utils::data::Get<InterfaceListState>(cmd_list);
  if (list == nullptr) return;
  CopySceneSlice(cmd_list, list);
  list->target = {0u};
  list->addon_buffer = {0u};
  list->is_redirected = false;
  list->is_scaled = false;
  list->has_copy_failed = false;
  if (count != 1u || rtvs[0].handle == 0u) return;
  list->target = renodx::utils::resource::GetResourceFromView(cmd_list->get_device(), rtvs[0]);
  if (list->display_copy.has_value() && list->display_copy->display.handle == list->target.handle) {
    const auto& buffer = list->display_copy->buffer;
    cmd_list->bind_render_targets_and_depth_stencil(1u, &buffer.rtv, dsv);
    list->addon_buffer = buffer.resource;
    list->is_redirected = true;
    list->is_scaled = buffer.is_scaled;
    return;
  }
  const auto buffer = GetInterfaceBuffer(list->target);
  if (!buffer.has_value() || buffer->resource.handle == 0u) return;
  // Keeps the game's viewport and scissor.
  cmd_list->bind_render_targets_and_depth_stencil(1u, &buffer->rtv, dsv);
  list->addon_buffer = buffer->resource;
  list->is_redirected = true;
  list->is_scaled = buffer->is_scaled;
}

// The display buffer must be in the render target state.
void CloseDisplayCopy(reshade::api::command_list* cmd_list, InterfaceListState* list) {
  const auto copy = *std::exchange(list->display_copy, std::nullopt);
  if (!DrawDisplayCopy(cmd_list, *list, copy, false)) {
    is_display_copy_blocked.store(true, std::memory_order_relaxed);
    reshade::log::message(reshade::log::level::error, "Failed to draw the interface back to the display buffer.");
  }
  const auto& rtvs = renodx::utils::swapchain::GetRenderTargets(cmd_list);
  const auto dsv = renodx::utils::swapchain::GetDepthStencil(cmd_list);
  cmd_list->bind_render_targets_and_depth_stencil(static_cast<uint32_t>(rtvs.size()), rtvs.data(), dsv);
  // ReShade calls raise no events, so redirect again when the game's target is a UI buffer.
  OnBindRenderTargets(cmd_list, static_cast<uint32_t>(rtvs.size()), rtvs.data(), dsv);
}

bool OnClearRenderTargetView(reshade::api::command_list* cmd_list, reshade::api::resource_view rtv,
                             const float color[4], uint32_t rect_count, const reshade::api::rect* rects) {
  const auto resource = renodx::utils::resource::GetResourceFromView(cmd_list->get_device(), rtv);
  std::optional<InterfaceBuffer> buffer;
  if (const auto* list = renodx::utils::data::Get<InterfaceListState>(cmd_list);
      list != nullptr && list->display_copy.has_value() && list->display_copy->display.handle == resource.handle) {
    buffer = list->display_copy->buffer;
  } else {
    buffer = GetInterfaceBuffer(resource);
  }
  if (!buffer.has_value() || buffer->resource.handle == 0u) return false;
  const float divisor = buffer->is_scaled ? UI_HEADROOM : 1.f;
  const float clear_color[4] = {color[0] / divisor, color[1] / divisor, color[2] / divisor, color[3]};
  cmd_list->clear_render_target_view(buffer->rtv, clear_color, rect_count, rects);
  return true;
}

void OnBarrier(reshade::api::command_list* cmd_list, uint32_t count, const reshade::api::resource* resources,
               const reshade::api::resource_usage* old_states, const reshade::api::resource_usage* new_states) {
  auto* list = renodx::utils::data::Get<InterfaceListState>(cmd_list);
  if (list == nullptr || !list->display_copy.has_value()) return;
  const auto display = list->display_copy->display;
  for (uint32_t i = 0u; i < count; ++i) {
    if (resources[i].handle != display.handle || new_states[i] == reshade::api::resource_usage::render_target) continue;
    // The game's barrier is already recorded.
    cmd_list->barrier(display, new_states[i], reshade::api::resource_usage::render_target);
    CloseDisplayCopy(cmd_list, list);
    cmd_list->barrier(display, reshade::api::resource_usage::render_target, new_states[i]);
    return;
  }
}

void OnCloseCommandList(reshade::api::command_list* cmd_list) {
  auto* list = renodx::utils::data::Get<InterfaceListState>(cmd_list);
  if (list != nullptr && list->display_copy.has_value()) CloseDisplayCopy(cmd_list, list);
}

void OnBindViewports(reshade::api::command_list* cmd_list, uint32_t first, uint32_t count,
                     const reshade::api::viewport* viewports) {
  if (first != 0u || count == 0u) return;
  auto* list = renodx::utils::data::Get<InterfaceListState>(cmd_list);
  if (list == nullptr) return;
  list->viewport = viewports[0];
  list->has_viewport = true;
}

void OnBindScissorRects(reshade::api::command_list* cmd_list, uint32_t first, uint32_t count,
                        const reshade::api::rect* rects) {
  if (first != 0u || count == 0u) return;
  auto* list = renodx::utils::data::Get<InterfaceListState>(cmd_list);
  if (list == nullptr) return;
  list->scissor_rect = rects[0];
  list->has_scissor_rect = true;
}

void OnBindPipelineStates(reshade::api::command_list* cmd_list, uint32_t count,
                          const reshade::api::dynamic_state* states, const uint32_t* values) {
  auto* list = renodx::utils::data::Get<InterfaceListState>(cmd_list);
  if (list == nullptr) return;
  for (uint32_t i = 0u; i < count; ++i) {
    if (states[i] == reshade::api::dynamic_state::primitive_topology) {
      list->topology = static_cast<reshade::api::primitive_topology>(values[i]);
    }
  }
}

void OnDestroyResource(reshade::api::device* device, reshade::api::resource resource) {
  // A new resource can get the same handle.
  uint64_t destroyed_handle = resource.handle;
  scene_buffer_handle.compare_exchange_strong(destroyed_handle, 0u, std::memory_order_relaxed);

  InterfaceBuffer buffer;
  DisplayCopy display_copy;
  {
    const std::scoped_lock lock(interface_mutex);
    const auto found_ui = interface_buffers.find(resource.handle);
    if (found_ui != interface_buffers.end() && found_ui->second.device == device) {
      buffer = found_ui->second;
      interface_buffers.erase(found_ui);
    }
    const auto found_display = display_copies.find(resource.handle);
    if (found_display != display_copies.end() && found_display->second.buffer.device == device) {
      display_copy = found_display->second;
      display_copies.erase(found_display);
    }
  }
  // The game's buffer is unused by now, and ours was used only in the same frames.
  DestroyInterfaceBuffer(buffer);
  DestroyDisplayCopy(display_copy);
}

void OnDestroyPipeline(reshade::api::device* device, reshade::api::pipeline pipeline) {
  InterfaceCompositePipelines composite;
  {
    const std::scoped_lock lock(interface_mutex);
    const auto found = interface_composite_pipelines.find(pipeline.handle);
    if (found == interface_composite_pipelines.end() || found->second.device != device) return;
    composite = found->second;
    interface_composite_pipelines.erase(found);
  }
  for (const auto& composite_pipeline : composite.pipelines) {
    if (composite_pipeline.handle != 0u) device->destroy_pipeline(composite_pipeline);
  }
}

void OnDestroyPipelineLayout(reshade::api::device* device, reshade::api::pipeline_layout layout) {
  DisplayCopyPipelines copy_pipelines;
  {
    const std::scoped_lock lock(interface_mutex);
    const auto found = display_copy_pipelines.find(layout.handle);
    if (found == display_copy_pipelines.end() || found->second.device != device) return;
    copy_pipelines = found->second;
    display_copy_pipelines.erase(found);
  }
  if (copy_pipelines.fill.handle != 0u) device->destroy_pipeline(copy_pipelines.fill);
  for (const auto& pipeline : copy_pipelines.composite) {
    if (pipeline.handle != 0u) device->destroy_pipeline(pipeline);
  }
  if (copy_pipelines.sampler.handle != 0u) device->destroy_sampler(copy_pipelines.sampler);
  if (copy_pipelines.constant_buffer.handle != 0u) device->destroy_resource(copy_pipelines.constant_buffer);
}

void OnDestroyDevice(reshade::api::device* device) {
  std::vector<InterfaceBuffer> buffers;
  std::vector<DisplayCopy> copies;
  std::vector<reshade::api::pipeline> pipelines;
  std::vector<reshade::api::sampler> samplers;
  std::vector<reshade::api::resource> resources;
  {
    const std::scoped_lock lock(interface_mutex);
    std::erase_if(interface_buffers, [&](const auto& entry) {
      if (entry.second.device != device) return false;
      buffers.push_back(entry.second);
      return true;
    });
    std::erase_if(display_copies, [&](const auto& entry) {
      if (entry.second.buffer.device != device) return false;
      copies.push_back(entry.second);
      return true;
    });
    std::erase_if(interface_composite_pipelines, [&](const auto& entry) {
      if (entry.second.device != device) return false;
      pipelines.insert(pipelines.end(), entry.second.pipelines.begin(), entry.second.pipelines.end());
      return true;
    });
    std::erase_if(display_copy_pipelines, [&](const auto& entry) {
      if (entry.second.device != device) return false;
      pipelines.push_back(entry.second.fill);
      pipelines.insert(pipelines.end(), entry.second.composite.begin(), entry.second.composite.end());
      samplers.push_back(entry.second.sampler);
      resources.push_back(entry.second.constant_buffer);
      return true;
    });
  }
  for (const auto& buffer : buffers) {
    DestroyInterfaceBuffer(buffer);
  }
  for (const auto& copy : copies) {
    DestroyDisplayCopy(copy);
  }
  for (const auto& pipeline : pipelines) {
    if (pipeline.handle != 0u) device->destroy_pipeline(pipeline);
  }
  for (const auto& sampler : samplers) {
    if (sampler.handle != 0u) device->destroy_sampler(sampler);
  }
  for (const auto& resource : resources) {
    if (resource.handle != 0u) device->destroy_resource(resource);
  }
}

// Pauses headroom while an unknown shader writes the redirected UI buffer, and closes an open display copy before
// any other shader draws onto the display.
constexpr auto ON_INTERFACE_DRAW = []<typename Context>
  requires(std::is_same_v<typename Context::ArgumentType, renodx::utils::command_action::DrawArguments>
           || std::is_same_v<typename Context::ArgumentType, renodx::utils::command_action::DrawIndexedArguments>)
(Context& context) -> renodx::utils::command_action::CallbackResult<Context> {
  // The interface follows the display blit, so 3D draws stop here.
  if (display_buffer_handle.load(std::memory_order_relaxed) == 0u) return {};
  auto* cmd_list = context.cmd_list;
  auto* list = renodx::utils::data::Get<InterfaceListState>(cmd_list);
  if (list == nullptr || !list->is_redirected) return {};
  const uint32_t pixel_shader_hash = renodx::utils::state::GetCurrentShaderHash(
      cmd_list, reshade::api::pipeline_stage::pixel_shader, &context.bound_state_cache);

  const auto is_supported_interface_fill = [&] {
    if (pixel_shader_hash != INTERFACE_FILL_PS_HASH) return false;
    const auto* pipeline_info = renodx::utils::state::GetBoundPipelineInfo(
        cmd_list, reshade::api::pipeline_stage::pixel_shader, &context.bound_state_cache);
    if (pipeline_info == nullptr) return false;
    for (const auto& subobject : pipeline_info->details.subobjects) {
      if (subobject.type != reshade::api::pipeline_subobject_type::blend_state) continue;
      const auto* blend_desc = static_cast<const reshade::api::blend_desc*>(subobject.data);
      return blend_desc == nullptr || !blend_desc->blend_enable[0] || !HasColorBlendFactor(*blend_desc);
    }
    return true;
  };

  if (list->display_copy.has_value() && list->display_copy->display.handle == list->target.handle) {
    if (pixel_shader_hash == INTERFACE_PS_HASH || is_supported_interface_fill()) return {};
    CloseDisplayCopy(cmd_list, list);
    return {};
  }

  if (pixel_shader_hash == SCENE_BLIT_PS_HASH) {
    const auto source = renodx::utils::resource::GetResourceFromView(
        cmd_list->get_device(), renodx::utils::state::GetBoundResourceView(
                                    cmd_list, reshade::api::shader_stage::pixel,
                                    reshade::api::descriptor_type::shader_resource_view, 0u));
    if (source.handle == scene_buffer_handle.load(std::memory_order_relaxed)) return {};
  }
  CopySceneSlice(cmd_list, list);
  if (pixel_shader_hash == INTERFACE_PS_HASH || is_supported_interface_fill()) return {};

  ui_headroom_pause_frames.store(UI_HEADROOM_PAUSE_FRAMES, std::memory_order_relaxed);
  if (list->is_scaled && !has_logged_unsupported_interface_draw.exchange(true, std::memory_order_relaxed)) {
    renodx::utils::log::w(std::format(
        "Unsupported interface draw: pixel shader {:#010x}. Highlights behind the interface are off while it is used.",
        pixel_shader_hash));
  }
  return {};
};

// Reads the addon's UI buffer instead of the game's. With headroom, two draws replace the game's and give
// min(interface, max(display, 1)): MIN with the interface, then MAX with the interface clamped to UI white.
// Only pixels where the scene itself is brighter can stay above UI white.
constexpr auto ON_INTERFACE_COMPOSITE = []<typename Context>
  requires(std::is_same_v<typename Context::ArgumentType, renodx::utils::command_action::DrawArguments>
           || std::is_same_v<typename Context::ArgumentType, renodx::utils::command_action::DrawIndexedArguments>)
(Context& context) -> renodx::utils::command_action::CallbackResult<Context> {
  auto* cmd_list = context.cmd_list;
  auto* device = cmd_list->get_device();
  const auto source = renodx::utils::resource::GetResourceFromView(
      device, renodx::utils::state::GetBoundResourceView(
                  cmd_list, reshade::api::shader_stage::pixel,
                  reshade::api::descriptor_type::shader_resource_view, 0u));
  if (source.handle == 0u) return {};

  // Ordinary textures and 8-bit buffers stay with the game.
  bool is_ui_buffer = false;
  renodx::utils::resource::GetLiveResourceInfo(source, [&](const renodx::utils::resource::ResourceInfo& info) {
    is_ui_buffer = info.desc.texture.format == reshade::api::format::r16g16b16a16_typeless
                   && info.desc.texture.samples == 1u
                   && renodx::utils::bitwise::HasFlag(info.desc.usage, reshade::api::resource_usage::render_target);
  });
  if (!is_ui_buffer) return {};

  // Find the descriptor of t0 in the game's table.
  const auto tables = renodx::utils::state::CopyBoundDescriptorTables(
      cmd_list, renodx::utils::state::PipelineBindPoint::GRAPHICS);
  if (!tables.has_value() || !tables->known) return {};
  const auto slot = FindTextureSlot(*tables);
  const auto* pipeline_info = renodx::utils::state::GetBoundPipelineInfo(
      cmd_list, reshade::api::pipeline_stage::pixel_shader, &context.bound_state_cache);
  if (!slot.has_value() || pipeline_info == nullptr) return {};
  const uint32_t table_parameter = slot->parameter;
  reshade::api::descriptor_table_update update = {
      .table = slot->table,
      .binding = slot->binding,
      .count = 1u,
      .type = reshade::api::descriptor_type::texture_shader_resource_view,
  };

  InterfaceBuffer buffer;
  std::array<reshade::api::pipeline, 2u> pipelines = {};
  {
    const std::scoped_lock lock(interface_mutex);
    const auto [entry, is_new] = interface_composite_pipelines.try_emplace(pipeline_info->pipeline.handle);
    if (is_new) {
      entry->second.device = device;
      // A shallow copy. The cached pipeline info keeps owning the data.
      std::vector<reshade::api::pipeline_subobject> subobjects(pipeline_info->details.subobjects.begin(),
                                                               pipeline_info->details.subobjects.end());
      reshade::api::pipeline_subobject* pixel_shader = nullptr;
      reshade::api::pipeline_subobject* blend_state = nullptr;
      for (auto& subobject : subobjects) {
        if (subobject.type == reshade::api::pipeline_subobject_type::pixel_shader) pixel_shader = &subobject;
        if (subobject.type == reshade::api::pipeline_subobject_type::blend_state) blend_state = &subobject;
      }
      if (pixel_shader != nullptr && blend_state != nullptr
          && !static_cast<const reshade::api::blend_desc*>(blend_state->data)->blend_enable[0]) {
        auto blend_desc = *static_cast<const reshade::api::blend_desc*>(blend_state->data);
        blend_desc.blend_enable[0] = true;
        blend_desc.source_color_blend_factor[0] = reshade::api::blend_factor::one;
        blend_desc.dest_color_blend_factor[0] = reshade::api::blend_factor::one;
        // Alpha is still replaced, as without blending.
        blend_desc.source_alpha_blend_factor[0] = reshade::api::blend_factor::one;
        blend_desc.dest_alpha_blend_factor[0] = reshade::api::blend_factor::zero;
        blend_desc.alpha_blend_op[0] = reshade::api::blend_op::add;
        blend_state->data = &blend_desc;
        auto shader_desc = *static_cast<const reshade::api::shader_desc*>(pixel_shader->data);
        pixel_shader->data = &shader_desc;

        const auto create = [&](std::span<const uint8_t> code, reshade::api::blend_op color_op,
                                reshade::api::pipeline* pipeline) {
          shader_desc.code = code.data();
          shader_desc.code_size = code.size();
          blend_desc.color_blend_op[0] = color_op;
          return device->create_pipeline(pipeline_info->layout, static_cast<uint32_t>(subobjects.size()),
                                         subobjects.data(), pipeline);
        };
        auto& created = entry->second.pipelines;
        if (!create(__interface_composite_min, reshade::api::blend_op::min, &created[0])
            || !create(__interface_composite_max, reshade::api::blend_op::max, &created[1])) {
          reshade::log::message(reshade::log::level::error, "Failed to create the interface composite pipelines.");
        }
      }
    }
    pipelines = entry->second.pipelines;

    auto& known_buffer = interface_buffers[source.handle];
    known_buffer.device = device;
    known_buffer.can_scale = pipelines[0].handle != 0u && pipelines[1].handle != 0u;
    buffer = known_buffer;
  }
  // The game's own draw is right for this frame. The next scene copy switches to the addon's buffer.
  if (buffer.resource.handle == 0u) return {};

  const auto draw = [&] {
    const auto& arguments = context.arguments;
    if constexpr (std::is_same_v<typename Context::ArgumentType, renodx::utils::command_action::DrawArguments>) {
      cmd_list->draw(arguments.vertex_count, arguments.instance_count, arguments.first_vertex,
                     arguments.first_instance);
    } else {
      cmd_list->draw_indexed(arguments.index_count, arguments.instance_count, arguments.first_index,
                             arguments.vertex_offset, arguments.first_instance);
    }
  };

  cmd_list->barrier(buffer.resource, reshade::api::resource_usage::render_target,
                    reshade::api::resource_usage::shader_resource_pixel);
  const bool use_headroom = buffer.is_scaled && buffer.can_scale;
  update.descriptors = use_headroom ? &buffer.array_srv : &buffer.srv;
  device->update_descriptor_tables(1u, &update);
  // The table must be set again after a change to its descriptors.
  cmd_list->bind_descriptor_tables(reshade::api::shader_stage::all_graphics, tables->layout, table_parameter, 1u,
                                   &update.table);
  if (use_headroom) {
    // ReShade's bind_pipeline would also change the topology and the blend factor.
    auto* native_list = reinterpret_cast<ID3D12GraphicsCommandList*>(static_cast<uintptr_t>(cmd_list->get_native()));
    const auto set_pipeline = [&](reshade::api::pipeline pipeline) {
      native_list->SetPipelineState(reinterpret_cast<ID3D12PipelineState*>(static_cast<uintptr_t>(pipeline.handle)));
    };
    for (const auto& pipeline : pipelines) {
      set_pipeline(pipeline);
      draw();
    }
    set_pipeline(pipeline_info->pipeline);
  } else {
    // A second composite pipeline without replacements shows this frame too dark, so stop scaling.
    if (buffer.is_scaled) is_ui_headroom_blocked.store(true, std::memory_order_relaxed);
    draw();
  }
  cmd_list->barrier(buffer.resource, reshade::api::resource_usage::shader_resource_pixel,
                    reshade::api::resource_usage::render_target);
  return {.bypass = true};
};

bool initialized = false;

}  // namespace

extern "C" __declspec(dllexport) constexpr const char* NAME = "RenoDX for Final Fantasy XI";
extern "C" __declspec(dllexport) constexpr const char* DESCRIPTION = "RenoDX for Final Fantasy XI (dgVoodoo2 D3D12 + Ashita 4)";

BOOL APIENTRY DllMain(HMODULE h_module, DWORD fdw_reason, LPVOID lpv_reserved) {
  switch (fdw_reason) {
    case DLL_PROCESS_ATTACH:
      if (!reshade::register_addon(h_module)) return FALSE;

      if (!initialized) {
        SYSTEM_INFO system_info = {};
        GetSystemInfo(&system_info);
        ffxi_ui::is_memory_limited =
            reinterpret_cast<uintptr_t>(system_info.lpMaximumApplicationAddress) <= 0x7FFFFFFFu;
        if (ffxi_ui::is_memory_limited) {
          renodx::utils::log::w(
              "The 4GB patch is missing: the game is limited to 2 GB of memory and can crash. "
              "Apply NTCore's 4GB Patch to pol.exe. See the README.");
        }

        renodx::mods::shader::force_pipeline_cloning = true;
        renodx::mods::shader::expected_constant_buffer_space = 50;
        renodx::mods::shader::expected_constant_buffer_index = 13;
        renodx::mods::shader::allow_multiple_push_constants = true;

        // Lets the 0x8C5BA69F callback read the texture bound to t0 on D3D12.
        renodx::utils::state::use_descriptor_tables = true;
        renodx::utils::descriptor::trace_descriptor_tables = true;

        // Lets OnReplaceSceneText read the blend state of the bound pipeline.
        renodx::utils::pipeline::EnableSubobjectCaching();

        renodx::mods::swapchain::expected_constant_buffer_index = 13;
        renodx::mods::swapchain::expected_constant_buffer_space = 50;
        renodx::mods::swapchain::use_resource_cloning = true;
        renodx::mods::swapchain::SetUseHDR10(true);
        // Defer DXGI color space signaling until display detection selects SDR or HDR10.
        renodx::mods::swapchain::set_color_space = false;
        // dgVoodoo2 Default3DRenderFormat=argb16161616 allocates 64-bit r16g16b16a16_typeless
        // resources with r16g16b16a16_unorm views. Upgrade full-size display buffers and 3D scene
        // buffers (>= 1024x720) to r16g16b16a16_float so tiny dynamic textures are left untouched.
        // Large UI buffers and direct interface draws onto the display buffer are redirected to the
        // addon's own UNORM16 buffer instead. Using min_dimensions instead of BACK_BUFFER also
        // handles dgVoodoo2 creating the display buffer before the final swapchain resize completes.
        renodx::mods::swapchain::resource_upgrade_infos.push_back({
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
        reshade::register_event<reshade::addon_event::init_swapchain>(OnInitSwapchain);
        reshade::register_event<reshade::addon_event::present>(OnPresent);
        reshade::register_event<reshade::addon_event::init_command_list>(OnInitCommandList);
        reshade::register_event<reshade::addon_event::destroy_command_list>(OnDestroyCommandList);
        reshade::register_event<reshade::addon_event::reset_command_list>(OnResetCommandList);
        reshade::register_event<reshade::addon_event::close_command_list>(OnCloseCommandList);
        reshade::register_event<reshade::addon_event::bind_render_targets_and_depth_stencil>(OnBindRenderTargets);
        reshade::register_event<reshade::addon_event::clear_render_target_view>(OnClearRenderTargetView);
        reshade::register_event<reshade::addon_event::barrier>(OnBarrier);
        reshade::register_event<reshade::addon_event::bind_viewports>(OnBindViewports);
        reshade::register_event<reshade::addon_event::bind_scissor_rects>(OnBindScissorRects);
        reshade::register_event<reshade::addon_event::bind_pipeline_states>(OnBindPipelineStates);
        reshade::register_event<reshade::addon_event::destroy_resource>(OnDestroyResource);
        reshade::register_event<reshade::addon_event::destroy_pipeline>(OnDestroyPipeline);
        reshade::register_event<reshade::addon_event::destroy_pipeline_layout>(OnDestroyPipelineLayout);
        reshade::register_event<reshade::addon_event::destroy_device>(OnDestroyDevice);
        initialized = true;
      }
      break;
    case DLL_PROCESS_DETACH:
      reshade::unregister_overlay(renodx::utils::settings::overlay_title.c_str(), ffxi_ui::OnRegisterOverlay);
      reshade::unregister_event<reshade::addon_event::create_sampler>(OnCreateSampler);
      reshade::unregister_event<reshade::addon_event::create_pipeline>(OnCreatePipeline);
      reshade::unregister_event<reshade::addon_event::init_swapchain>(OnInitSwapchain);
      reshade::unregister_event<reshade::addon_event::present>(OnPresent);
      detected_display_hdr.reset();
      reshade::unregister_event<reshade::addon_event::init_command_list>(OnInitCommandList);
      reshade::unregister_event<reshade::addon_event::destroy_command_list>(OnDestroyCommandList);
      reshade::unregister_event<reshade::addon_event::reset_command_list>(OnResetCommandList);
      reshade::unregister_event<reshade::addon_event::close_command_list>(OnCloseCommandList);
      reshade::unregister_event<reshade::addon_event::bind_render_targets_and_depth_stencil>(OnBindRenderTargets);
      reshade::unregister_event<reshade::addon_event::clear_render_target_view>(OnClearRenderTargetView);
      reshade::unregister_event<reshade::addon_event::barrier>(OnBarrier);
      reshade::unregister_event<reshade::addon_event::bind_viewports>(OnBindViewports);
      reshade::unregister_event<reshade::addon_event::bind_scissor_rects>(OnBindScissorRects);
      reshade::unregister_event<reshade::addon_event::bind_pipeline_states>(OnBindPipelineStates);
      reshade::unregister_event<reshade::addon_event::destroy_resource>(OnDestroyResource);
      reshade::unregister_event<reshade::addon_event::destroy_pipeline>(OnDestroyPipeline);
      reshade::unregister_event<reshade::addon_event::destroy_pipeline_layout>(OnDestroyPipelineLayout);
      reshade::unregister_event<reshade::addon_event::destroy_device>(OnDestroyDevice);
      reshade::unregister_addon(h_module);
      break;
  }

  renodx::utils::settings::Use(fdw_reason, &settings, &OnPresetOff);
  if (fdw_reason == DLL_PROCESS_ATTACH) {
    active_anisotropic_filtering = anisotropic_filtering_setting->GetValue();
    if (split_scene_command_list_setting->GetValue() != 0.f) {
      renodx::utils::state::use_snapshot = true;
      for (auto& [shader_hash, custom_shader] : custom_shaders) {
        custom_shader.get_replacement_pipeline = &ffxi_split::GetMotionPipeline;
      }
    }

    // settings::Use loads the config and registers the shared overlay. Show the FFXI overlay in its place.
    const char* overlay_title = renodx::utils::settings::overlay_title.c_str();
    reshade::unregister_overlay(overlay_title, renodx::utils::settings::OnRegisterOverlay);
    reshade::register_overlay(overlay_title, ffxi_ui::OnRegisterOverlay);
  }
  ffxi_split::Use(fdw_reason);
  renodx::mods::swapchain::Use(fdw_reason, &shader_injection);
  if (fdw_reason == DLL_PROCESS_ATTACH) {
    renodx::utils::command_action::RegisterCallback(
        ON_INTERFACE_DRAW, {.command_types = renodx::utils::command_action::COMMAND_TYPE_DIRECT_DRAW});
    renodx::utils::command_action::RegisterCallback(
        ON_INTERFACE_COMPOSITE, {.shader_hash = INTERFACE_COMPOSITE_PS_HASH,
                                 .command_types = renodx::utils::command_action::COMMAND_TYPE_DIRECT_DRAW});
  } else if (fdw_reason == DLL_PROCESS_DETACH) {
    renodx::utils::command_action::UnregisterCallback(ON_INTERFACE_DRAW);
    renodx::utils::command_action::UnregisterCallback(ON_INTERFACE_COMPOSITE);
  }
  renodx::mods::shader::Use(fdw_reason, custom_shaders, &shader_injection);

  return TRUE;
}
