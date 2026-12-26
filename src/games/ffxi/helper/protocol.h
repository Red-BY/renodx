/*
 * Copyright (C) 2026 Carlos Lopez
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <cstddef>
#include <cstdint>

// Shared by the 32-bit addon and the 64-bit helper. The addon writes one InitMessage to the helper's standard input,
// then one uint64_t fence value per frame. Closing the pipe asks the helper to exit.
namespace ffxi_helper {

constexpr uint32_t PROTOCOL_VERSION = 1u;
constexpr wchar_t EXECUTABLE_NAME[] = L"renodx-ffxi-helper.exe";
constexpr wchar_t LOG_NAME[] = L"renodx-ffxi-helper.log";

// The helper signals the output fence to this value when it can accept frames.
constexpr uint64_t READY_FENCE_VALUE = 1u;
constexpr uint64_t FIRST_FRAME_FENCE_VALUE = 2u;

struct InitMessage {
  uint32_t version;
  uint32_t adapter_luid_low;
  int32_t adapter_luid_high;
  uint32_t padding;
  // Handles that are valid in the helper process.
  uint64_t input_texture;
  uint64_t output_texture;
  uint64_t input_fence;
  uint64_t output_fence;
};

static_assert(sizeof(InitMessage) == 48u);
static_assert(offsetof(InitMessage, version) == 0u);
static_assert(offsetof(InitMessage, adapter_luid_low) == 4u);
static_assert(offsetof(InitMessage, adapter_luid_high) == 8u);
static_assert(offsetof(InitMessage, padding) == 12u);
static_assert(offsetof(InitMessage, input_texture) == 16u);
static_assert(offsetof(InitMessage, output_texture) == 24u);
static_assert(offsetof(InitMessage, input_fence) == 32u);
static_assert(offsetof(InitMessage, output_fence) == 40u);

}  // namespace ffxi_helper
