/*
 * Copyright (C) 2026 Carlos Lopez
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <cstddef>
#include <cstdint>

// Shared by the 32-bit addon and the 64-bit helper. The addon writes one InitMessage to the helper's standard input,
// then one FrameMessage per frame. Closing the pipe asks the helper to exit.
namespace ffxi_helper {

constexpr uint32_t PROTOCOL_VERSION = 4u;
constexpr wchar_t EXECUTABLE_NAME[] = L"renodx-ffxi-helper.exe";
constexpr wchar_t LOG_NAME[] = L"renodx-ffxi-helper.log";

// The helper signals the output fence to one of these values when it can accept frames.
constexpr uint64_t READY_FENCE_VALUE = 1u;
constexpr uint64_t READY_DLAA_FENCE_VALUE = 2u;
constexpr uint64_t FIRST_FRAME_FENCE_VALUE = 3u;

enum class HelperMode : uint32_t {
  COPY = 0u,
  DEBUG_DEPTH = 1u,
  DEBUG_MOTION = 2u,
  DLAA = 3u,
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
};

struct InitMessage {
  uint32_t version;
  uint32_t adapter_luid_low;
  int32_t adapter_luid_high;
  uint32_t dlss_preset;
  // Handles that are valid in the helper process.
  uint64_t input_texture;
  uint64_t output_texture;
  uint64_t depth_texture;
  uint64_t motion_texture;
  uint64_t input_fence;
  uint64_t output_fence;
};

static_assert(sizeof(InitMessage) == 64u);
static_assert(offsetof(InitMessage, version) == 0u);
static_assert(offsetof(InitMessage, adapter_luid_low) == 4u);
static_assert(offsetof(InitMessage, adapter_luid_high) == 8u);
static_assert(offsetof(InitMessage, dlss_preset) == 12u);
static_assert(offsetof(InitMessage, input_texture) == 16u);
static_assert(offsetof(InitMessage, output_texture) == 24u);
static_assert(offsetof(InitMessage, depth_texture) == 32u);
static_assert(offsetof(InitMessage, motion_texture) == 40u);
static_assert(offsetof(InitMessage, input_fence) == 48u);
static_assert(offsetof(InitMessage, output_fence) == 56u);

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

}  // namespace ffxi_helper
