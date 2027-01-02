/*
 * Copyright (C) 2026 Carlos Lopez
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <d3d12.h>
#include <smmintrin.h>
#include <windows.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <format>
#include <limits>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <span>
#include <tuple>
#include <utility>
#include <vector>

#include <include/reshade.hpp>

#include "../../utils/data.hpp"
#include "../../utils/log.hpp"
#include "../../utils/resource.hpp"
#include "../../utils/state.hpp"
#include "./helper_bridge.hpp"
#include "./object_motion.hpp"
#include "./performance.hpp"

// Splits dgVoodoo2's D3D12 command list at the final scene blit: submits what is recorded so far, reopens the same
// list on an addon-owned allocator and restores its state. The Scene Buffer can make a round trip through the 64-bit
// helper between the two halves, together with the frame's camera and depth. For anti-aliasing, the viewport of scene
// draws also moves by a sub-pixel jitter. In anti-aliasing mode the split moves to just before the first scene text
// draw, so that the text is drawn on top of the result. Scene draws whose shape can change also write motion vectors
// to a second render target.
namespace ffxi_split {

constexpr uint32_t ALLOCATOR_RING_SIZE = ffxi_helper_bridge::INPUT_SLOT_COUNT;
constexpr DWORD ALLOCATOR_WAIT_TIMEOUT_MS = 100u;
constexpr uint32_t TIMING_LOG_INTERVAL_SPLITS = 120u;
// Anti-aliasing counts as active for this many presents after its last frame, so that single skipped frames do not
// show.
constexpr uint32_t ANTI_ALIASING_ACTIVE_PRESENTS = 30u;
// dgVoodoo2 vertex shaders of 3D scene draws.
constexpr uint32_t SCENE_VS_HASH_A = 0x89A3DD61u;
constexpr uint32_t SCENE_VS_HASH_B = 0x4CE3AA3Bu;
// In all recordings, their view is the scene camera whenever it has a translation: scenery, characters and grass. Other
// shaders, such as 0xB1D8C4D3, 0xD4FE0554 and 0x0705E76E, have valid cameras that are not the scene's.
constexpr std::array CAMERA_VS_HASHES = {SCENE_VS_HASH_A, SCENE_VS_HASH_B, 0x402259D6u, 0xC145B22Au, 0x08CF9157u};
// Shared by scene text, the final blit and other screen-space draws.
constexpr uint32_t SCREEN_SPACE_VS_HASH = 0x150A0E4Cu;
constexpr uint32_t NAME_PLATE_PS_HASH = 0x020AB888u;
constexpr uint32_t DAMAGE_NUMBER_PS_HASH = 0xA468F74Bu;
// Rows of 16 bytes in b0 of those shaders.
constexpr uint32_t WORLD_FIRST_ROW = 15u;
constexpr uint32_t VIEW_FIRST_ROW = 23u;
constexpr uint32_t PROJECTION_FIRST_ROW = 35u;
constexpr uint32_t ROW_SIZE = 16u;
constexpr uint32_t MAX_VIEWPORTS = D3D12_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
constexpr uint32_t JITTER_PHASE_COUNT = 16u;
// AMD recommends this many for FSR at native resolution.
constexpr uint32_t FSR_JITTER_PHASE_COUNT = 8u;
constexpr size_t MAX_LOGGED_LATE_DRAWS = 64u;

// Halton(2, 3) offsets in pixels, between -0.5 and 0.5.
constexpr auto JITTER_PATTERN = [] {
  const auto halton = [](uint32_t index, uint32_t base) {
    float value = 0.f;
    float fraction = 1.f;
    while (index != 0u) {
      fraction /= static_cast<float>(base);
      value += fraction * static_cast<float>(index % base);
      index /= base;
    }
    return value;
  };
  std::array<std::array<float, 2u>, JITTER_PHASE_COUNT> pattern = {};
  for (uint32_t i = 0u; i < JITTER_PHASE_COUNT; ++i) {
    pattern[i] = {halton(i + 1u, 2u) - 0.5f, halton(i + 1u, 3u) - 0.5f};
  }
  return pattern;
}();

enum SkipReason : uint32_t {
  SKIP_REASON_NO_QUEUE = 1u << 0u,
  SKIP_REASON_NO_LIST = 1u << 1u,
  SKIP_REASON_OPEN_QUERY = 1u << 2u,
  SKIP_REASON_OPEN_RENDER_PASS = 1u << 3u,
  SKIP_REASON_NO_SNAPSHOT = 1u << 4u,
  SKIP_REASON_NO_LAYOUT = 1u << 5u,
  SKIP_REASON_ALLOCATORS_BUSY = 1u << 6u,
  // These skip the helper round trip and its split.
  SKIP_REASON_UNSUPPORTED_SCENE_BUFFER = 1u << 7u,
  SKIP_REASON_UNKNOWN_SCENE_BUFFER_STATE = 1u << 8u,
  // These skip only the depth copy.
  SKIP_REASON_UNSUPPORTED_DEPTH_BUFFER = 1u << 9u,
  SKIP_REASON_UNKNOWN_DEPTH_BUFFER_STATE = 1u << 10u,
  // These skip nothing. The first one warns that the depth buffer may not hold the whole scene.
  WARNING_DEPTH_BUFFER_CLEARED_AGAIN = 1u << 11u,
  WARNING_ANTI_ALIASING_UNAVAILABLE = 1u << 12u,
  // Skips only the split before scene text. The blit split still runs.
  SKIP_REASON_SCENE_TEXT_SPLIT = 1u << 13u,
};

enum class SplitPoint : uint8_t {
  SCENE_TEXT,
  SCENE_BLIT,
};

enum class TextSplitStatus : uint8_t {
  WAITING,
  // No text split until the next present.
  CLOSED,
  // The scene was split before its text, and the blit has not been reached.
  DONE,
};

enum class ObjectMotionStatus : uint8_t {
  OFF,
  // Draws only get back the game's own pipeline and render target.
  RESTORING,
  RECORDING,
};

struct ListTracking {
  uint32_t open_query_count = 0u;
  bool render_pass_open = false;
  int32_t active_allocator_slot = -1;
  // True while submitted or recorded work uses the helper's shared objects and the active slot has not retired.
  bool uses_helper_objects = false;

  bool is_scene_buffer_bound = false;
  // The bound character image, or 0. See UpdateDrawJitter.
  reshade::api::resource character_image = {0u};
  // False for targets and draws that must use the game's own viewports.
  bool can_jitter = false;
  // As set by the game, without jitter.
  uint32_t viewport_count = 0u;
  std::array<reshade::api::viewport, MAX_VIEWPORTS> viewports = {};
  // True while the list's real viewports differ from the ones above.
  bool has_jittered_viewports = false;

  // As set by the game.
  reshade::api::resource_view rtv = {0u};
  reshade::api::resource_view dsv = {0u};
  uint32_t render_target_count = 0u;
  // Tracked only while object motion is on.
  reshade::api::resource vertex_buffer = {0u};
  uint64_t vertex_buffer_offset = 0u;
  uint32_t vertex_stride = 0u;
  reshade::api::resource index_buffer = {0u};
  uint64_t index_buffer_offset = 0u;
  uint32_t index_size = 0u;
  // True while the list also has the motion target bound.
  bool is_motion_target_bound = false;
  // The pipeline that is bound in place of the game's own, or 0.
  reshade::api::pipeline motion_pipeline = {0u};
  // The vertex copy that recorded draws read, or null. The same list must not write it.
  ID3D12Resource* read_vertices = nullptr;
};

struct DrawCall {
  uint32_t count;
  uint32_t instance_count;
  uint32_t first;
  int32_t vertex_offset;
  uint32_t first_instance;
  bool is_indexed;
};

struct AllocatorSlot {
  Microsoft::WRL::ComPtr<ID3D12CommandAllocator> allocator;
  bool in_use_by_list = false;
  uint64_t retire_fence_value = 0u;
  bool has_timestamps = false;
  // The page measurement that the timestamps belong to, or 0 when the frame did not go through anti-aliasing.
  uint32_t measurement_id = 0u;
};

struct SplitResources {
  Microsoft::WRL::ComPtr<ID3D12Fence> retire_fence;
  HANDLE fence_event = nullptr;
  uint64_t last_fence_value = 0u;
  std::array<AllocatorSlot, ALLOCATOR_RING_SIZE> slots;
  uint32_t next_slot = 0u;
  // Both are null when GPU timing is unavailable.
  Microsoft::WRL::ComPtr<ID3D12QueryHeap> timestamp_heap;
  Microsoft::WRL::ComPtr<ID3D12Resource> timestamp_readback;
  // Null until object motion is first used. Its pipelines must be destroyed before it.
  ffxi_motion::ObjectMotion* object_motion = nullptr;

  SplitResources() = default;
  SplitResources(const SplitResources&) = delete;
  SplitResources& operator=(const SplitResources&) = delete;
  ~SplitResources() {
    delete object_motion;
    if (fence_event != nullptr) {
      CloseHandle(fence_event);
    }
  }
};

struct TimingWindow {
  uint32_t splits = 0u;
  uint32_t skips = 0u;
  double cpu_total_ms = 0.;
  double cpu_max_ms = 0.;
  uint32_t gpu_gaps = 0u;
  double gpu_gap_total_ms = 0.;
  double gpu_gap_max_ms = 0.;
  uint32_t frames_without_camera = 0u;
};

// What the draws since the last blit or present showed.
struct FrameInputs {
  bool has_camera = false;
  std::array<float, 16u> view = {};
  std::array<float, 16u> projection = {};
  uint64_t depth_buffer_handle = 0u;
  uint32_t depth_clear_count = 0u;
};

struct SplitState {
  std::shared_mutex mutex;
  bool disabled = false;
  uint32_t logged_skip_reasons = 0u;
  // Vertex shader hash in the high half, pixel shader hash in the low half.
  std::vector<uint64_t> logged_late_draws;
  reshade::api::device* device = nullptr;
  reshade::api::command_queue* queue = nullptr;
  ID3D12CommandQueue* native_queue = nullptr;
  uint64_t timestamp_frequency = 0u;
  renodx::utils::data::ParallelFlatHashMap<reshade::api::command_list*, ListTracking> lists;
  // A raw pointer, so that unloading the addon never releases D3D12 objects.
  SplitResources* resources = nullptr;
  TimingWindow timing;
  ffxi_performance::PageState performance;
  // The resource whose state is tracked, or 0 when the round trip is off. Atomic so that OnBarrier can ignore other
  // resources without taking the mutex.
  std::atomic<uint64_t> scene_buffer_handle = 0u;
  reshade::api::resource_usage scene_buffer_usage = reshade::api::resource_usage::undefined;

  FrameInputs frame_inputs;
  // True until this frame's camera is found. Atomic so that all other draws cost one load.
  std::atomic<bool> is_camera_wanted = false;
  // The depth buffer last bound with the Scene Buffer. Kept between frames.
  uint64_t depth_buffer_handle = 0u;
  // States of all R24G8 depth buffers, or undefined when unknown. Has its own locks, taken after the mutex.
  renodx::utils::data::ParallelFlatHashMap<uint64_t, reshade::api::resource_usage, std::shared_mutex>
      depth_buffer_usages;
  std::atomic<bool> is_tracking_depth = false;
  ffxi_helper::HelperMode helper_mode = ffxi_helper::HelperMode::COPY;
  // Changed only on a present, which also stops the helper of the last method.
  ffxi_helper::AntiAliasingMethod anti_aliasing_method = ffxi_helper::AntiAliasingMethod::OFF;
  // Set on every present, so that all splits of a frame use the same one.
  ffxi_helper::DlssPreset dlss_preset = ffxi_helper::DlssPreset::K;
  bool has_submitted_since_present = false;
  bool has_submitted_before_present = false;

  // How far the scene moves in pixels until the next split. Zero unless the last frame went through anti-aliasing.
  std::array<float, 2u> jitter = {};
  uint32_t next_jitter_phase = 0u;
  // Whether the last helper frame allows jitter in the next game frame.
  bool can_jitter_next_frame = false;
  // Changed only with the mutex held. Atomic so that draws cost one load unless a text split is done.
  std::atomic<TextSplitStatus> text_split_status = TextSplitStatus::WAITING;
  // Size of the Scene Buffer in the last frame that allowed jitter.
  uint32_t scene_width = 0u;
  uint32_t scene_height = 0u;
  // True while any list can have jittered viewports. Atomic so that render target changes cost one load without them.
  std::atomic<bool> may_have_jittered_viewports = false;
  // Both are atomic so that draws cost two loads in frames without a character image.
  std::atomic<bool> is_character_image_bound = false;
  // The image that a character was drawn into in this frame, or 0.
  std::atomic<uint64_t> character_image_handle = 0u;
  // Changed only with the mutex held. Atomic so that draws and binds cost one load when it is off.
  std::atomic<ObjectMotionStatus> object_motion_status = ObjectMotionStatus::OFF;
  // True while ObjectMotion exists. Its vertex counts must follow the game's index buffers also when the status is OFF.
  std::atomic<bool> has_vertex_counts = false;
  // Stops counting at ANTI_ALIASING_ACTIVE_PRESENTS.
  uint32_t presents_since_anti_aliasing = ANTI_ALIASING_ACTIVE_PRESENTS;
};

static SplitState split_state;

enum class AntiAliasingStatus : uint8_t {
  OFF,
  RESTART_REQUIRED,
  HELPER_FAILED,
  STARTING,
  DLAA_UNAVAILABLE,
  FSR_3_UNAVAILABLE,
  FSR_4_UNAVAILABLE,
  WAITING,
  ACTIVE,
};

// Updated on every present. Atomic so that the overlay can read it without the mutex.
static std::atomic<AntiAliasingStatus> anti_aliasing_status = AntiAliasingStatus::OFF;

// The functions below that take SplitState expect its mutex to be held.

static void DisableSession(SplitState* state, const char* operation, HRESULT result) {
  if (state->disabled) return;
  state->disabled = true;
  renodx::utils::log::e(std::format("ffxi_split: {} failed, HRESULT={:#010x}. Split disabled for this session.",
                                    operation, static_cast<uint32_t>(result)));
}

static void LogOnce(SplitState* state, SkipReason reason, const char* prefix, const char* message) {
  if ((state->logged_skip_reasons & reason) != 0u) return;
  state->logged_skip_reasons |= reason;
  renodx::utils::log::w("ffxi_split: ", prefix, message);
}

static void ResetFrameInputs(SplitState* state) {
  state->frame_inputs = {};
  state->character_image_handle.store(0u, std::memory_order_relaxed);
  // Scene draws can be recognized only once the Scene Buffer is known.
  state->is_camera_wanted.store(state->scene_buffer_handle.load(std::memory_order_relaxed) != 0u,
                                std::memory_order_relaxed);
}

// Call after the game changed the list's viewports or render targets, or after can_jitter changed. Unlocks the mutex
// before calling ReShade. These calls raise no addon events, so utils::state only sees the game's viewports.
static void UpdateViewportJitter(reshade::api::command_list* cmd_list,
                                 ListTracking* list,
                                 std::unique_lock<std::shared_mutex>* lock) {
  const auto [jitter_x, jitter_y] = split_state.jitter;
  const bool use_jitter = list->can_jitter && (jitter_x != 0.f || jitter_y != 0.f);
  if (!use_jitter && !list->has_jittered_viewports) return;

  auto viewports = list->viewports;
  const uint32_t viewport_count = list->viewport_count;
  const bool had_jittered_viewports = std::exchange(list->has_jittered_viewports, false);
  for (uint32_t i = 0u; use_jitter && i < viewport_count; ++i) {
    auto& viewport = viewports[i];
    // Smaller viewports are not the 3D scene.
    if (std::abs(viewport.width - static_cast<float>(split_state.scene_width)) >= 1.f
        || std::abs(viewport.height - static_cast<float>(split_state.scene_height)) >= 1.f) {
      continue;
    }
    viewport.x += jitter_x;
    viewport.y += jitter_y;
    list->has_jittered_viewports = true;
  }
  if (!list->has_jittered_viewports && !had_jittered_viewports) return;
  if (list->has_jittered_viewports) {
    split_state.may_have_jittered_viewports.store(true, std::memory_order_relaxed);
  }
  lock->unlock();
  cmd_list->bind_viewports(0u, viewport_count, viewports.data());
}

static bool WaitForFence(const SplitResources& resources, uint64_t value) {
  if (resources.retire_fence->GetCompletedValue() >= value) return true;
  if (FAILED(resources.retire_fence->SetEventOnCompletion(value, resources.fence_event))) return false;
  WaitForSingleObject(resources.fence_event, ALLOCATOR_WAIT_TIMEOUT_MS);
  // The event can also be set by an earlier wait that timed out.
  return resources.retire_fence->GetCompletedValue() >= value;
}

// The new last_fence_value covers all work submitted so far.
static HRESULT SignalRetireFence(SplitState* state) {
  return state->native_queue->Signal(state->resources->retire_fence.Get(), ++state->resources->last_fence_value);
}

// Call only after the list's work was submitted, or was dropped by the app.
static void RetireActiveSlot(SplitState* state, ListTracking* list) {
  if (list->active_allocator_slot < 0) return;
  auto& slot = state->resources->slots[list->active_allocator_slot];
  list->active_allocator_slot = -1;
  list->uses_helper_objects = false;

  const HRESULT result = SignalRetireFence(state);
  if (FAILED(result)) {
    // The slot stays in use, because nothing tells when the GPU is done with it.
    DisableSession(state, "Fence signal", result);
    return;
  }
  slot.retire_fence_value = state->resources->last_fence_value;
  slot.in_use_by_list = false;
}

static void ReleaseQueue(SplitState* state) {
  if (state->resources != nullptr) {
    if (state->resources->object_motion != nullptr) {
      state->resources->object_motion->buffers.Clear();
    }
    // The watchdog releases any queue wait on the helper before it exits, so join it before waiting for the GPU.
    const bool has_failed = (ffxi_helper_bridge::bridge_state.status == ffxi_helper_bridge::SessionStatus::FAILED);
    ffxi_helper_bridge::Stop(has_failed ? ffxi_helper_bridge::SessionStatus::FAILED
                                        : ffxi_helper_bridge::SessionStatus::STOPPED);
    const bool is_watchdog_done = ffxi_helper_bridge::JoinWatchdog(ffxi_helper_bridge::WATCHDOG_JOIN_TIMEOUT_MS);
    if (SUCCEEDED(SignalRetireFence(state)) && WaitForFence(*state->resources, state->resources->last_fence_value)
        && is_watchdog_done) {
      if (state->resources->object_motion != nullptr) {
        for (const auto& [game_pipeline, motion_pipeline] : state->resources->object_motion->pipelines) {
          if (motion_pipeline.pipeline.handle != 0u) {
            state->device->destroy_pipeline(motion_pipeline.pipeline);
          }
        }
      }
      delete ffxi_helper_bridge::bridge_state.session;
      delete state->resources;
    } else {
      renodx::utils::log::w("ffxi_split: The GPU did not finish in time. Split objects were not released.");
    }
    ffxi_helper_bridge::bridge_state.session = nullptr;
    state->resources = nullptr;
  }
  for (auto& [cmd_list, list] : state->lists) {
    list.active_allocator_slot = -1;
    list.uses_helper_objects = false;
    list.is_scene_buffer_bound = false;
    list.character_image = {0u};
    list.can_jitter = false;
    list.is_motion_target_bound = false;
    list.motion_pipeline = {0u};
    list.read_vertices = nullptr;
  }
  state->object_motion_status.store(ObjectMotionStatus::OFF, std::memory_order_relaxed);
  state->has_vertex_counts.store(false, std::memory_order_relaxed);
  state->jitter = {};
  state->text_split_status.store(TextSplitStatus::CLOSED, std::memory_order_relaxed);
  state->scene_buffer_handle = 0u;
  ResetFrameInputs(state);
  state->device = nullptr;
  state->queue = nullptr;
  state->native_queue = nullptr;
}

static void OnInitCommandQueue(reshade::api::command_queue* queue) {
  auto* device = queue->get_device();
  if (device->get_api() != reshade::api::device_api::d3d12) return;
  auto* native_queue = reinterpret_cast<ID3D12CommandQueue*>(static_cast<uintptr_t>(queue->get_native()));
  if (native_queue->GetDesc().Type != D3D12_COMMAND_LIST_TYPE_DIRECT) return;

  const std::unique_lock lock(split_state.mutex);
  if (split_state.queue != nullptr) return;
  split_state.device = device;
  split_state.queue = queue;
  split_state.native_queue = native_queue;
  if (FAILED(native_queue->GetTimestampFrequency(&split_state.timestamp_frequency))) {
    split_state.timestamp_frequency = 0u;
  }
}

static void OnDestroyCommandQueue(reshade::api::command_queue* queue) {
  const std::unique_lock lock(split_state.mutex);
  if (split_state.queue != queue) return;
  ReleaseQueue(&split_state);
}

static void OnDestroyDevice(reshade::api::device* device) {
  const std::unique_lock lock(split_state.mutex);
  if (split_state.device != device) return;
  ReleaseQueue(&split_state);
}

static void OnInitCommandList(reshade::api::command_list* cmd_list) {
  if (cmd_list->get_device()->get_api() != reshade::api::device_api::d3d12) return;
  const std::unique_lock lock(split_state.mutex);
  split_state.lists[cmd_list] = {};
}

static void DropPendingCopies(SplitState* state, reshade::api::command_list* cmd_list) {
  if (state->resources == nullptr || state->resources->object_motion == nullptr) return;
  auto& motion = *state->resources->object_motion;
  if (motion.pending_list == cmd_list) {
    motion.DropPendingCopies();
  }
  if (motion.index_request_list == cmd_list) {
    motion.index_requests.clear();
  }
}

static void OnDestroyCommandList(reshade::api::command_list* cmd_list) {
  const std::unique_lock lock(split_state.mutex);
  const auto found = split_state.lists.find(cmd_list);
  if (found == split_state.lists.end()) return;
  DropPendingCopies(&split_state, cmd_list);
  RetireActiveSlot(&split_state, &found->second);
  split_state.lists.erase(found);
}

static void OnResetCommandList(reshade::api::command_list* cmd_list) {
  const std::unique_lock lock(split_state.mutex);
  const auto found = split_state.lists.find(cmd_list);
  if (found == split_state.lists.end()) return;
  DropPendingCopies(&split_state, cmd_list);
  // The app can only reset a list after submitting it, so this signal follows the work that uses the allocator.
  RetireActiveSlot(&split_state, &found->second);
  found->second = {};
}

// A list that is closed without a split still needs its copies. ReShade raises this before the native call.
static void OnCloseCommandList(reshade::api::command_list* cmd_list) {
  if (split_state.object_motion_status.load(std::memory_order_relaxed) != ObjectMotionStatus::RECORDING) return;
  const std::unique_lock lock(split_state.mutex);
  if (split_state.resources == nullptr || split_state.resources->object_motion == nullptr) return;
  auto& motion = *split_state.resources->object_motion;
  if (motion.pending_list != cmd_list) return;
  ffxi_motion::FlushVertexCopies(
      &motion, reinterpret_cast<ID3D12GraphicsCommandList*>(static_cast<uintptr_t>(cmd_list->get_native())));
  motion.DropPendingCopies();
}

// Call right before the list is submitted. Reads the index ranges that its draws need, in a submission of their own so
// that the buffers are in COMMON. The game keeps the buffers until its list is finished, which is after these copies.
static void SubmitIndexReads(SplitState* state, reshade::api::command_list* cmd_list) {
  if (state->disabled || state->resources == nullptr || state->resources->object_motion == nullptr) return;
  auto& motion = *state->resources->object_motion;
  if (motion.index_fence_value != 0u
      && state->resources->retire_fence->GetCompletedValue() >= motion.index_fence_value) {
    ffxi_motion::FinishIndexReads(&motion);
  }
  if (motion.index_requests.empty() || motion.index_request_list != cmd_list) return;
  HRESULT result = ffxi_motion::RecordIndexReads(&motion);
  motion.index_requests.clear();
  if (FAILED(result)) {
    DisableSession(state, "Index read recording", result);
    return;
  }
  if (result != S_OK) return;
  ID3D12CommandList* const index_lists[] = {motion.index_list.Get()};
  state->native_queue->ExecuteCommandLists(1u, index_lists);
  result = SignalRetireFence(state);
  if (FAILED(result)) {
    DisableSession(state, "Fence signal", result);
  }
  motion.index_fence_value = state->resources->last_fence_value;
}

// ReShade raises this before the native call.
static void OnExecuteCommandList(reshade::api::command_queue* queue, reshade::api::command_list* cmd_list) {
  if (!split_state.has_vertex_counts.load(std::memory_order_relaxed)) return;
  const std::unique_lock lock(split_state.mutex);
  if (split_state.queue != queue) return;
  SubmitIndexReads(&split_state, cmd_list);
}

static bool OnBeginQuery(reshade::api::command_list* cmd_list,
                         reshade::api::query_heap heap,
                         reshade::api::query_type type,
                         uint32_t index) {
  if (type == reshade::api::query_type::timestamp) return false;
  const std::unique_lock lock(split_state.mutex);
  const auto found = split_state.lists.find(cmd_list);
  if (found == split_state.lists.end()) return false;
  ++found->second.open_query_count;
  return false;
}

static bool OnEndQuery(reshade::api::command_list* cmd_list,
                       reshade::api::query_heap heap,
                       reshade::api::query_type type,
                       uint32_t index) {
  // Timestamps have no begin, so counting them would hide an open occlusion query.
  if (type == reshade::api::query_type::timestamp) return false;
  const std::unique_lock lock(split_state.mutex);
  const auto found = split_state.lists.find(cmd_list);
  if (found == split_state.lists.end() || found->second.open_query_count == 0u) return false;
  --found->second.open_query_count;
  return false;
}

static void OnBeginRenderPass(reshade::api::command_list* cmd_list,
                              uint32_t count,
                              const reshade::api::render_pass_render_target_desc* rts,
                              const reshade::api::render_pass_depth_stencil_desc* ds) {
  const std::unique_lock lock(split_state.mutex);
  const auto found = split_state.lists.find(cmd_list);
  if (found == split_state.lists.end()) return;
  found->second.render_pass_open = true;
}

static void OnEndRenderPass(reshade::api::command_list* cmd_list) {
  const std::unique_lock lock(split_state.mutex);
  const auto found = split_state.lists.find(cmd_list);
  if (found == split_state.lists.end()) return;
  found->second.render_pass_open = false;
}

static void OnBarrier(reshade::api::command_list* cmd_list,
                      uint32_t count,
                      const reshade::api::resource* resources,
                      const reshade::api::resource_usage* old_states,
                      const reshade::api::resource_usage* new_states) {
  const uint64_t scene_buffer_handle = split_state.scene_buffer_handle.load(std::memory_order_relaxed);
  const bool is_tracking_depth = split_state.is_tracking_depth.load(std::memory_order_relaxed);
  if (scene_buffer_handle == 0u && !is_tracking_depth) return;
  for (uint32_t i = 0u; i < count; ++i) {
    // UAV barriers have equal states and change nothing.
    if (resources[i].handle == 0u || old_states[i] == new_states[i]) continue;
    if (is_tracking_depth) {
      split_state.depth_buffer_usages.modify_if(resources[i].handle, [&](auto& entry) {
        auto& [handle, usage] = entry;
        // ReShade does not tell which subresource changes. A different old state means that the planes differ.
        const bool is_expected = (usage == reshade::api::resource_usage::undefined || usage == old_states[i]);
        usage = (is_expected && old_states[i] != reshade::api::resource_usage::undefined
                     ? new_states[i]
                     : reshade::api::resource_usage::undefined);
      });
    }
    if (resources[i].handle != scene_buffer_handle) continue;
    const std::unique_lock lock(split_state.mutex);
    if (split_state.scene_buffer_handle.load(std::memory_order_relaxed) != scene_buffer_handle) return;
    // Aliasing barriers have no old state, and their new state is not a real one.
    split_state.scene_buffer_usage = (old_states[i] == reshade::api::resource_usage::undefined
                                          ? reshade::api::resource_usage::undefined
                                          : new_states[i]);
  }
}

static void OnInitResource(reshade::api::device* device,
                           const reshade::api::resource_desc& desc,
                           const reshade::api::subresource_data* initial_data,
                           reshade::api::resource_usage initial_state,
                           reshade::api::resource resource) {
  if (desc.type != reshade::api::resource_type::texture_2d
      || desc.texture.format != reshade::api::format::r24_g8_typeless || desc.texture.samples != 1u
      || device->get_api() != reshade::api::device_api::d3d12) {
    return;
  }
  split_state.depth_buffer_usages.insert_or_assign(resource.handle, initial_state);
  split_state.is_tracking_depth.store(true, std::memory_order_relaxed);
}

static void OnDestroyResource(reshade::api::device* device, reshade::api::resource resource) {
  const bool is_depth_buffer = split_state.is_tracking_depth.load(std::memory_order_relaxed)
                               && split_state.depth_buffer_usages.erase(resource.handle) != 0u;
  if (!is_depth_buffer && !split_state.has_vertex_counts.load(std::memory_order_relaxed)
      && split_state.object_motion_status.load(std::memory_order_relaxed) == ObjectMotionStatus::OFF) {
    return;
  }
  const std::unique_lock lock(split_state.mutex);
  if (split_state.resources != nullptr && split_state.resources->object_motion != nullptr) {
    auto& motion = *split_state.resources->object_motion;
    motion.buffers.buffers.erase(resource.handle);
    motion.DropVertexCounts(resource.handle, 0u, UINT64_MAX);
    motion.changed_buffers.insert(resource.handle);
    if (motion.cached_matrices.buffer == resource.handle) {
      motion.cached_matrices.buffer = 0u;
    }
    auto* buffer = reinterpret_cast<ID3D12Resource*>(static_cast<uintptr_t>(resource.handle));
    const bool has_pending_copies = std::erase_if(motion.pending_copies, [&motion, buffer](const auto& interval) {
                                      if (interval.buffer != buffer) return false;
                                      motion.pending_size -= ffxi_motion::AlignCopySize(interval.end - interval.begin);
                                      return true;
                                    }) != 0u;
    if (has_pending_copies) {
      // A new buffer can get the same handle.
      for (size_t i = motion.first_pending_record; i < motion.current.records.size(); ++i) {
        if (motion.current.records[i].vertex_buffer == buffer) {
          motion.current.records[i].vertex_buffer = nullptr;
        }
      }
    }
  }
  if (split_state.depth_buffer_handle == resource.handle) {
    split_state.depth_buffer_handle = 0u;
  }
  if (split_state.frame_inputs.depth_buffer_handle == resource.handle) {
    split_state.frame_inputs.depth_buffer_handle = 0u;
  }
}

static bool OnCopyBufferRegion(reshade::api::command_list* cmd_list,
                               reshade::api::resource source,
                               uint64_t source_offset,
                               reshade::api::resource dest,
                               uint64_t dest_offset,
                               uint64_t size) {
  if (!split_state.has_vertex_counts.load(std::memory_order_relaxed)) return false;
  const std::unique_lock lock(split_state.mutex);
  if (split_state.resources != nullptr && split_state.resources->object_motion != nullptr) {
    split_state.resources->object_motion->DropVertexCounts(dest.handle, dest_offset, dest_offset + size);
    split_state.resources->object_motion->changed_buffers.insert(dest.handle);
  }
  return false;
}

static bool OnCopyResource(reshade::api::command_list* cmd_list,
                           reshade::api::resource source,
                           reshade::api::resource dest) {
  if (!split_state.has_vertex_counts.load(std::memory_order_relaxed)) return false;
  const std::unique_lock lock(split_state.mutex);
  if (split_state.resources != nullptr && split_state.resources->object_motion != nullptr) {
    split_state.resources->object_motion->DropVertexCounts(dest.handle, 0u, UINT64_MAX);
    split_state.resources->object_motion->changed_buffers.insert(dest.handle);
  }
  return false;
}

static void OnBindRenderTargetsAndDepthStencil(reshade::api::command_list* cmd_list,
                                               uint32_t count,
                                               const reshade::api::resource_view* rtvs,
                                               reshade::api::resource_view dsv) {
  const uint64_t scene_buffer_handle = split_state.scene_buffer_handle.load(std::memory_order_relaxed);
  if (scene_buffer_handle == 0u && !split_state.may_have_jittered_viewports.load(std::memory_order_relaxed)
      && split_state.object_motion_status.load(std::memory_order_relaxed) == ObjectMotionStatus::OFF) {
    return;
  }
  auto* device = cmd_list->get_device();
  reshade::api::resource target = {0u};
  reshade::api::resource depth_buffer = {0u};
  if (scene_buffer_handle != 0u && count != 0u && rtvs[0].handle != 0u) {
    target = renodx::utils::resource::GetResourceFromView(device, rtvs[0]);
  }
  const bool is_scene_buffer = (target.handle != 0u && target.handle == scene_buffer_handle);
  if (target.handle != 0u && dsv.handle != 0u) {
    depth_buffer = renodx::utils::resource::GetResourceFromView(device, dsv);
  }

  std::unique_lock lock(split_state.mutex);
  if (is_scene_buffer && depth_buffer.handle != 0u) {
    split_state.frame_inputs.depth_buffer_handle = depth_buffer.handle;
    if (split_state.depth_buffer_handle != depth_buffer.handle) {
      split_state.depth_buffer_handle = depth_buffer.handle;
      // A buffer that was created before tracking started is unknown until its next barrier.
      split_state.depth_buffer_usages.try_emplace(depth_buffer.handle, reshade::api::resource_usage::undefined);
      split_state.is_tracking_depth.store(true, std::memory_order_relaxed);
    }
  }
  // No other target uses the scene depth buffer.
  const bool is_character_image = !is_scene_buffer && depth_buffer.handle != 0u
                                  && depth_buffer.handle == split_state.frame_inputs.depth_buffer_handle;
  split_state.is_character_image_bound.store(is_character_image, std::memory_order_relaxed);
  const auto found = split_state.lists.find(cmd_list);
  if (found == split_state.lists.end()) return;
  auto& list = found->second;
  list.is_scene_buffer_bound = is_scene_buffer;
  list.character_image = (is_character_image ? target : reshade::api::resource{0u});
  list.can_jitter = is_scene_buffer;
  list.rtv = (count != 0u ? rtvs[0] : reshade::api::resource_view{0u});
  list.dsv = dsv;
  list.render_target_count = count;
  list.is_motion_target_bound = false;
  UpdateViewportJitter(cmd_list, &list, &lock);
}

static void OnBindVertexBuffers(reshade::api::command_list* cmd_list,
                                uint32_t first,
                                uint32_t count,
                                const reshade::api::resource* buffers,
                                const uint64_t* offsets,
                                const uint32_t* strides) {
  if (split_state.object_motion_status.load(std::memory_order_relaxed) == ObjectMotionStatus::OFF) return;
  if (first != 0u || count == 0u) return;
  const std::unique_lock lock(split_state.mutex);
  const auto found = split_state.lists.find(cmd_list);
  if (found == split_state.lists.end()) return;
  found->second.vertex_buffer = buffers[0];
  found->second.vertex_buffer_offset = offsets[0];
  found->second.vertex_stride = strides[0];
}

static void OnBindIndexBuffer(reshade::api::command_list* cmd_list,
                              reshade::api::resource buffer,
                              uint64_t offset,
                              uint32_t index_size) {
  if (split_state.object_motion_status.load(std::memory_order_relaxed) == ObjectMotionStatus::OFF) return;
  const std::unique_lock lock(split_state.mutex);
  const auto found = split_state.lists.find(cmd_list);
  if (found == split_state.lists.end()) return;
  found->second.index_buffer = buffer;
  found->second.index_buffer_offset = offset;
  found->second.index_size = index_size;
}

static void OnBindPipeline(reshade::api::command_list* cmd_list,
                           reshade::api::pipeline_stage stages,
                           reshade::api::pipeline pipeline) {
  if (split_state.object_motion_status.load(std::memory_order_relaxed) == ObjectMotionStatus::OFF) return;
  if (stages == reshade::api::pipeline_stage::all_compute) return;
  const std::unique_lock lock(split_state.mutex);
  const auto found = split_state.lists.find(cmd_list);
  if (found == split_state.lists.end()) return;
  found->second.motion_pipeline = {0u};
}

static void OnDestroyPipeline(reshade::api::device* device, reshade::api::pipeline pipeline) {
  reshade::api::pipeline motion_pipeline = {0u};
  {
    const std::unique_lock lock(split_state.mutex);
    if (split_state.device != device || split_state.resources == nullptr
        || split_state.resources->object_motion == nullptr) {
      return;
    }
    // A new pipeline can get the same handle.
    split_state.resources->object_motion->scenery_pipelines.erase(pipeline.handle);
    auto& pipelines = split_state.resources->object_motion->pipelines;
    const auto found = pipelines.find(pipeline.handle);
    if (found == pipelines.end()) return;
    motion_pipeline = found->second.pipeline;
    pipelines.erase(found);
    // A new pipeline can get the same handle.
    if (motion_pipeline.handle != 0u) {
      for (auto& [cmd_list, list] : split_state.lists) {
        if (list.motion_pipeline == motion_pipeline) {
          list.motion_pipeline = {0u};
        }
      }
    }
  }
  if (motion_pipeline.handle != 0u) {
    device->destroy_pipeline(motion_pipeline);
  }
}

static void OnBindViewports(reshade::api::command_list* cmd_list,
                            uint32_t first,
                            uint32_t count,
                            const reshade::api::viewport* viewports) {
  std::unique_lock lock(split_state.mutex);
  const auto found = split_state.lists.find(cmd_list);
  if (found == split_state.lists.end()) return;
  // Recorded even without jitter, because a render target change can need them later. In D3D12, first is always 0 and
  // each call replaces all viewports.
  auto& list = found->second;
  list.viewport_count = std::min(count, MAX_VIEWPORTS);
  std::copy_n(viewports, list.viewport_count, list.viewports.begin());
  list.has_jittered_viewports = false;
  UpdateViewportJitter(cmd_list, &list, &lock);
}

static bool OnClearDepthStencilView(reshade::api::command_list* cmd_list,
                                    reshade::api::resource_view dsv,
                                    const float* depth,
                                    const uint8_t* stencil,
                                    uint32_t rect_count,
                                    const reshade::api::rect* rects) {
  if (split_state.scene_buffer_handle.load(std::memory_order_relaxed) == 0u || depth == nullptr) return false;
  const auto depth_buffer = renodx::utils::resource::GetResourceFromView(cmd_list->get_device(), dsv);
  const std::unique_lock lock(split_state.mutex);
  if (depth_buffer.handle == 0u || split_state.depth_buffer_handle != depth_buffer.handle) return false;
  ++split_state.frame_inputs.depth_clear_count;
  if (split_state.frame_inputs.depth_clear_count > 1u) {
    LogOnce(&split_state, WARNING_DEPTH_BUFFER_CLEARED_AGAIN, "",
            "The scene depth buffer is cleared more than once per frame.");
  }
  return false;
}

// False when the buffer is too small or not readable by the CPU. Reads four rows from each of the first rows. Upload
// heaps are not cached by the CPU, so each 64 bytes take about 0.25 us even with streaming loads. The table keeps the
// buffer mapped.
__attribute__((target("sse4.1"))) static bool ReadVertexConstants(
    const std::optional<reshade::api::buffer_range>& constants,
    std::span<const uint32_t> first_rows,
    ffxi_motion::BufferTable* buffers,
    std::span<std::array<float, 16u>> matrices) {
  constexpr uint32_t MATRIX_SIZE = 4u * ROW_SIZE;
  const uint64_t constants_end = (first_rows.back() * ROW_SIZE) + MATRIX_SIZE;
  if (!constants.has_value() || constants->buffer.handle == 0u || constants->size < constants_end
      || constants->offset % ROW_SIZE != 0u) {
    return false;
  }
  auto* info = buffers->Find(constants->buffer.handle);
  if (info == nullptr || constants->offset > info->size || info->size - constants->offset < constants_end
      || !info->is_cpu_visible) {
    return false;
  }
  if (info->data == nullptr) {
    auto* buffer = reinterpret_cast<ID3D12Resource*>(static_cast<uintptr_t>(constants->buffer.handle));
    const D3D12_RANGE read_range = {.Begin = 0u, .End = static_cast<SIZE_T>(info->size)};
    void* data = nullptr;
    if (FAILED(buffer->Map(0u, &read_range, &data))) return false;
    info->data = static_cast<uint8_t*>(data);
  }
  auto* rows = reinterpret_cast<__m128i*>(info->data + constants->offset);
  // Streaming loads can otherwise return data from before the game's last write.
  _mm_mfence();
  for (size_t i = 0u; i < first_rows.size(); ++i) {
    for (uint32_t row = 0u; row < 4u; ++row) {
      _mm_storeu_si128(reinterpret_cast<__m128i*>(&matrices[i][4u * row]),
                       _mm_stream_load_si128(rows + first_rows[i] + row));
    }
  }
  return true;
}

// Reads the camera from the first scene draw that has a complete one.
static void CaptureCamera(reshade::api::command_list* cmd_list) {
  if (!split_state.is_camera_wanted.load(std::memory_order_relaxed)) return;
  const uint32_t vertex_shader_hash = renodx::utils::state::GetCurrentShaderHash(
      cmd_list, reshade::api::pipeline_stage::vertex_shader);
  if (std::ranges::find(CAMERA_VS_HASHES, vertex_shader_hash) == CAMERA_VS_HASHES.end()) return;
  const auto target = renodx::utils::resource::GetResourceFromView(
      cmd_list->get_device(), renodx::utils::state::GetRenderTarget(cmd_list, 0u));
  if (target.handle == 0u || target.handle != split_state.scene_buffer_handle.load(std::memory_order_relaxed)) return;

  constexpr std::array FIRST_ROWS = {VIEW_FIRST_ROW, PROJECTION_FIRST_ROW};
  std::array<std::array<float, 16u>, 2u> matrices = {};
  const auto constants =
      renodx::utils::state::CopyBoundConstantBuffer(cmd_list, reshade::api::shader_stage::vertex, 0u, 0u);
  ffxi_motion::BufferTable buffers;
  if (!ReadVertexConstants(constants, FIRST_ROWS, &buffers, matrices)) return;
  const auto& [view, projection] = matrices;

  const auto is_finite = [](float value) { return std::isfinite(value); };
  const bool is_valid = std::ranges::all_of(view, is_finite) && std::ranges::all_of(projection, is_finite)
                        && std::abs(projection[0]) > 1e-4f && std::abs(projection[5]) > 1e-4f
                        && std::abs(projection[14] + 1.f) < 1e-3f && std::abs(projection[11] + 0.1f) < 1e-3f
                        && std::abs(view[15] - 1.f) < 1e-3f
                        && std::abs(view[12]) + std::abs(view[13]) + std::abs(view[14]) < 1e-3f;
  // Many scene draws use a view without translation. Only the main camera's view can be used.
  const bool has_translation = (view[3] * view[3]) + (view[7] * view[7]) + (view[11] * view[11]) > 1e-6f;
  // A later draw can still have the camera.
  if (!is_valid || !has_translation) return;

  const std::unique_lock lock(split_state.mutex);
  // Another list can have found it, or the round trip can have stopped.
  if (!split_state.is_camera_wanted.load(std::memory_order_relaxed)) return;
  split_state.is_camera_wanted.store(false, std::memory_order_relaxed);
  split_state.frame_inputs.has_camera = true;
  split_state.frame_inputs.view = view;
  split_state.frame_inputs.projection = projection;
}

// After a text split, warns about draws into the Scene Buffer that are not scene text, because they miss
// anti-aliasing. Logs the first draw of each shader pair.
static void CheckLateSceneDraw(reshade::api::command_list* cmd_list, uint32_t vertex_or_index_count, bool is_indexed) {
  if (split_state.text_split_status.load(std::memory_order_relaxed) != TextSplitStatus::DONE) return;
  const uint32_t vertex_shader_hash = renodx::utils::state::GetCurrentShaderHash(
      cmd_list, reshade::api::pipeline_stage::vertex_shader);
  const uint32_t pixel_shader_hash = renodx::utils::state::GetCurrentShaderHash(
      cmd_list, reshade::api::pipeline_stage::pixel_shader);
  if (vertex_shader_hash == SCREEN_SPACE_VS_HASH
      && (pixel_shader_hash == NAME_PLATE_PS_HASH || pixel_shader_hash == DAMAGE_NUMBER_PS_HASH)) {
    return;
  }
  const auto target = renodx::utils::resource::GetResourceFromView(
      cmd_list->get_device(), renodx::utils::state::GetRenderTarget(cmd_list, 0u));
  if (target.handle == 0u || target.handle != split_state.scene_buffer_handle.load(std::memory_order_relaxed)) return;

  const std::unique_lock lock(split_state.mutex);
  auto& logged_draws = split_state.logged_late_draws;
  const uint64_t shader_pair = (static_cast<uint64_t>(vertex_shader_hash) << 32u) | pixel_shader_hash;
  if (logged_draws.size() >= MAX_LOGGED_LATE_DRAWS
      || std::ranges::find(logged_draws, shader_pair) != logged_draws.end()) {
    return;
  }
  logged_draws.push_back(shader_pair);
  renodx::utils::log::w(std::format(
      "ffxi_split: A draw after the scene text misses anti-aliasing. Vertex shader {:#010x}, pixel shader {:#010x}, "
      "{} {}.",
      vertex_shader_hash, pixel_shader_hash, vertex_or_index_count, (is_indexed ? "indices" : "vertices")));
}

// Call before every draw. The game draws a character with a blur effect or a fade into an image of its own first, and
// then draws that image into the Scene Buffer. The character needs the jitter. The finished image does not, because it
// would move twice.
static void UpdateDrawJitter(reshade::api::command_list* cmd_list, const DrawCall& draw) {
  const uint64_t character_image_handle = split_state.character_image_handle.load(std::memory_order_relaxed);
  if (character_image_handle == 0u && !split_state.is_character_image_bound.load(std::memory_order_relaxed)) return;
  std::unique_lock lock(split_state.mutex);
  const auto found = split_state.lists.find(cmd_list);
  if (found == split_state.lists.end()) return;
  auto& list = found->second;
  bool can_jitter = list.is_scene_buffer_bound;
  if (list.character_image.handle != 0u) {
    // The game also uses the image to test the visibility of lights, with screen-space draws.
    can_jitter = renodx::utils::state::GetCurrentShaderHash(cmd_list, reshade::api::pipeline_stage::vertex_shader)
                 != SCREEN_SPACE_VS_HASH;
    if (can_jitter) {
      split_state.character_image_handle.store(list.character_image.handle, std::memory_order_relaxed);
    }
  } else if (can_jitter && character_image_handle != 0u && !draw.is_indexed && draw.count == 4u) {
    const auto texture_view = renodx::utils::state::GetBoundResourceView(
        cmd_list, reshade::api::shader_stage::pixel, reshade::api::descriptor_type::shader_resource_view, 0u);
    can_jitter = renodx::utils::resource::GetResourceFromView(cmd_list->get_device(), texture_view).handle
                 != character_image_handle;
  }
  if (std::exchange(list.can_jitter, can_jitter) == can_jitter) return;
  UpdateViewportJitter(cmd_list, &list, &lock);
}

// Call before every draw. Gives a draw that can have its own motion the motion pipeline and the second render target,
// and gives every other draw the game's own state. The native calls raise no addon events, so utils::state only sees the
// game's state.
static void UpdateObjectMotion(reshade::api::command_list* cmd_list, const DrawCall& draw) {
  if (split_state.object_motion_status.load(std::memory_order_relaxed) == ObjectMotionStatus::OFF) return;
  const auto cpu_start = std::chrono::steady_clock::now();
  const std::unique_lock lock(split_state.mutex);
  const auto status = split_state.object_motion_status.load(std::memory_order_relaxed);
  const auto found_list = split_state.lists.find(cmd_list);
  if (status == ObjectMotionStatus::OFF || found_list == split_state.lists.end()) return;
  auto& list = found_list->second;
  auto& motion = *split_state.resources->object_motion;
  auto* native_list = reinterpret_cast<ID3D12GraphicsCommandList*>(static_cast<uintptr_t>(cmd_list->get_native()));
  const auto* pipeline_info =
      renodx::utils::state::GetBoundPipelineInfo(cmd_list, reshade::api::pipeline_stage::vertex_shader);

  // Returns false when the draw must use the game's own state.
  const auto bind_motion_state = [&]() -> bool {
    if (status != ObjectMotionStatus::RECORDING || pipeline_info == nullptr) return false;
    if (!list.is_scene_buffer_bound && list.character_image.handle == 0u) return false;
    if (list.render_target_count != 1u || list.dsv.handle == 0u) return false;
    if (draw.instance_count != 1u || draw.first_instance != 0u || draw.vertex_offset != 0) return false;
    if (draw.count == 0u || list.viewport_count != 1u || list.vertex_buffer.handle == 0u) return false;
    if (draw.is_indexed && (list.index_buffer.handle == 0u || list.index_size != 2u)) return false;
    if (list.vertex_stride == 0u || list.read_vertices == motion.current_vertices.Get()
        || (motion.pending_list != nullptr && motion.pending_list != cmd_list)) {
      return false;
    }
    auto* session = ffxi_helper_bridge::bridge_state.session;
    const auto& viewport = list.viewports[0];
    if (std::abs(viewport.width - static_cast<float>(session->width)) >= 1.f
        || std::abs(viewport.height - static_cast<float>(session->height)) >= 1.f
        || viewport.min_depth != 0.f || viewport.max_depth != 1.f) {
      return false;
    }
    const auto* found_buffer = motion.buffers.Find(list.vertex_buffer.handle);
    if (found_buffer == nullptr || list.vertex_buffer_offset >= found_buffer->size) return false;
    const uint64_t vertex_buffer_size = found_buffer->size;
    // The game writes the vertices of animated models to upload heaps in each frame. Scenery stays in default heaps.
    const bool is_scenery = !found_buffer->is_upload_heap;
    // Animated models have indices, and scenery has none. Swaying grass is in default heaps and has indices. It switches
    // between vertex buffers, so it cannot be matched.
    if (draw.is_indexed == is_scenery) return false;
    const ffxi_motion::SceneryPipeline* scenery_pipeline = nullptr;
    if (is_scenery) {
      if (found_buffer->is_cpu_visible) return false;
      auto found_scenery = motion.scenery_pipelines.find(pipeline_info->pipeline.handle);
      if (found_scenery == motion.scenery_pipelines.end()) {
        // The shader hash depends on the lights and the fog, so the shader's code decides.
        ffxi_motion::SceneryPipeline candidate;
        for (const auto& shader : pipeline_info->shader_details) {
          if (shader.stage == reshade::api::pipeline_stage::vertex_shader) {
            candidate.vertex_shader_hash = shader.shader_hash;
          } else if (shader.stage == reshade::api::pipeline_stage::pixel_shader) {
            candidate.pixel_shader_hash = shader.shader_hash;
          }
        }
        const auto& subobjects = pipeline_info->details.subobjects;
        const auto vertex_shader =
            std::ranges::find(subobjects, reshade::api::pipeline_subobject_type::vertex_shader,
                              &reshade::api::pipeline_subobject::type);
        const auto depth_stencil_state =
            std::ranges::find(subobjects, reshade::api::pipeline_subobject_type::depth_stencil_state,
                              &reshade::api::pipeline_subobject::type);
        const char* refusal = "incomplete pipeline state";
        if (vertex_shader != subobjects.end() && vertex_shader->count != 0u && vertex_shader->data != nullptr
            && depth_stencil_state != subobjects.end() && depth_stencil_state->count != 0u
            && depth_stencil_state->data != nullptr) {
          const auto& depth_stencil_desc =
              *static_cast<const reshade::api::depth_stencil_desc*>(depth_stencil_state->data);
          if (!depth_stencil_desc.depth_enable || !depth_stencil_desc.depth_write_mask) {
            refusal = "does not write depth";
          } else {
            const auto& shader_desc = *static_cast<const reshade::api::shader_desc*>(vertex_shader->data);
            const auto patched_shader = ffxi_motion::PatchVertexShader(
                {static_cast<const uint8_t*>(shader_desc.code), shader_desc.code_size});
            refusal = patched_shader.refusal;
            if (refusal == nullptr) {
              candidate.position_source = patched_shader.position_source;
            }
          }
        }
        renodx::utils::log::i(std::format(
            "ffxi_motion: Scenery with vertex shader {:#010x} and pixel shader {:#010x}: {}.",
            candidate.vertex_shader_hash, candidate.pixel_shader_hash,
            (refusal == nullptr ? "checked for movement" : refusal)));
        found_scenery = motion.scenery_pipelines.emplace(pipeline_info->pipeline.handle, candidate).first;
      }
      if (!found_scenery->second.position_source.has_value()) return false;
      scenery_pipeline = &found_scenery->second;
    }

    const auto make_pixel_matrix = [&viewport](std::span<const ffxi_motion::Matrix> matrices) {
      // From clip space to pixels. z becomes w - z, which keeps its precision far away.
      std::array<double, 16u> transform = {
          0.5 * viewport.width, 0., 0., 0.,
          0., -0.5 * viewport.height, 0., 0.,
          0., 0., -1., 1.,
          0., 0., 0., 1.,
      };
      for (size_t matrix_count = matrices.size(); matrix_count != 0u; --matrix_count) {
        const auto& right = matrices[matrix_count - 1u];
        const auto left = transform;
        for (uint32_t i = 0u; i < 16u; ++i) {
          const uint32_t column = i % 4u;
          const uint32_t row = i - column;
          transform[i] = (left[row] * right[column]) + (left[row + 1u] * right[column + 4u])
                         + (left[row + 2u] * right[column + 8u]) + (left[row + 3u] * right[column + 12u]);
        }
      }
      ffxi_motion::Matrix result;
      std::ranges::transform(transform, result.begin(), [](double value) { return static_cast<float>(value); });
      return result;
    };

    const ffxi_motion::SceneryRecord* previous_scenery = nullptr;
    if (is_scenery) {
      auto& current = motion.current;
      const auto& previous = motion.previous;
      if (current.scenery.size() >= ffxi_motion::MAX_MOTION_DRAWS) return false;
      ffxi_motion::SceneryRecord record = {
          .key = {
              .draw = {
                  .vertex_shader_hash = scenery_pipeline->vertex_shader_hash,
                  .pixel_shader_hash = scenery_pipeline->pixel_shader_hash,
                  // The vertices identify scenery well enough, and finding the texture costs time.
                  .texture = 0u,
                  .index_count = draw.count,
                  .first_index = draw.first,
              },
              .buffer = list.vertex_buffer.handle,
              .buffer_offset = list.vertex_buffer_offset,
          },
      };
      if (scenery_pipeline->position_source == ffxi_motion::PositionSource::PROGRAMMABLE) {
        constexpr std::array FIRST_ROWS = {0u};
        std::array<ffxi_motion::Matrix, 1u> matrices = {};
        const auto constants =
            renodx::utils::state::CopyBoundConstantBuffer(cmd_list, reshade::api::shader_stage::vertex, 4u, 2u);
        if (!ReadVertexConstants(constants, FIRST_ROWS, &motion.buffers, matrices)) return false;
        record.matrix = make_pixel_matrix(matrices);
      } else {
        const uint32_t copy_count = ++current.scenery_copies[record.key];
        const auto found_copies = previous.scenery_copies.find(record.key);
        if (copy_count > ffxi_motion::MAX_SCENERY_COPIES
            || (found_copies != previous.scenery_copies.end()
                && found_copies->second > ffxi_motion::MAX_SCENERY_COPIES)) {
          return false;
        }
        constexpr std::array FIRST_ROWS = {WORLD_FIRST_ROW, VIEW_FIRST_ROW, PROJECTION_FIRST_ROW};
        std::array<ffxi_motion::Matrix, 3u> matrices = {};
        const auto constants =
            renodx::utils::state::CopyBoundConstantBuffer(cmd_list, reshade::api::shader_stage::vertex, 0u, 0u);
        if (!ReadVertexConstants(constants, FIRST_ROWS, &motion.buffers, matrices)) return false;
        record.matrix = make_pixel_matrix(matrices);
      }
      if (!std::ranges::all_of(record.matrix, [](float value) { return std::isfinite(value); })) return false;
      ++motion.timing.scenery_draws;
      current.viewport_width = viewport.width;
      current.viewport_height = viewport.height;
      current.scenery.push_back(record);

      // Nearly all scenery stands still and stops here.
      if (!previous.has_moving_scenery) return false;
      const auto found_chain = previous.scenery_chains.find(record.key);
      if (found_chain == previous.scenery_chains.end()) return false;
      // The camera can still be unknown here, so identical objects are told apart by their origins on screen.
      double nearest_distance = std::numeric_limits<double>::infinity();
      double other_distance = nearest_distance;
      for (uint32_t i = found_chain->second; i != ffxi_motion::NO_RECORD; i = previous.scenery[i].next_record) {
        const auto& candidate = previous.scenery[i];
        // The same object drawn twice has equal matrices.
        if (previous_scenery != nullptr && candidate.matrix == previous_scenery->matrix) continue;
        const double x = double{candidate.matrix[3]} - record.matrix[3];
        const double y = double{candidate.matrix[7]} - record.matrix[7];
        const double w = double{candidate.matrix[15]} - record.matrix[15];
        // Pixels to about world units.
        const double scaled_x = x / viewport.width;
        const double scaled_y = y / viewport.height;
        const double distance = (scaled_x * scaled_x) + (scaled_y * scaled_y) + (w * w);
        if (distance < nearest_distance) {
          other_distance = nearest_distance;
          nearest_distance = distance;
          previous_scenery = &candidate;
        } else {
          other_distance = std::min(other_distance, distance);
        }
      }
      if (previous_scenery == nullptr || previous_scenery->moving_frames == 0u) return false;
      ++motion.timing.scenery_moving;
      // These are squares, so another object must be at least four times as far away.
      if (nearest_distance * 16. > other_distance
          || motion.changed_buffers.contains(list.vertex_buffer.handle)
          || motion.previously_changed_buffers.contains(list.vertex_buffer.handle)) {
        ++motion.timing.scenery_unsure;
        return false;
      }
    }

    auto found_pipeline = motion.pipelines.find(pipeline_info->pipeline.handle);
    if (found_pipeline == motion.pipelines.end()) {
      found_pipeline = motion.pipelines
                           .emplace(pipeline_info->pipeline.handle,
                                    ffxi_motion::CreateMotionPipeline(split_state.device, *pipeline_info))
                           .first;
    }
    const auto& motion_pipeline = found_pipeline->second;
    if (motion_pipeline.pipeline.handle == 0u) return false;

    const auto texture_view = renodx::utils::state::GetBoundResourceView(
        cmd_list, reshade::api::shader_stage::pixel, reshade::api::descriptor_type::shader_resource_view, 0u);
    const ffxi_motion::DrawKey key = {
        .vertex_shader_hash = motion_pipeline.vertex_shader_hash,
        .pixel_shader_hash = motion_pipeline.pixel_shader_hash,
        .texture = renodx::utils::resource::GetResourceFromView(split_state.device, texture_view).handle,
        .index_count = draw.count,
        .first_index = draw.first,
    };

    const auto bind_patched_draw = [&](const std::array<ffxi_motion::Matrix, 2u>& matrices,
                                       const D3D12_VERTEX_BUFFER_VIEW& previous_positions) -> bool {
      if (motion.draw_count >= ffxi_motion::MAX_MOTION_DRAWS) return false;

      const auto motion_rtv = session->motion_rtv_heap->GetCPUDescriptorHandleForHeapStart();
      if (motion.draw_count == 0u) {
        if (!std::exchange(session->is_motion_target_open, true)) {
          const auto barrier = ffxi_helper_bridge::MakeTransition(
              session->motion_texture.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_RENDER_TARGET);
          native_list->ResourceBarrier(1u, &barrier);
        }
        constexpr std::array<float, 4u> NO_MOTION = {};
        native_list->ClearRenderTargetView(motion_rtv, NO_MOTION.data(), 0u, nullptr);
      }
      if (!list.is_motion_target_bound) {
        const std::array<D3D12_CPU_DESCRIPTOR_HANDLE, 2u> rtvs = {{
            {.ptr = static_cast<SIZE_T>(list.rtv.handle)},
            motion_rtv,
        }};
        const D3D12_CPU_DESCRIPTOR_HANDLE dsv = {.ptr = static_cast<SIZE_T>(list.dsv.handle)};
        native_list->OMSetRenderTargets(static_cast<UINT>(rtvs.size()), rtvs.data(), FALSE, &dsv);
      }

      const uint32_t constants_offset = ((motion.segment_index * ffxi_motion::MAX_MOTION_DRAWS) + motion.draw_count)
                                        * ffxi_motion::DRAW_CONSTANTS_SIZE;
      static_assert(sizeof(matrices) == ffxi_motion::DRAW_CONSTANTS_SIZE);
      std::memcpy(motion.matrix_data + constants_offset, matrices.data(), sizeof(matrices));
      static_assert(ffxi_motion::MOTION_MATRIX_SLOT == ffxi_motion::PREVIOUS_POSITION_SLOT + 1u);
      const std::array<D3D12_VERTEX_BUFFER_VIEW, 2u> vertex_buffers = {{
          previous_positions,
          {
              .BufferLocation = motion.matrix_ring->GetGPUVirtualAddress() + constants_offset,
              .SizeInBytes = ffxi_motion::DRAW_CONSTANTS_SIZE,
              .StrideInBytes = ffxi_motion::DRAW_CONSTANTS_SIZE,
          },
      }};
      native_list->IASetVertexBuffers(ffxi_motion::PREVIOUS_POSITION_SLOT, static_cast<UINT>(vertex_buffers.size()),
                                      vertex_buffers.data());
      if (list.motion_pipeline != motion_pipeline.pipeline) {
        native_list->SetPipelineState(
            reinterpret_cast<ID3D12PipelineState*>(static_cast<uintptr_t>(motion_pipeline.pipeline.handle)));
      }
      list.motion_pipeline = motion_pipeline.pipeline;
      list.is_motion_target_bound = true;
      list.read_vertices = motion.previous_vertices.Get();
      list.uses_helper_objects = true;
      ++motion.draw_count;
      ++motion.timing.patched;
      return true;
    };

    if (is_scenery) {
      if (motion_pipeline.keeps_background) return false;
      auto* buffer = reinterpret_cast<ID3D12Resource*>(static_cast<uintptr_t>(list.vertex_buffer.handle));
      const bool is_patched = bind_patched_draw(
          {motion.current.scenery.back().matrix, previous_scenery->matrix},
          {
              .BufferLocation = buffer->GetGPUVirtualAddress() + list.vertex_buffer_offset,
              .SizeInBytes = static_cast<UINT>(
                  std::min<uint64_t>(vertex_buffer_size - list.vertex_buffer_offset, UINT32_MAX)),
              .StrideInBytes = list.vertex_stride,
          });
      motion.timing.scenery_patched += (is_patched ? 1u : 0u);
      return is_patched;
    }

    ffxi_motion::DrawRecord record;
    if (motion_pipeline.position_source == ffxi_motion::PositionSource::FIXED_FUNCTION) {
      // Animated models nearly always share their matrices, and checking for a change costs less than reading them all.
      const auto constants =
          renodx::utils::state::CopyBoundConstantBuffer(cmd_list, reshade::api::shader_stage::vertex, 0u, 0u);
      if (!constants.has_value() || constants->buffer.handle == 0u) return false;
      auto& cached = motion.cached_matrices;
      if (cached.buffer != constants->buffer.handle || cached.offset != constants->offset) {
        // Both are 64-byte aligned, and hold the last three rows of the matrix and a row that belongs to something else.
        constexpr std::array CHECK_ROWS = {WORLD_FIRST_ROW + 1u, VIEW_FIRST_ROW + 1u};
        std::array<ffxi_motion::Matrix, 2u> check_rows = {};
        if (!ReadVertexConstants(constants, CHECK_ROWS, &motion.buffers, check_rows)) return false;
        for (auto& rows : check_rows) {
          std::fill(rows.begin() + 12u, rows.end(), 0.f);
        }
        if (cached.buffer == 0u || cached.check_rows != check_rows) {
          cached.buffer = 0u;
          constexpr std::array FIRST_ROWS = {WORLD_FIRST_ROW, VIEW_FIRST_ROW, PROJECTION_FIRST_ROW};
          if (!ReadVertexConstants(constants, FIRST_ROWS, &motion.buffers, cached.matrices)) return false;
          cached.check_rows = check_rows;
          cached.viewport_width = 0.f;
        }
        cached.buffer = constants->buffer.handle;
        cached.offset = constants->offset;
      }
      if (cached.viewport_width != viewport.width || cached.viewport_height != viewport.height) {
        cached.pixel_matrix = make_pixel_matrix(cached.matrices);
        cached.viewport_width = viewport.width;
        cached.viewport_height = viewport.height;
      }
      record.matrix = cached.pixel_matrix;
    } else {
      constexpr std::array FIRST_ROWS = {0u};
      const auto constants =
          renodx::utils::state::CopyBoundConstantBuffer(cmd_list, reshade::api::shader_stage::vertex, 4u, 2u);
      std::array<ffxi_motion::Matrix, 1u> matrices = {};
      if (!ReadVertexConstants(constants, FIRST_ROWS, &motion.buffers, matrices)) return false;
      record.matrix = make_pixel_matrix(matrices);
    }
    if (!std::ranges::all_of(record.matrix, [](float value) { return std::isfinite(value); })) return false;
    ++motion.timing.draws;

    record.vertex_offset = list.vertex_buffer_offset;
    record.vertex_copy.StrideInBytes = list.vertex_stride;
    const ffxi_motion::IndexRange index_range = {
        .offset = list.index_buffer_offset + (draw.first * uint64_t{sizeof(uint16_t)}),
        .index_count = draw.count,
    };
    const ffxi_motion::IndexRangeInfo* range_info = nullptr;
    if (const auto found_ranges = motion.vertex_counts.find(list.index_buffer.handle);
        found_ranges != motion.vertex_counts.end()) {
      const auto found_range = found_ranges->second.find(index_range);
      if (found_range != found_ranges->second.end()) {
        range_info = &found_range->second;
        record.vertex_count = range_info->vertex_count;
      }
    }
    if (record.vertex_count == 0u) {
      ++motion.timing.uncounted;
      if (range_info == nullptr) {
        const uint64_t range_size = draw.count * uint64_t{sizeof(uint16_t)};
        const auto* index_buffer = motion.buffers.Find(list.index_buffer.handle);
        if (index_buffer != nullptr && !index_buffer->is_cpu_visible && range_size <= ffxi_motion::INDEX_READ_SIZE
            && index_range.offset + range_size <= index_buffer->size) {
          auto& ranges = motion.vertex_counts[list.index_buffer.handle];
          if (ranges.size() >= ffxi_motion::MAX_VERTEX_COUNTS) {
            ranges.clear();
          }
          ranges.emplace(index_range, ffxi_motion::IndexRangeInfo{.first_frame = motion.frame_index});
        }
      } else if (range_info->first_frame != motion.frame_index && motion.index_fence_value == 0u
                 && (motion.index_requests.empty() || motion.index_request_list == cmd_list)) {
        // The read runs before this list, so the indices must be from an earlier frame.
        motion.index_request_list = cmd_list;
        motion.index_requests.push_back({.buffer = list.index_buffer.handle, .range = index_range});
      }
      record.vertex_count = ffxi_motion::ASSUMED_VERTEX_COUNT;
    }
    auto& copies = motion.pending_copies;
    ffxi_motion::VertexInterval interval = {
        .buffer = reinterpret_cast<ID3D12Resource*>(static_cast<uintptr_t>(list.vertex_buffer.handle)),
        .begin = record.vertex_offset,
        .end = std::min(record.vertex_offset + (uint64_t{record.vertex_count} * list.vertex_stride),
                        vertex_buffer_size),
    };
    // The run of intervals that overlap or touch the new one. Their ends are sorted like their begins.
    const auto first_joined = std::ranges::lower_bound(
        copies, std::tuple(interval.buffer, interval.begin), {}, [](const ffxi_motion::VertexInterval& candidate) {
          return std::tuple(candidate.buffer, candidate.end);
        });
    auto last_joined = first_joined;
    uint64_t pending_size = motion.pending_size;
    for (; last_joined != copies.end() && last_joined->buffer == interval.buffer
           && last_joined->begin <= interval.end;
         ++last_joined) {
      pending_size -= ffxi_motion::AlignCopySize(last_joined->end - last_joined->begin);
      interval.begin = std::min(interval.begin, last_joined->begin);
      interval.end = std::max(interval.end, last_joined->end);
    }
    pending_size += ffxi_motion::AlignCopySize(interval.end - interval.begin);
    if (motion.copied_size + pending_size > ffxi_motion::VERTEX_COPY_SIZE) {
      ++motion.timing.clipped;
      if (!std::exchange(motion.has_logged_copy_limit, true)) {
        renodx::utils::log::w("ffxi_motion: Too many vertices in one frame. Some models only have camera motion.");
      }
    } else {
      record.vertex_buffer = interval.buffer;
      motion.pending_list = cmd_list;
      motion.pending_size = pending_size;
      if (first_joined == last_joined) {
        copies.insert(first_joined, interval);
      } else {
        // Moves nothing when only one interval is joined, as for most draws.
        *first_joined = interval;
        copies.erase(first_joined + 1, last_joined);
      }
    }
    // Also without a copy, or later draws of the same key pair with the wrong one.
    const auto record_index = static_cast<uint32_t>(motion.current.records.size());
    motion.current.records.push_back(record);
    const auto [found_sequence, is_first_draw] = motion.current.sequences.try_emplace(
        key, ffxi_motion::DrawSequence{record_index, record_index, ffxi_motion::NO_RECORD});
    auto& sequence = found_sequence->second;
    if (is_first_draw) {
      const auto found_previous = motion.previous.sequences.find(key);
      if (found_previous != motion.previous.sequences.end()) {
        sequence.next_previous_record = found_previous->second.first_record;
      }
    } else {
      motion.current.records[sequence.last_record].next_record = record_index;
      sequence.last_record = record_index;
    }
    if (sequence.next_previous_record == ffxi_motion::NO_RECORD) return false;
    const auto& previous_record = motion.previous.records[sequence.next_previous_record];
    sequence.next_previous_record = previous_record.next_record;
    // A smaller previous slice does not have all vertices, and missing ones read as 0.
    if (previous_record.vertex_copy.BufferLocation == 0u
        || previous_record.vertex_count < record.vertex_count) {
      return false;
    }
    ++motion.timing.matched;
    return bind_patched_draw({record.matrix, previous_record.matrix}, previous_record.vertex_copy);
  };
  const auto restore_game_state = [&] {
    if (std::exchange(list.is_motion_target_bound, false)) {
      const D3D12_CPU_DESCRIPTOR_HANDLE rtv = {.ptr = static_cast<SIZE_T>(list.rtv.handle)};
      const D3D12_CPU_DESCRIPTOR_HANDLE dsv = {.ptr = static_cast<SIZE_T>(list.dsv.handle)};
      native_list->OMSetRenderTargets(1u, &rtv, FALSE, &dsv);
    }
    if (std::exchange(list.motion_pipeline, {0u}).handle != 0u && pipeline_info != nullptr) {
      native_list->SetPipelineState(
          reinterpret_cast<ID3D12PipelineState*>(static_cast<uintptr_t>(pipeline_info->pipeline.handle)));
    }
  };
  if (!bind_motion_state()) {
    restore_game_state();
  }
  motion.frame_cpu_ms +=
      std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - cpu_start).count();
}

// The pipeline that mods::shader must use in place of its own replacement, or 0.
static reshade::api::pipeline GetMotionPipeline(reshade::api::command_list* cmd_list) {
  if (split_state.object_motion_status.load(std::memory_order_relaxed) == ObjectMotionStatus::OFF) return {0u};
  const std::unique_lock lock(split_state.mutex);
  const auto found = split_state.lists.find(cmd_list);
  return (found == split_state.lists.end() ? reshade::api::pipeline{0u} : found->second.motion_pipeline);
}

static bool OnDraw(reshade::api::command_list* cmd_list,
                   uint32_t vertex_count,
                   uint32_t instance_count,
                   uint32_t first_vertex,
                   uint32_t first_instance) {
  CaptureCamera(cmd_list);
  const DrawCall draw = {
      .count = vertex_count,
      .instance_count = instance_count,
      .first = first_vertex,
      .vertex_offset = 0,
      .first_instance = first_instance,
      .is_indexed = false,
  };
  UpdateDrawJitter(cmd_list, draw);
  UpdateObjectMotion(cmd_list, draw);
  CheckLateSceneDraw(cmd_list, vertex_count, false);
  return false;
}

static bool OnDrawIndexed(reshade::api::command_list* cmd_list,
                          uint32_t index_count,
                          uint32_t instance_count,
                          uint32_t first_index,
                          int32_t vertex_offset,
                          uint32_t first_instance) {
  CaptureCamera(cmd_list);
  const DrawCall draw = {
      .count = index_count,
      .instance_count = instance_count,
      .first = first_index,
      .vertex_offset = vertex_offset,
      .first_instance = first_instance,
      .is_indexed = true,
  };
  UpdateDrawJitter(cmd_list, draw);
  UpdateObjectMotion(cmd_list, draw);
  CheckLateSceneDraw(cmd_list, index_count, true);
  return false;
}

// Call on every present. Stops the helper when anti-aliasing is off or its method changed, and releases its objects
// once the GPU is done.
static void UpdateHelperRoundTrip(ffxi_helper::AntiAliasingMethod method,
                                  bool use_object_motion,
                                  bool use_anti_aliasing,
                                  ffxi_helper::DlssPreset dlss_preset) {
  const std::unique_lock lock(split_state.mutex);
  const bool is_enabled = method != ffxi_helper::AntiAliasingMethod::OFF;
  // The next frames start a new helper for a new method.
  const bool must_stop = !is_enabled || method != split_state.anti_aliasing_method;
  split_state.anti_aliasing_method = method;
  split_state.dlss_preset = dlss_preset;
  if (must_stop) {
    split_state.scene_buffer_handle.store(0u, std::memory_order_relaxed);
    split_state.logged_skip_reasons &=
        ~(SKIP_REASON_UNSUPPORTED_SCENE_BUFFER | SKIP_REASON_UNKNOWN_SCENE_BUFFER_STATE
          | SKIP_REASON_UNSUPPORTED_DEPTH_BUFFER | SKIP_REASON_UNKNOWN_DEPTH_BUFFER_STATE
          | WARNING_DEPTH_BUFFER_CLEARED_AGAIN | WARNING_ANTI_ALIASING_UNAVAILABLE
          | SKIP_REASON_SCENE_TEXT_SPLIT);
    split_state.logged_late_draws.clear();
    ffxi_helper_bridge::Stop(ffxi_helper_bridge::SessionStatus::STOPPED);
  }
  ResetFrameInputs(&split_state);
  split_state.text_split_status.store(TextSplitStatus::WAITING, std::memory_order_relaxed);
  if (must_stop || !split_state.has_submitted_since_present) {
    split_state.jitter = {};
  }
  bool has_jittered_viewports = false;
  for (auto& [cmd_list, list] : split_state.lists) {
    has_jittered_viewports |= list.has_jittered_viewports;
    // Render target changes are no longer tracked without a Scene Buffer.
    if (must_stop) {
      list.is_scene_buffer_bound = false;
      list.character_image = {0u};
      list.can_jitter = false;
    }
  }
  split_state.may_have_jittered_viewports.store(has_jittered_viewports, std::memory_order_relaxed);

  auto* session = ffxi_helper_bridge::bridge_state.session;
  auto* motion = (split_state.resources != nullptr ? split_state.resources->object_motion : nullptr);
  if (motion != nullptr) {
    if (motion->draw_count != 0u) {
      const HRESULT result = SignalRetireFence(&split_state);
      if (FAILED(result)) {
        DisableSession(&split_state, "Fence signal", result);
      }
      motion->segment_fence_values[motion->segment_index] = split_state.resources->last_fence_value;
      motion->segment_index = (motion->segment_index + 1u) % ffxi_motion::MATRIX_RING_SEGMENTS;
      motion->draw_count = 0u;
    }
    if (split_state.has_submitted_since_present && motion->current.has_camera) {
      // Finds the scenery that moved since the last frame. The next frame gives it its own motion.
      const auto scenery_start = std::chrono::steady_clock::now();
      auto& current = motion->current;
      const auto& previous = motion->previous;
      // From pixels to view space. The Z row is left out, because it is nearly the same as the W row.
      constexpr std::array<uint32_t, 3u> ROWS = {0u, 4u, 12u};
      const std::array<double, 3u> scales = {
          2. / (double{current.viewport_width} * current.projection[0]),
          -2. / (double{current.viewport_height} * current.projection[5]),
          -1.,
      };
      for (uint32_t index = 0u; index < current.scenery.size(); ++index) {
        auto& record = current.scenery[index];
        std::array<double, 12u> view_rows;
        for (uint32_t i = 0u; i < 12u; ++i) {
          const uint32_t row = i / 4u;
          const uint32_t column = i % 4u;
          view_rows[i] = (record.matrix[ROWS[row] + column] * scales[row]) - (column == 3u ? current.view[i] : 0.f);
        }
        // The camera's rotation is undone by its transpose.
        for (uint32_t i = 0u; i < 12u; ++i) {
          const uint32_t row = i / 4u;
          const uint32_t column = i % 4u;
          record.world[i] = (current.view[row] * view_rows[column]) + (current.view[row + 4u] * view_rows[column + 4u])
                            + (current.view[row + 8u] * view_rows[column + 8u]);
        }

        const auto found_chain = previous.scenery_chains.find(record.key);
        if (found_chain != previous.scenery_chains.end()) {
          double nearest_distance = ffxi_motion::MAX_SCENERY_MOVE * ffxi_motion::MAX_SCENERY_MOVE;
          for (uint32_t i = found_chain->second; i != ffxi_motion::NO_RECORD; i = previous.scenery[i].next_record) {
            const auto& candidate = previous.scenery[i];
            double turn = 0.;
            double distance = 0.;
            for (uint32_t j = 0u; j < 12u; ++j) {
              const double difference = std::abs(record.world[j] - candidate.world[j]);
              if (j % 4u == 3u) {
                distance += difference * difference;
              } else {
                turn = std::max(turn, difference);
              }
            }
            if (turn <= ffxi_motion::MAX_STILL_TURN
                && distance <= ffxi_motion::MAX_STILL_MOVE * ffxi_motion::MAX_STILL_MOVE) {
              record.moving_frames = candidate.moving_frames - (candidate.moving_frames != 0u ? 1u : 0u);
              break;
            }
            if (distance <= nearest_distance) {
              nearest_distance = distance;
              record.moving_frames = ffxi_motion::MOVING_FRAME_COUNT;
            }
          }
        }
        current.has_moving_scenery |= record.moving_frames != 0u;
        const auto [chain, is_first] = current.scenery_chains.try_emplace(record.key, index);
        if (!is_first) {
          record.next_record = std::exchange(chain->second, index);
        }
      }
      motion->frame_cpu_ms +=
          std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - scenery_start).count();
    }
    motion->cached_matrices.buffer = 0u;
    motion->buffers.Clear();
    motion->previous.Clear();
    if (split_state.has_submitted_since_present) {
      std::swap(motion->current, motion->previous);
      std::swap(motion->current_vertices, motion->previous_vertices);
    } else {
      motion->current.Clear();
    }
    motion->copied_size = 0u;
    motion->DropPendingCopies();
    motion->index_requests.clear();
    std::swap(motion->changed_buffers, motion->previously_changed_buffers);
    motion->changed_buffers.clear();
    ++motion->frame_index;
    ++motion->timing.frames;
    motion->timing.cpu_total_ms += motion->frame_cpu_ms;
    motion->timing.cpu_max_ms = std::max(motion->timing.cpu_max_ms, motion->frame_cpu_ms);
    if (motion->frame_cpu_ms > 0.) {
      split_state.performance.Add(ffxi_performance::TIMER_OBJECT_MOTION, motion->frame_cpu_ms);
    }
    motion->frame_cpu_ms = 0.;
  }
  auto& performance = split_state.performance;
  const bool was_measuring = std::exchange(performance.is_measuring, std::exchange(performance.is_drawn, false));
  ffxi_performance::is_timing_draws.store(performance.is_measuring, std::memory_order_relaxed);
  if (performance.is_measuring) {
    const auto now = std::chrono::steady_clock::now();
    const uint64_t now_ticks = __rdtsc();
    if (!was_measuring) {
      ++performance.measurement_id;
      performance.window = {};
      performance.shown = {};
      performance.window_start = now;
      for (auto& ticks : ffxi_performance::draw_callback_ticks) {
        ticks.store(0u, std::memory_order_relaxed);
      }
      if (session != nullptr) {
        session->last_timed_frame_value = static_cast<uint32_t>(session->last_frame_value);
      }
    } else {
      const double frame_ms = std::chrono::duration<double, std::milli>(now - performance.last_present).count();
      performance.Add(ffxi_performance::TIMER_FRAME, frame_ms);
      const double ms_per_tick = frame_ms / static_cast<double>(now_ticks - performance.last_present_ticks);
      for (uint32_t i = 0u; i < ffxi_performance::DRAW_CALLBACK_COUNT; ++i) {
        const uint32_t ticks = ffxi_performance::draw_callback_ticks[i].exchange(0u, std::memory_order_relaxed);
        performance.Add(static_cast<ffxi_performance::TimerId>(ffxi_performance::TIMER_SCENE_DRAWS + i),
                        ticks * ms_per_tick);
      }
      if (session != nullptr) {
        // A sample that the helper is writing right now is skipped.
        const auto& timing = *session->timing;
        const uint32_t sequence = timing.sequence.load(std::memory_order_acquire);
        const uint32_t frame_value = timing.frame_value.load(std::memory_order_relaxed);
        const uint32_t motion_vectors_ns = timing.motion_vectors_ns.load(std::memory_order_relaxed);
        const uint32_t upscaler_ns = timing.upscaler_ns.load(std::memory_order_relaxed);
        const uint32_t color_conversion_ns = timing.color_conversion_ns.load(std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_acquire);
        if (sequence % 2u == 0u && sequence == timing.sequence.load(std::memory_order_relaxed)
            && frame_value > session->last_timed_frame_value) {
          session->last_timed_frame_value = frame_value;
          performance.Add(ffxi_performance::TIMER_MOTION_VECTORS, motion_vectors_ns * 1e-6);
          performance.Add(ffxi_performance::TIMER_UPSCALER, upscaler_ns * 1e-6);
          performance.Add(ffxi_performance::TIMER_COLOR_CONVERSION, color_conversion_ns * 1e-6);
        }
      }
      if (now - performance.window_start >= ffxi_performance::DISPLAY_INTERVAL) {
        performance.shown = std::exchange(performance.window, {});
        const auto& shown = performance.shown;
        // The three parts always have the same count.
        if (shown[ffxi_performance::TIMER_ANTI_ALIASING].count != 0u
            && shown[ffxi_performance::TIMER_UPSCALER].count != 0u) {
          const double rest_ms = shown[ffxi_performance::TIMER_ANTI_ALIASING].GetAverage()
                                 - shown[ffxi_performance::TIMER_UPSCALER].GetAverage()
                                 - shown[ffxi_performance::TIMER_MOTION_VECTORS].GetAverage()
                                 - shown[ffxi_performance::TIMER_COLOR_CONVERSION].GetAverage();
          performance.shown[ffxi_performance::TIMER_COPIES_AND_WAITING] = {.count = 1u, .total_ms = std::max(rest_ms, 0.)};
        }
        performance.window_start = now;
      }
    }
    performance.last_present = now;
    performance.last_present_ticks = now_ticks;
  }
  const bool is_session_ready = session != nullptr && !session->stopping
                                && ffxi_helper_bridge::bridge_state.status == ffxi_helper_bridge::SessionStatus::READY;

  // A submitted frame also set can_jitter_next_frame, which is true only when the frame went through anti-aliasing.
  const bool is_anti_aliased_frame = split_state.has_submitted_since_present && split_state.can_jitter_next_frame;
  split_state.presents_since_anti_aliasing =
      (is_anti_aliased_frame
           ? 0u
           : std::min(split_state.presents_since_anti_aliasing + 1u, ANTI_ALIASING_ACTIVE_PRESENTS));
  const auto helper_status = ffxi_helper_bridge::bridge_state.status;
  auto new_anti_aliasing_status = AntiAliasingStatus::WAITING;
  if (!is_enabled || !use_anti_aliasing) {
    new_anti_aliasing_status = AntiAliasingStatus::OFF;
  } else if (split_state.disabled || !renodx::utils::state::use_snapshot) {
    new_anti_aliasing_status = AntiAliasingStatus::RESTART_REQUIRED;
  } else if (helper_status == ffxi_helper_bridge::SessionStatus::FAILED) {
    new_anti_aliasing_status = AntiAliasingStatus::HELPER_FAILED;
  } else if (helper_status == ffxi_helper_bridge::SessionStatus::STARTING) {
    new_anti_aliasing_status = AntiAliasingStatus::STARTING;
  } else if (is_session_ready && !session->has_anti_aliasing) {
    new_anti_aliasing_status = AntiAliasingStatus::DLAA_UNAVAILABLE;
    if (method == ffxi_helper::AntiAliasingMethod::FSR_3) {
      new_anti_aliasing_status = AntiAliasingStatus::FSR_3_UNAVAILABLE;
    } else if (method == ffxi_helper::AntiAliasingMethod::FSR_4) {
      new_anti_aliasing_status = AntiAliasingStatus::FSR_4_UNAVAILABLE;
    }
  } else if (is_session_ready && split_state.presents_since_anti_aliasing < ANTI_ALIASING_ACTIVE_PRESENTS) {
    new_anti_aliasing_status = AntiAliasingStatus::ACTIVE;
  }
  anti_aliasing_status.store(new_anti_aliasing_status, std::memory_order_relaxed);

  const bool is_motion_mode =
      split_state.helper_mode == ffxi_helper::HelperMode::DEBUG_MOTION
      || (split_state.helper_mode == ffxi_helper::HelperMode::ANTI_ALIASING && is_session_ready
          && session->has_anti_aliasing);
  bool can_record_motion = is_enabled && use_object_motion && !split_state.disabled
                           && split_state.has_submitted_since_present && is_session_ready && is_motion_mode;
  if (can_record_motion && motion == nullptr) {
    motion = new ffxi_motion::ObjectMotion();
    const D3D12_HEAP_PROPERTIES upload_heap = {.Type = D3D12_HEAP_TYPE_UPLOAD};
    D3D12_RESOURCE_DESC buffer_desc = {
        .Dimension = D3D12_RESOURCE_DIMENSION_BUFFER,
        .Width = ffxi_motion::MATRIX_RING_SEGMENTS * ffxi_motion::MAX_MOTION_DRAWS * ffxi_motion::DRAW_CONSTANTS_SIZE,
        .Height = 1u,
        .DepthOrArraySize = 1u,
        .MipLevels = 1u,
        .Format = DXGI_FORMAT_UNKNOWN,
        .SampleDesc = {.Count = 1u},
        .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR,
    };
    auto* native_device = reinterpret_cast<ID3D12Device*>(static_cast<uintptr_t>(split_state.device->get_native()));
    HRESULT result = native_device->CreateCommittedResource(
        &upload_heap, D3D12_HEAP_FLAG_NONE, &buffer_desc, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
        IID_PPV_ARGS(&motion->matrix_ring));
    if (SUCCEEDED(result)) {
      const D3D12_RANGE read_range = {};
      result = motion->matrix_ring->Map(0u, &read_range, reinterpret_cast<void**>(&motion->matrix_data));
    }
    const D3D12_HEAP_PROPERTIES default_heap = {.Type = D3D12_HEAP_TYPE_DEFAULT};
    buffer_desc.Width = ffxi_motion::VERTEX_COPY_SIZE;
    for (auto** vertices : {motion->current_vertices.GetAddressOf(), motion->previous_vertices.GetAddressOf()}) {
      if (FAILED(result)) break;
      result = native_device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &buffer_desc,
                                                      D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(vertices));
    }
    if (SUCCEEDED(result)) {
      result = native_device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,
                                                     IID_PPV_ARGS(&motion->index_allocator));
    }
    if (SUCCEEDED(result)) {
      result = native_device->CreateCommandList(0u, D3D12_COMMAND_LIST_TYPE_DIRECT, motion->index_allocator.Get(),
                                                nullptr, IID_PPV_ARGS(&motion->index_list));
    }
    if (SUCCEEDED(result)) {
      result = motion->index_list->Close();
    }
    if (SUCCEEDED(result)) {
      const D3D12_HEAP_PROPERTIES readback_heap = {.Type = D3D12_HEAP_TYPE_READBACK};
      buffer_desc.Width = ffxi_motion::INDEX_READ_SIZE;
      result = native_device->CreateCommittedResource(&readback_heap, D3D12_HEAP_FLAG_NONE, &buffer_desc,
                                                      D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                      IID_PPV_ARGS(&motion->index_readback));
    }
    if (SUCCEEDED(result)) {
      void* index_data = nullptr;
      result = motion->index_readback->Map(0u, nullptr, &index_data);
      motion->index_data = static_cast<const uint8_t*>(index_data);
    }
    if (FAILED(result)) {
      delete motion;
      DisableSession(&split_state, "Motion buffer creation", result);
      can_record_motion = false;
    } else {
      split_state.resources->object_motion = motion;
      split_state.has_vertex_counts.store(true, std::memory_order_relaxed);
    }
  }
  // The GPU can still be reading the next segment.
  can_record_motion = can_record_motion
                      && split_state.resources->retire_fence->GetCompletedValue()
                             >= motion->segment_fence_values[motion->segment_index];
  const bool was_motion_off =
      (split_state.object_motion_status.load(std::memory_order_relaxed) == ObjectMotionStatus::OFF);
  auto motion_status = (can_record_motion ? ObjectMotionStatus::RECORDING : ObjectMotionStatus::OFF);
  for (auto& [cmd_list, list] : split_state.lists) {
    if (!can_record_motion && (list.is_motion_target_bound || list.motion_pipeline.handle != 0u)) {
      motion_status = ObjectMotionStatus::RESTORING;
    }
    if (can_record_motion && was_motion_off) {
      // Binds were not tracked.
      list.vertex_buffer = {0u};
      list.vertex_buffer_offset = 0u;
      list.vertex_stride = 0u;
      list.index_buffer = {0u};
      list.index_buffer_offset = 0u;
      list.index_size = 0u;
    }
  }
  split_state.object_motion_status.store(motion_status, std::memory_order_relaxed);

  split_state.has_submitted_before_present = split_state.has_submitted_since_present;
  split_state.has_submitted_since_present = false;

  // After a split failure, only ReleaseQueue can tell when the GPU is done.
  if (session == nullptr || !session->stopping || split_state.disabled) return;
  if (!session->release_fence_value.has_value()) {
    for (const auto& [cmd_list, list] : split_state.lists) {
      if (list.uses_helper_objects) return;
    }
    // A list without an active slot was submitted without a signal after it.
    const HRESULT result = SignalRetireFence(&split_state);
    if (FAILED(result)) {
      DisableSession(&split_state, "Fence signal", result);
      return;
    }
    session->release_fence_value = split_state.resources->last_fence_value;
  }
  if (split_state.resources->retire_fence->GetCompletedValue() >= *session->release_fence_value
      && ffxi_helper_bridge::JoinWatchdog(0u)) {
    delete session;
    ffxi_helper_bridge::bridge_state.session = nullptr;
  }
}

// Call before the final blit draw, and in anti-aliasing mode before each scene text draw. Only the first text draw of a
// frame can split. Returns true when the list was split and its state restored. scene_buffer is the bound render target
// at scene text. At the blit it is the blit's source, or null when that is unknown.
static bool TrySplit(reshade::api::command_list* cmd_list,
                     SplitPoint point,
                     reshade::api::resource scene_buffer,
                     ffxi_helper::HelperMode mode) {
  auto* device = cmd_list->get_device();
  if (device->get_api() != reshade::api::device_api::d3d12) return false;

  std::unique_lock lock(split_state.mutex);
  const bool is_text_split = (point == SplitPoint::SCENE_TEXT);
  const auto text_split_status = split_state.text_split_status.load(std::memory_order_relaxed);
  const bool is_tracked_scene_buffer =
      scene_buffer.handle != 0u
      && scene_buffer.handle == split_state.scene_buffer_handle.load(std::memory_order_relaxed);
  if (is_text_split && (text_split_status != TextSplitStatus::WAITING || !is_tracked_scene_buffer)) return false;
  split_state.text_split_status.store(TextSplitStatus::CLOSED, std::memory_order_relaxed);

  const auto [jitter_x, jitter_y] = split_state.jitter;
  // Any return before the end of a blit split leaves the next frame without jitter. A text split that does not happen
  // must leave the jitter to the blit split.
  if (!is_text_split) {
    split_state.jitter = {};
  }
  if (split_state.disabled) return false;

  const auto start_next_jitter = [] {
    if (!split_state.can_jitter_next_frame) return;
    split_state.jitter = JITTER_PATTERN[split_state.next_jitter_phase];
    const uint32_t phase_count = (split_state.anti_aliasing_method == ffxi_helper::AntiAliasingMethod::DLAA
                                      ? JITTER_PHASE_COUNT
                                      : FSR_JITTER_PHASE_COUNT);
    split_state.next_jitter_phase = (split_state.next_jitter_phase + 1u) % phase_count;
  };
  if (!is_text_split && text_split_status == TextSplitStatus::DONE && is_tracked_scene_buffer) {
    // The scene already went through the helper. Only the next frame has to be prepared.
    ResetFrameInputs(&split_state);
    if (mode == ffxi_helper::HelperMode::ANTI_ALIASING) {
      start_next_jitter();
    }
    return false;
  }

  const auto skip_frame = [is_text_split](SkipReason reason, const char* message) {
    if (is_text_split) {
      LogOnce(&split_state, SKIP_REASON_SCENE_TEXT_SPLIT, "Scene text goes through anti-aliasing: ", message);
      return false;
    }
    ++split_state.timing.skips;
    LogOnce(&split_state, reason, "Skipped: ", message);
    return false;
  };

  if (is_text_split) {
    const auto& bridge = ffxi_helper_bridge::bridge_state;
    // The blit split starts the helper and reports why it is not ready.
    if (bridge.status != ffxi_helper_bridge::SessionStatus::READY || bridge.session == nullptr
        || !bridge.session->has_anti_aliasing) {
      return false;
    }
    if (split_state.scene_buffer_usage != reshade::api::resource_usage::render_target) {
      return skip_frame(SKIP_REASON_UNKNOWN_SCENE_BUFFER_STATE, "the Scene Buffer state is unknown.");
    }
  }

  if (split_state.queue == nullptr || split_state.device != device) {
    return skip_frame(SKIP_REASON_NO_QUEUE, "no direct queue is known for this device.");
  }
  const auto found_list = split_state.lists.find(cmd_list);
  if (found_list == split_state.lists.end()) {
    return skip_frame(SKIP_REASON_NO_LIST, "the command list is not tracked.");
  }
  auto& list = found_list->second;
  if (list.open_query_count != 0u) {
    return skip_frame(SKIP_REASON_OPEN_QUERY, "a query is open.");
  }
  if (list.render_pass_open) {
    return skip_frame(SKIP_REASON_OPEN_RENDER_PASS, "a render pass is open.");
  }
  const auto snapshot = renodx::utils::state::GetSnapshot(cmd_list);
  // Another addon can turn on the shared snapshots, but this addon's own events are added only at launch.
  if (!renodx::utils::state::use_snapshot || !snapshot.has_value()) {
    return skip_frame(SKIP_REASON_NO_SNAPSHOT,
                      "state tracking is off. Restart the game with Anti-Aliasing Method set.");
  }

  const auto get_root_layout = [cmd_list](renodx::utils::state::PipelineBindPoint bind_point,
                                          reshade::api::shader_stage stage) {
    const auto tables = renodx::utils::state::CopyBoundDescriptorTables(cmd_list, bind_point);
    if (tables.has_value() && tables->layout.handle != 0u) return tables->layout;
    const auto push_state = renodx::utils::state::CopyShaderStagePushState(cmd_list, stage);
    return (push_state.has_value() ? push_state->layout : reshade::api::pipeline_layout{0u});
  };
  const auto graphics_layout = get_root_layout(
      renodx::utils::state::PipelineBindPoint::GRAPHICS, reshade::api::shader_stage::pixel);
  const auto compute_layout = get_root_layout(
      renodx::utils::state::PipelineBindPoint::COMPUTE, reshade::api::shader_stage::compute);
  if (graphics_layout.handle == 0u) {
    return skip_frame(SKIP_REASON_NO_LAYOUT, "no graphics root signature is known.");
  }

  auto* native_device = reinterpret_cast<ID3D12Device*>(static_cast<uintptr_t>(device->get_native()));
  if (split_state.resources == nullptr) {
    split_state.resources = new SplitResources();
    auto& resources = *split_state.resources;

    HRESULT result = native_device->CreateFence(0u, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&resources.retire_fence));
    if (SUCCEEDED(result)) {
      resources.fence_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
      if (resources.fence_event == nullptr) {
        result = HRESULT_FROM_WIN32(GetLastError());
      }
    }
    for (auto& slot : resources.slots) {
      if (FAILED(result)) break;
      result = native_device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&slot.allocator));
    }
    if (FAILED(result)) {
      delete split_state.resources;
      split_state.resources = nullptr;
      DisableSession(&split_state, "Object creation", result);
      return false;
    }

    const D3D12_QUERY_HEAP_DESC query_heap_desc = {
        .Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP,
        .Count = ALLOCATOR_RING_SIZE * 2u,
    };
    const D3D12_HEAP_PROPERTIES readback_heap = {.Type = D3D12_HEAP_TYPE_READBACK};
    const D3D12_RESOURCE_DESC readback_desc = {
        .Dimension = D3D12_RESOURCE_DIMENSION_BUFFER,
        .Width = query_heap_desc.Count * sizeof(uint64_t),
        .Height = 1u,
        .DepthOrArraySize = 1u,
        .MipLevels = 1u,
        .Format = DXGI_FORMAT_UNKNOWN,
        .SampleDesc = {.Count = 1u},
        .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR,
    };
    if (split_state.timestamp_frequency == 0u
        || FAILED(native_device->CreateQueryHeap(&query_heap_desc, IID_PPV_ARGS(&resources.timestamp_heap)))
        || FAILED(native_device->CreateCommittedResource(
            &readback_heap, D3D12_HEAP_FLAG_NONE, &readback_desc, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
            IID_PPV_ARGS(&resources.timestamp_readback)))) {
      resources.timestamp_heap.Reset();
      renodx::utils::log::w("ffxi_split: GPU timing is unavailable.");
    }
  }
  auto& resources = *split_state.resources;

  uint32_t slot_index = resources.next_slot;
  for (uint32_t i = 0u; i < ALLOCATOR_RING_SIZE && resources.slots[slot_index].in_use_by_list; ++i) {
    slot_index = (slot_index + 1u) % ALLOCATOR_RING_SIZE;
  }
  auto& slot = resources.slots[slot_index];
  if (slot.in_use_by_list || !WaitForFence(resources, slot.retire_fence_value)) {
    return skip_frame(SKIP_REASON_ALLOCATORS_BUSY, "no command allocator is free.");
  }

  const uint32_t first_timestamp = slot_index * 2u;
  const uint64_t timestamp_offset = first_timestamp * sizeof(uint64_t);
  if (slot.has_timestamps) {
    slot.has_timestamps = false;
    const D3D12_RANGE read_range = {
        .Begin = static_cast<SIZE_T>(timestamp_offset),
        .End = static_cast<SIZE_T>(timestamp_offset + (2u * sizeof(uint64_t))),
    };
    void* data = nullptr;
    if (SUCCEEDED(resources.timestamp_readback->Map(0u, &read_range, &data))) {
      const auto* timestamps = static_cast<const uint64_t*>(data) + first_timestamp;
      if (timestamps[1] >= timestamps[0]) {
        const double gap_ms = static_cast<double>(timestamps[1] - timestamps[0]) * 1000.
                              / static_cast<double>(split_state.timestamp_frequency);
        ++split_state.timing.gpu_gaps;
        split_state.timing.gpu_gap_total_ms += gap_ms;
        split_state.timing.gpu_gap_max_ms = std::max(split_state.timing.gpu_gap_max_ms, gap_ms);
        if (slot.measurement_id == split_state.performance.measurement_id) {
          split_state.performance.Add(ffxi_performance::TIMER_ANTI_ALIASING, gap_ms);
        }
      }
      const D3D12_RANGE written_range = {};
      resources.timestamp_readback->Unmap(0u, &written_range);
    }
  }
  HRESULT result = slot.allocator->Reset();
  if (FAILED(result)) {
    DisableSession(&split_state, "Command allocator reset", result);
    return false;
  }

  auto* native_scene_buffer = reinterpret_cast<ID3D12Resource*>(static_cast<uintptr_t>(scene_buffer.handle));
  auto scene_buffer_state = D3D12_RESOURCE_STATE_COMMON;
  bool use_helper = false;
  if (native_scene_buffer != nullptr) {
    const D3D12_RESOURCE_DESC desc = native_scene_buffer->GetDesc();
    if (desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || desc.DepthOrArraySize != 1u || desc.MipLevels != 1u
        || desc.SampleDesc.Count != 1u || desc.Format < DXGI_FORMAT_R16G16B16A16_TYPELESS
        || desc.Format > DXGI_FORMAT_R16G16B16A16_SINT) {
      LogOnce(&split_state, SKIP_REASON_UNSUPPORTED_SCENE_BUFFER, "Helper round trip skipped: ",
              "the Scene Buffer is not a single-sample R16G16B16A16 texture with one mip.");
    } else if (split_state.scene_buffer_handle.load(std::memory_order_relaxed) != scene_buffer.handle) {
      // Its state is known from its next barrier on.
      split_state.scene_buffer_usage = reshade::api::resource_usage::undefined;
      split_state.scene_buffer_handle.store(scene_buffer.handle, std::memory_order_relaxed);
    } else if (!is_text_split
               && (split_state.scene_buffer_usage & reshade::api::resource_usage::shader_resource_pixel) == 0u) {
      // The blit is about to sample the Scene Buffer, so any other state means that the tracking missed something.
      LogOnce(&split_state, SKIP_REASON_UNKNOWN_SCENE_BUFFER_STATE, "Helper round trip skipped: ",
              "the Scene Buffer state is unknown.");
    } else {
      // ReShade usages that include shader_resource_pixel, and render_target, have the same values as the D3D12
      // states.
      scene_buffer_state = static_cast<D3D12_RESOURCE_STATES>(split_state.scene_buffer_usage);
      use_helper = split_state.anti_aliasing_method != ffxi_helper::AntiAliasingMethod::OFF
                   && ffxi_helper_bridge::PrepareFrame(native_device, static_cast<uint32_t>(desc.Width), desc.Height,
                                                       split_state.anti_aliasing_method, split_state.dlss_preset);
    }
  }
  if (!use_helper) {
    // There is nothing to exchange, so the game's list stays open.
    if (!is_text_split) {
      ResetFrameInputs(&split_state);
      split_state.has_submitted_since_present = false;
    }
    return false;
  }

  ffxi_helper::FrameMessage frame = {
      .mode = static_cast<uint32_t>(mode),
      .jitter_x = jitter_x,
      .jitter_y = jitter_y,
      .dlss_preset = static_cast<uint32_t>(split_state.dlss_preset),
  };
  ID3D12Resource* native_depth_buffer = nullptr;
  auto depth_buffer_state = D3D12_RESOURCE_STATE_COMMON;
  if (split_state.performance.is_measuring) {
    frame.flags |= ffxi_helper::FRAME_FLAG_MEASURE_TIME;
  }
  if (!split_state.has_submitted_before_present || split_state.helper_mode != mode) {
    frame.flags |= ffxi_helper::FRAME_FLAG_RESET_HISTORY;
  }
  if (mode == ffxi_helper::HelperMode::ANTI_ALIASING
      && !ffxi_helper_bridge::bridge_state.session->has_anti_aliasing) {
    LogOnce(&split_state, WARNING_ANTI_ALIASING_UNAVAILABLE, "",
            "The selected anti-aliasing is unavailable, so the scene is unchanged. "
            "renodx-ffxi-helper.log has the reason.");
  }
  const auto& inputs = split_state.frame_inputs;
  if (inputs.has_camera) {
    frame.flags |= ffxi_helper::FRAME_FLAG_HAS_CAMERA;
    std::ranges::copy(inputs.view, frame.view);
    std::ranges::copy(inputs.projection, frame.projection);
  } else {
    ++split_state.timing.frames_without_camera;
  }
  if (inputs.depth_buffer_handle != 0u) {
    auto* depth_buffer = reinterpret_cast<ID3D12Resource*>(static_cast<uintptr_t>(inputs.depth_buffer_handle));
    const D3D12_RESOURCE_DESC scene_desc = native_scene_buffer->GetDesc();
    const D3D12_RESOURCE_DESC desc = depth_buffer->GetDesc();
    auto usage = reshade::api::resource_usage::undefined;
    split_state.depth_buffer_usages.if_contains(inputs.depth_buffer_handle,
                                                [&usage](const auto& entry) {
                                                  const auto& [handle, tracked_usage] = entry;
                                                  usage = tracked_usage;
                                                });
    if (desc.Format != DXGI_FORMAT_R24G8_TYPELESS || (desc.Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE) != 0
        || desc.SampleDesc.Count != 1u || desc.Width != scene_desc.Width || desc.Height != scene_desc.Height) {
      LogOnce(&split_state, SKIP_REASON_UNSUPPORTED_DEPTH_BUFFER, "Scene depth skipped: ",
              "the depth buffer is not a readable single-sample R24G8 texture with the size of the Scene Buffer.");
    } else if (usage == reshade::api::resource_usage::undefined) {
      LogOnce(&split_state, SKIP_REASON_UNKNOWN_DEPTH_BUFFER_STATE, "Scene depth skipped: ",
              "the depth buffer state is unknown.");
    } else {
      // Same mapping as ReShade's convert_usage_to_resource_states. general has no D3D12 state bits.
      auto state_bits = static_cast<uint32_t>(usage) & 0xFFFFFFFu;
      if (usage == reshade::api::resource_usage::depth_stencil) {
        state_bits = D3D12_RESOURCE_STATE_DEPTH_WRITE;
      } else if ((usage & reshade::api::resource_usage::depth_stencil)
                 == reshade::api::resource_usage::depth_stencil) {
        state_bits &= ~static_cast<uint32_t>(D3D12_RESOURCE_STATE_DEPTH_WRITE);
      }
      native_depth_buffer = depth_buffer;
      depth_buffer_state = static_cast<D3D12_RESOURCE_STATES>(state_bits);
      frame.flags |= ffxi_helper::FRAME_FLAG_HAS_DEPTH;
    }
  }
  // The split is certain from here on. The rest of this frame has no jitter.
  split_state.jitter = {};
  // Recording ends at the first split of a frame. The motion target and the records do not belong to a later split.
  auto* motion = resources.object_motion;
  if (split_state.object_motion_status.load(std::memory_order_relaxed) == ObjectMotionStatus::RECORDING) {
    motion->current.has_camera = split_state.frame_inputs.has_camera;
    motion->current.view = split_state.frame_inputs.view;
    motion->current.projection = split_state.frame_inputs.projection;
    if (motion->draw_count != 0u) {
      frame.flags |= ffxi_helper::FRAME_FLAG_HAS_OBJECT_MOTION;
    }
  } else if (motion != nullptr) {
    motion->current.Clear();
  }
  if (motion != nullptr) {
    // Nothing needs the table until the next present.
    motion->buffers.Clear();
  }
  // The split list gets the game's own state back below. Other lists can still have the motion state.
  const bool has_other_motion_list = std::ranges::any_of(split_state.lists, [&list](const auto& entry) {
    const auto& other = entry.second;
    return &other != &list && (other.is_motion_target_bound || other.motion_pipeline.handle != 0u);
  });
  split_state.object_motion_status.store(
      (has_other_motion_list ? ObjectMotionStatus::RESTORING : ObjectMotionStatus::OFF), std::memory_order_relaxed);
  // More draws go into the Scene Buffer after a text split, so its blit resets the inputs.
  if (!is_text_split) {
    ResetFrameInputs(&split_state);
  }

  const auto cpu_start = std::chrono::steady_clock::now();
  auto* native_list = reinterpret_cast<ID3D12GraphicsCommandList*>(static_cast<uintptr_t>(cmd_list->get_native()));
  if (resources.timestamp_heap != nullptr) {
    native_list->EndQuery(resources.timestamp_heap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, first_timestamp);
  }
  if (motion != nullptr) {
    if (motion->pending_list == cmd_list) {
      ffxi_motion::FlushVertexCopies(motion, native_list);
    }
    motion->DropPendingCopies();
  }
  ffxi_helper_bridge::RecordInput(native_device, native_list, native_scene_buffer, scene_buffer_state,
                                  native_depth_buffer, depth_buffer_state, slot_index);
  result = native_list->Close();
  if (FAILED(result)) {
    DisableSession(&split_state, "Command list close", result);
    return false;
  }

  // Do not flush ReShade's immediate list here: an addon cannot take the queue lock that protects it.
  ID3D12CommandList* const submitted_lists[] = {native_list};
  SubmitIndexReads(&split_state, cmd_list);
  split_state.native_queue->ExecuteCommandLists(1u, submitted_lists);
  // A second split before a reset has just submitted the work recorded on the previous slot.
  RetireActiveSlot(&split_state, &list);
  const bool is_frame_submitted = ffxi_helper_bridge::SubmitFrame(split_state.native_queue, frame);
  split_state.has_submitted_since_present = is_frame_submitted;
  split_state.helper_mode = mode;

  result = native_list->Reset(slot.allocator.Get(), nullptr);
  if (FAILED(result)) {
    DisableSession(&split_state, "Command list reset", result);
    return false;
  }
  slot.in_use_by_list = true;
  list.active_allocator_slot = static_cast<int32_t>(slot_index);
  resources.next_slot = (slot_index + 1u) % ALLOCATOR_RING_SIZE;

  list.uses_helper_objects = true;
  ffxi_helper_bridge::RecordOutput(native_list, native_scene_buffer, scene_buffer_state, is_frame_submitted);
  constexpr uint32_t REQUIRED_FLAGS = ffxi_helper::FRAME_FLAG_HAS_CAMERA | ffxi_helper::FRAME_FLAG_HAS_DEPTH;
  split_state.can_jitter_next_frame =
      is_frame_submitted && mode == ffxi_helper::HelperMode::ANTI_ALIASING
      && ffxi_helper_bridge::bridge_state.session->has_anti_aliasing
      && (frame.flags & REQUIRED_FLAGS) == REQUIRED_FLAGS;
  if (split_state.can_jitter_next_frame) {
    split_state.scene_width = ffxi_helper_bridge::bridge_state.session->width;
    split_state.scene_height = ffxi_helper_bridge::bridge_state.session->height;
  }
  // After a text split, more draws of this frame go into the Scene Buffer, so its blit starts the next jitter.
  if (!is_text_split) {
    start_next_jitter();
  }
  const bool is_anti_aliased_frame = split_state.can_jitter_next_frame;
  if (resources.timestamp_heap != nullptr) {
    native_list->EndQuery(resources.timestamp_heap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, first_timestamp + 1u);
    native_list->ResolveQueryData(resources.timestamp_heap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, first_timestamp, 2u,
                                  resources.timestamp_readback.Get(), timestamp_offset);
    slot.has_timestamps = true;
    slot.measurement_id = (is_anti_aliased_frame ? split_state.performance.measurement_id : 0u);
  }

  // The restored viewports are the game's own.
  list.has_jittered_viewports = false;
  list.is_motion_target_bound = false;
  list.motion_pipeline = {0u};
  list.read_vertices = nullptr;
  if (is_text_split) {
    split_state.text_split_status.store(TextSplitStatus::DONE, std::memory_order_relaxed);
  }
  // Binding restores state through ReShade, so do not hold the mutex that the event callbacks take.
  lock.unlock();
  // The native reset bypassed ReShade, which still caches the old heaps and root signatures. A zero count makes it
  // set them again.
  cmd_list->bind_descriptor_tables(reshade::api::shader_stage::all_graphics, graphics_layout, 0u, 0u, nullptr);
  if (compute_layout.handle != 0u) {
    cmd_list->bind_descriptor_tables(reshade::api::shader_stage::all_compute, compute_layout, 0u, 0u, nullptr);
  }
  snapshot->Apply();
  const double cpu_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - cpu_start).count();

  lock.lock();
  auto& timing = split_state.timing;
  ++timing.splits;
  timing.cpu_total_ms += cpu_ms;
  timing.cpu_max_ms = std::max(timing.cpu_max_ms, cpu_ms);
  if (is_anti_aliased_frame) {
    split_state.performance.Add(ffxi_performance::TIMER_ANTI_ALIASING_FRAME, cpu_ms);
  }
  if (timing.splits >= TIMING_LOG_INTERVAL_SPLITS) {
    renodx::utils::log::i(std::format(
        "ffxi_split: splits={} skips={} cpu_avg={:.3f}ms cpu_max={:.3f}ms gpu_gap_avg={:.3f}ms gpu_gap_max={:.3f}ms "
        "no_camera={}",
        timing.splits, timing.skips, timing.cpu_total_ms / timing.splits, timing.cpu_max_ms,
        timing.gpu_gap_total_ms / std::max(timing.gpu_gaps, 1u), timing.gpu_gap_max_ms,
        timing.frames_without_camera));
    timing = {};
    if (split_state.resources != nullptr && split_state.resources->object_motion != nullptr) {
      auto& motion_timing = split_state.resources->object_motion->timing;
      renodx::utils::log::i(std::format(
          "ffxi_motion: draws={} matched={} patched={} cpu_avg={:.3f}ms cpu_max={:.3f}ms clipped={} copied_avg={:.2f}MB "
          "uncounted={} counted={} dropped={} scenery_draws={} scenery_moving={} scenery_unsure={} scenery_patched={}",
          motion_timing.draws, motion_timing.matched, motion_timing.patched,
          motion_timing.cpu_total_ms / std::max(motion_timing.frames, 1u), motion_timing.cpu_max_ms,
          motion_timing.clipped,
          static_cast<double>(motion_timing.copied_size) / (1024. * 1024.) / std::max(motion_timing.frames, 1u),
          motion_timing.uncounted, motion_timing.counted, motion_timing.dropped,
          motion_timing.scenery_draws, motion_timing.scenery_moving, motion_timing.scenery_unsure,
          motion_timing.scenery_patched));
      motion_timing = {};
    }
  }
  return true;
}

static void Use(DWORD fdw_reason) {
  switch (fdw_reason) {
    case DLL_PROCESS_ATTACH:
      reshade::register_event<reshade::addon_event::init_command_queue>(OnInitCommandQueue);
      reshade::register_event<reshade::addon_event::destroy_command_queue>(OnDestroyCommandQueue);
      reshade::register_event<reshade::addon_event::destroy_device>(OnDestroyDevice);
      reshade::register_event<reshade::addon_event::init_command_list>(OnInitCommandList);
      reshade::register_event<reshade::addon_event::destroy_command_list>(OnDestroyCommandList);
      reshade::register_event<reshade::addon_event::reset_command_list>(OnResetCommandList);
      reshade::register_event<reshade::addon_event::close_command_list>(OnCloseCommandList);
      reshade::register_event<reshade::addon_event::begin_query>(OnBeginQuery);
      reshade::register_event<reshade::addon_event::end_query>(OnEndQuery);
      reshade::register_event<reshade::addon_event::begin_render_pass>(OnBeginRenderPass);
      reshade::register_event<reshade::addon_event::end_render_pass>(OnEndRenderPass);
      reshade::register_event<reshade::addon_event::barrier>(OnBarrier);
      // On only when anti-aliasing was on at launch.
      if (renodx::utils::state::use_snapshot) {
        reshade::register_event<reshade::addon_event::init_resource>(OnInitResource);
        reshade::register_event<reshade::addon_event::destroy_resource>(OnDestroyResource);
        reshade::register_event<reshade::addon_event::execute_command_list>(OnExecuteCommandList);
        reshade::register_event<reshade::addon_event::copy_buffer_region>(OnCopyBufferRegion);
        reshade::register_event<reshade::addon_event::copy_resource>(OnCopyResource);
        reshade::register_event<reshade::addon_event::bind_render_targets_and_depth_stencil>(
            OnBindRenderTargetsAndDepthStencil);
        reshade::register_event<reshade::addon_event::bind_viewports>(OnBindViewports);
        reshade::register_event<reshade::addon_event::clear_depth_stencil_view>(OnClearDepthStencilView);
        reshade::register_event<reshade::addon_event::bind_vertex_buffers>(OnBindVertexBuffers);
        reshade::register_event<reshade::addon_event::bind_index_buffer>(OnBindIndexBuffer);
        reshade::register_event<reshade::addon_event::bind_pipeline>(OnBindPipeline);
        reshade::register_event<reshade::addon_event::destroy_pipeline>(OnDestroyPipeline);
        reshade::register_event<reshade::addon_event::draw>(OnDraw);
        reshade::register_event<reshade::addon_event::draw_indexed>(OnDrawIndexed);
      }
      break;
    case DLL_PROCESS_DETACH:
      reshade::unregister_event<reshade::addon_event::init_command_queue>(OnInitCommandQueue);
      reshade::unregister_event<reshade::addon_event::destroy_command_queue>(OnDestroyCommandQueue);
      reshade::unregister_event<reshade::addon_event::destroy_device>(OnDestroyDevice);
      reshade::unregister_event<reshade::addon_event::init_command_list>(OnInitCommandList);
      reshade::unregister_event<reshade::addon_event::destroy_command_list>(OnDestroyCommandList);
      reshade::unregister_event<reshade::addon_event::reset_command_list>(OnResetCommandList);
      reshade::unregister_event<reshade::addon_event::close_command_list>(OnCloseCommandList);
      reshade::unregister_event<reshade::addon_event::begin_query>(OnBeginQuery);
      reshade::unregister_event<reshade::addon_event::end_query>(OnEndQuery);
      reshade::unregister_event<reshade::addon_event::begin_render_pass>(OnBeginRenderPass);
      reshade::unregister_event<reshade::addon_event::end_render_pass>(OnEndRenderPass);
      reshade::unregister_event<reshade::addon_event::barrier>(OnBarrier);
      if (renodx::utils::state::use_snapshot) {
        reshade::unregister_event<reshade::addon_event::init_resource>(OnInitResource);
        reshade::unregister_event<reshade::addon_event::destroy_resource>(OnDestroyResource);
        reshade::unregister_event<reshade::addon_event::execute_command_list>(OnExecuteCommandList);
        reshade::unregister_event<reshade::addon_event::copy_buffer_region>(OnCopyBufferRegion);
        reshade::unregister_event<reshade::addon_event::copy_resource>(OnCopyResource);
        reshade::unregister_event<reshade::addon_event::bind_render_targets_and_depth_stencil>(
            OnBindRenderTargetsAndDepthStencil);
        reshade::unregister_event<reshade::addon_event::bind_viewports>(OnBindViewports);
        reshade::unregister_event<reshade::addon_event::clear_depth_stencil_view>(OnClearDepthStencilView);
        reshade::unregister_event<reshade::addon_event::bind_vertex_buffers>(OnBindVertexBuffers);
        reshade::unregister_event<reshade::addon_event::bind_index_buffer>(OnBindIndexBuffer);
        reshade::unregister_event<reshade::addon_event::bind_pipeline>(OnBindPipeline);
        reshade::unregister_event<reshade::addon_event::destroy_pipeline>(OnDestroyPipeline);
        reshade::unregister_event<reshade::addon_event::draw>(OnDraw);
        reshade::unregister_event<reshade::addon_event::draw_indexed>(OnDrawIndexed);
      }
      break;
  }
}

}  // namespace ffxi_split
