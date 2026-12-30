/*
 * Copyright (C) 2026 Carlos Lopez
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <intrin.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>

// Numbers of the Performance page.
namespace ffxi_performance {

constexpr std::chrono::milliseconds DISPLAY_INTERVAL(500);

enum TimerId : uint32_t {
  TIMER_FRAME,
  TIMER_ANTI_ALIASING,
  TIMER_UPSCALER,
  TIMER_MOTION_VECTORS,
  TIMER_COLOR_CONVERSION,
  // The rest of TIMER_ANTI_ALIASING. Set only in complete windows, without a maximum.
  TIMER_COPIES_AND_WAITING,
  TIMER_OBJECT_MOTION,
  TIMER_ANTI_ALIASING_FRAME,
  TIMER_SCENE_DRAWS,
  TIMER_SCENE_TEXT,
  TIMER_INTERFACE_DRAWS,
  TIMER_COUNT,
};

struct Timer {
  uint32_t count = 0u;
  double total_ms = 0.;
  double max_ms = 0.;

  // Call only when count is not 0.
  [[nodiscard]] double GetAverage() const { return total_ms / count; }
};

// SplitState owns it, and its mutex protects it.
struct PageState {
  // Set whenever the page is drawn, and cleared by the next present.
  bool is_drawn = false;
  bool is_measuring = false;
  // Changes whenever measuring starts, so that older GPU results are not used. 0 is never measured.
  uint32_t measurement_id = 0u;
  std::chrono::steady_clock::time_point window_start;
  std::chrono::steady_clock::time_point last_present;
  uint64_t last_present_ticks = 0u;
  std::array<Timer, TIMER_COUNT> window = {};
  // The last complete window.
  std::array<Timer, TIMER_COUNT> shown = {};

  void Add(TimerId id, double time_ms) {
    if (!is_measuring) return;
    auto& timer = window[id];
    ++timer.count;
    timer.total_ms += time_ms;
    timer.max_ms = std::max(timer.max_ms, time_ms);
  }
};

// In the order of TIMER_SCENE_DRAWS and the timers after it.
enum DrawCallback : uint32_t {
  DRAW_CALLBACK_SCENE,
  DRAW_CALLBACK_SCENE_TEXT,
  DRAW_CALLBACK_INTERFACE,
  DRAW_CALLBACK_COUNT,
};
static_assert(TIMER_SCENE_DRAWS + DRAW_CALLBACK_COUNT == TIMER_COUNT);

// Atomic, because more than one thread can draw. The present takes the ticks of each frame.
static std::atomic<bool> is_timing_draws = false;
static std::array<std::atomic<uint32_t>, DRAW_CALLBACK_COUNT> draw_callback_ticks = {};

// Uses the CPU's time stamp counter, because a clock read would cost as much as the callback.
struct DrawCallbackTimer {
  std::atomic<uint32_t>* total;
  uint64_t start = 0u;

  explicit DrawCallbackTimer(DrawCallback callback)
      : total(is_timing_draws.load(std::memory_order_relaxed) ? &draw_callback_ticks[callback] : nullptr) {
    Resume();
  }
  DrawCallbackTimer(const DrawCallbackTimer&) = delete;
  DrawCallbackTimer& operator=(const DrawCallbackTimer&) = delete;
  ~DrawCallbackTimer() { Pause(); }

  void Pause() {
    if (total == nullptr) return;
    total->fetch_add(static_cast<uint32_t>(__rdtsc() - start), std::memory_order_relaxed);
  }
  void Resume() {
    if (total == nullptr) return;
    start = __rdtsc();
  }
};

}  // namespace ffxi_performance
