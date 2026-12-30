/*
 * Copyright (C) 2026 Carlos Lopez
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>

// Shared by the 32-bit addon and the 64-bit helper. The addon writes one InitMessage to the helper's standard input,
// then one FrameMessage per frame. Closing the pipe asks the helper to exit. The helper returns times through shared
// memory, which neither side waits for.
namespace ffxi_helper {

constexpr uint32_t PROTOCOL_VERSION = 6u;
constexpr wchar_t EXECUTABLE_NAME[] = L"renodx-ffxi-helper.exe";
constexpr wchar_t LOG_NAME[] = L"renodx-ffxi-helper.log";

// The helper signals the output fence to one of these values when it can accept frames. The second one means that the
// selected anti-aliasing is available.
constexpr uint64_t READY_FENCE_VALUE = 1u;
constexpr uint64_t READY_ANTI_ALIASING_FENCE_VALUE = 2u;
constexpr uint64_t FIRST_FRAME_FENCE_VALUE = 3u;

enum class HelperMode : uint32_t {
  COPY = 0u,
  DEBUG_DEPTH = 1u,
  DEBUG_MOTION = 2u,
  ANTI_ALIASING = 3u,
};

// The values are also those of the saved DLAA setting.
enum class AntiAliasingMethod : uint32_t {
  OFF = 0u,
  DLAA = 1u,
  FSR_3 = 2u,
  FSR_4 = 3u,
};

// Values of NVSDK_NGX_DLSS_Hint_Render_Preset. Only the presets that differ in nvngx_dlss.dll 310.9.16. All others
// are the same as K.
enum class DlssPreset : uint32_t {
  E = 5u,
  F = 6u,
  J = 10u,
  K = 11u,
  L = 12u,
  M = 13u,
};

enum FrameFlags : uint32_t {
  FRAME_FLAG_NONE = 0u,
  FRAME_FLAG_HAS_CAMERA = 1u << 0u,
  FRAME_FLAG_HAS_DEPTH = 1u << 1u,
  FRAME_FLAG_RESET_HISTORY = 1u << 2u,
  FRAME_FLAG_HAS_OBJECT_MOTION = 1u << 3u,
  FRAME_FLAG_MEASURE_TIME = 1u << 4u,
};

struct InitMessage {
  uint32_t version;
  uint32_t adapter_luid_low;
  int32_t adapter_luid_high;
  uint32_t dlss_preset;
  uint32_t anti_aliasing_method;
  uint32_t padding;
  // Handles that are valid in the helper process.
  uint64_t input_texture;
  uint64_t output_texture;
  uint64_t depth_texture;
  uint64_t motion_texture;
  uint64_t input_fence;
  uint64_t output_fence;
  uint64_t timing_mapping;
};

static_assert(sizeof(InitMessage) == 80u);
static_assert(offsetof(InitMessage, version) == 0u);
static_assert(offsetof(InitMessage, adapter_luid_low) == 4u);
static_assert(offsetof(InitMessage, adapter_luid_high) == 8u);
static_assert(offsetof(InitMessage, dlss_preset) == 12u);
static_assert(offsetof(InitMessage, anti_aliasing_method) == 16u);
static_assert(offsetof(InitMessage, padding) == 20u);
static_assert(offsetof(InitMessage, input_texture) == 24u);
static_assert(offsetof(InitMessage, output_texture) == 32u);
static_assert(offsetof(InitMessage, depth_texture) == 40u);
static_assert(offsetof(InitMessage, motion_texture) == 48u);
static_assert(offsetof(InitMessage, input_fence) == 56u);
static_assert(offsetof(InitMessage, output_fence) == 64u);
static_assert(offsetof(InitMessage, timing_mapping) == 72u);

struct FrameMessage {
  uint64_t frame_value;
  uint32_t mode;
  uint32_t flags;
  // In pixels.
  float jitter_x;
  float jitter_y;
  // Row-major storage for column vectors: clip = projection * view * world.
  float view[16];
  float projection[16];
  uint32_t dlss_preset;
  uint32_t padding;
};

static_assert(sizeof(FrameMessage) == 160u);
static_assert(offsetof(FrameMessage, frame_value) == 0u);
static_assert(offsetof(FrameMessage, mode) == 8u);
static_assert(offsetof(FrameMessage, flags) == 12u);
static_assert(offsetof(FrameMessage, jitter_x) == 16u);
static_assert(offsetof(FrameMessage, jitter_y) == 20u);
static_assert(offsetof(FrameMessage, view) == 24u);
static_assert(offsetof(FrameMessage, projection) == 88u);
static_assert(offsetof(FrameMessage, dlss_preset) == 152u);
static_assert(offsetof(FrameMessage, padding) == 156u);

// GPU times of the last measured anti-aliased frame, in shared memory that starts as zeros. Only the helper writes it.
struct FrameTiming {
  // Odd while the helper writes the other fields.
  std::atomic<uint32_t> sequence;
  // The low half of FrameMessage::frame_value.
  std::atomic<uint32_t> frame_value;
  std::atomic<uint32_t> motion_vectors_ns;
  std::atomic<uint32_t> upscaler_ns;
  std::atomic<uint32_t> color_conversion_ns;
};

static_assert(std::atomic<uint32_t>::is_always_lock_free);
static_assert(sizeof(FrameTiming) == 20u);
static_assert(offsetof(FrameTiming, sequence) == 0u);
static_assert(offsetof(FrameTiming, frame_value) == 4u);
static_assert(offsetof(FrameTiming, motion_vectors_ns) == 8u);
static_assert(offsetof(FrameTiming, upscaler_ns) == 12u);
static_assert(offsetof(FrameTiming, color_conversion_ns) == 16u);

}  // namespace ffxi_helper
