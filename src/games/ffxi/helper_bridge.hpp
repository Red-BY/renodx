/*
 * Copyright (C) 2026 Carlos Lopez
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <d3d12.h>
#include <windows.h>
#include <wrl/client.h>
#include <wrl/wrappers/corewrappers.h>

#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <format>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include <embed/depth_copy.h>

#include "../../utils/log.hpp"
#include "./helper/protocol.h"

// Sends the Scene Buffer to a 64-bit helper process and back on the GPU timeline.
// Callers must serialize every call (scene_split.hpp holds split_state.mutex). Session::mutex is always taken after
// that lock, and is the only lock that the watchdog takes.
namespace ffxi_helper_bridge {

using UniqueHandle = Microsoft::WRL::Wrappers::HandleT<Microsoft::WRL::Wrappers::HandleTraits::HANDLENullTraits>;

// The first start can compile many shaders.
constexpr std::chrono::milliseconds START_TIMEOUT(30000);
constexpr std::chrono::milliseconds FRAME_TIMEOUT(2000);
constexpr DWORD WATCHDOG_INTERVAL_MS = 250u;
constexpr DWORD EXIT_TIMEOUT_MS = 1500u;
constexpr uint32_t MAX_TERMINATE_WAITS = 8u;
// Longer than a stopping watchdog can take: EXIT_TIMEOUT_MS + (MAX_TERMINATE_WAITS * WATCHDOG_INTERVAL_MS).
constexpr DWORD WATCHDOG_JOIN_TIMEOUT_MS = 5000u;
constexpr DWORD PIPE_SIZE = 16384u;
// Far below what the pipe holds, so that writing a frame message never blocks while Session::mutex is held.
constexpr uint64_t MAX_PENDING_FRAMES = 64u;
// The caller passes a slot to RecordInput only after the GPU finished the last frame that used it.
constexpr uint32_t INPUT_SLOT_COUNT = 8u;

enum class SessionStatus : uint8_t {
  STOPPED,
  STARTING,
  READY,
  FAILED,
};

struct Session {
  std::shared_mutex mutex;
  bool dead = false;
  uint64_t last_frame_value = ffxi_helper::FIRST_FRAME_FENCE_VALUE - 1u;

  // Not changed while the watchdog runs.
  uint32_t width = 0u;
  uint32_t height = 0u;
  Microsoft::WRL::ComPtr<ID3D12Resource> input_texture;
  Microsoft::WRL::ComPtr<ID3D12Resource> output_texture;
  Microsoft::WRL::ComPtr<ID3D12Resource> depth_texture;
  Microsoft::WRL::ComPtr<ID3D12Fence> input_fence;
  Microsoft::WRL::ComPtr<ID3D12Fence> output_fence;
  UniqueHandle process;
  UniqueHandle job;
  UniqueHandle stop_event;
  // Keeps the addon loaded while the watchdog runs.
  HMODULE addon_module = nullptr;

  // Not used by the watchdog.
  UniqueHandle watchdog;
  UniqueHandle pipe;
  // Written by the helper.
  const ffxi_helper::FrameTiming* timing = nullptr;
  // The last frame whose times were read, or that is too old to use. The low half of its frame value.
  uint32_t last_timed_frame_value = 0u;
  Microsoft::WRL::ComPtr<ID3D12RootSignature> depth_copy_root_signature;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> depth_copy_pipeline;
  // A depth SRV and a shared depth UAV for each input slot.
  Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> depth_copy_heap;
  // Written by scene draws. In RENDER_TARGET while is_motion_target_open, else in COMMON.
  Microsoft::WRL::ComPtr<ID3D12Resource> motion_texture;
  Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> motion_rtv_heap;
  bool is_motion_target_open = false;
  std::chrono::steady_clock::time_point start_time;
  // Set when the helper becomes ready.
  bool has_anti_aliasing = false;
  bool stopping = false;
  std::optional<uint64_t> release_fence_value;

  Session() = default;
  Session(const Session&) = delete;
  Session& operator=(const Session&) = delete;
  ~Session() {
    if (timing != nullptr) {
      UnmapViewOfFile(timing);
    }
    if (addon_module != nullptr) {
      FreeLibrary(addon_module);
    }
  }
};

struct BridgeState {
  SessionStatus status = SessionStatus::STOPPED;
  // A raw pointer, so that unloading the addon never releases D3D12 objects. A stopping session stays here until the
  // GPU is done with it.
  Session* session = nullptr;
};

static BridgeState bridge_state;

// Thread entry point. Releases the game's queue when the helper exits or stops responding, even while the game is
// blocked behind that queue.
static DWORD WINAPI WatchSession(void* parameter) {
  auto* session = static_cast<Session*>(parameter);
  const std::array<HANDLE, 2u> handles = {session->stop_event.Get(), session->process.Get()};
  uint64_t pending_value = 0u;
  std::chrono::steady_clock::time_point pending_since;
  std::string failure;

  while (true) {
    const DWORD wait_result = WaitForMultipleObjects(
        static_cast<DWORD>(handles.size()), handles.data(), FALSE, WATCHDOG_INTERVAL_MS);
    if (wait_result == WAIT_OBJECT_0) {
      // The pipe is closed, so the helper finishes the frames it was given and exits.
      WaitForSingleObject(session->process.Get(), EXIT_TIMEOUT_MS);
      break;
    }
    if (wait_result == WAIT_OBJECT_0 + 1u) {
      DWORD exit_code = 0u;
      GetExitCodeProcess(session->process.Get(), &exit_code);
      failure = std::format("exited unexpectedly with code {}", exit_code);
      break;
    }
    if (wait_result == WAIT_FAILED) {
      failure = std::format("cannot be watched, error {}", GetLastError());
      break;
    }

    uint64_t submitted_value = 0u;
    {
      const std::shared_lock lock(session->mutex);
      submitted_value = session->last_frame_value;
    }
    const uint64_t completed_value = session->output_fence->GetCompletedValue();
    const auto now = std::chrono::steady_clock::now();
    // PrepareFrame limits how long the helper may take to become ready.
    if (submitted_value < ffxi_helper::FIRST_FRAME_FENCE_VALUE || completed_value >= submitted_value) {
      pending_value = 0u;
    } else if (pending_value == 0u || completed_value >= pending_value) {
      pending_value = submitted_value;
      pending_since = now;
    } else if (session->input_fence->GetCompletedValue() < pending_value) {
      // The game's own GPU work is late, so the helper cannot start yet.
      pending_since = now;
    } else if (now - pending_since >= FRAME_TIMEOUT) {
      failure = "stopped responding";
      break;
    }
  }

  TerminateProcess(session->process.Get(), 1u);
  if (!failure.empty()) {
    renodx::utils::log::e("ffxi_helper: The helper ", failure,
                          ". Showing the original scene. Set Anti-Aliasing Method to Off and back to try again.");
  }
  // Repeats until the process is gone, because its own signals can lower the fence value until then.
  for (uint32_t i = 0u; i < MAX_TERMINATE_WAITS; ++i) {
    const bool has_exited = (WaitForSingleObject(session->process.Get(), WATCHDOG_INTERVAL_MS) == WAIT_OBJECT_0);
    const std::unique_lock lock(session->mutex);
    session->dead = true;
    session->output_fence->Signal(UINT64_MAX);
    if (has_exited) break;
  }
  return 0u;
}

// Does not wait. The session stays allocated until the caller deletes it.
static void Stop(SessionStatus status) {
  bridge_state.status = status;
  auto* session = bridge_state.session;
  if (session == nullptr || session->stopping) return;
  session->stopping = true;
  // Before closing the pipe, so that the watchdog does not report the exit as a failure.
  SetEvent(session->stop_event.Get());
  session->pipe.Close();
}

// Returns true when no watchdog is running. Call after Stop, and before deleting the session.
static bool JoinWatchdog(DWORD timeout_ms) {
  const auto* session = bridge_state.session;
  return session == nullptr || WaitForSingleObject(session->watchdog.Get(), timeout_ms) == WAIT_OBJECT_0;
}

// Starts the helper when needed, without waiting for it. Returns true when it can take a frame of this size.
// method and dlss_preset are what a new helper starts with.
static bool PrepareFrame(ID3D12Device* device,
                         uint32_t width,
                         uint32_t height,
                         ffxi_helper::AntiAliasingMethod method,
                         ffxi_helper::DlssPreset dlss_preset) {
  if (bridge_state.status == SessionStatus::FAILED) return false;

  if (auto* session = bridge_state.session; session != nullptr) {
    if (session->stopping) return false;
    bool is_dead = false;
    {
      const std::shared_lock lock(session->mutex);
      is_dead = session->dead;
    }
    if (is_dead) {
      Stop(SessionStatus::FAILED);
      return false;
    }
    if (session->width != width || session->height != height) {
      Stop(SessionStatus::STOPPED);
      return false;
    }
    if (bridge_state.status == SessionStatus::READY) return true;

    const auto elapsed = std::chrono::steady_clock::now() - session->start_time;
    const uint64_t completed_value = session->output_fence->GetCompletedValue();
    if (completed_value == ffxi_helper::READY_FENCE_VALUE
        || completed_value == ffxi_helper::READY_ANTI_ALIASING_FENCE_VALUE) {
      bridge_state.status = SessionStatus::READY;
      session->has_anti_aliasing = (completed_value == ffxi_helper::READY_ANTI_ALIASING_FENCE_VALUE);
      renodx::utils::log::i(std::format("ffxi_helper: Ready after {:.0f}ms, {}x{}, anti-aliasing {}.",
                                        std::chrono::duration<double, std::milli>(elapsed).count(), width, height,
                                        (session->has_anti_aliasing ? "available" : "unavailable")));
      return true;
    }
    if (elapsed >= START_TIMEOUT) {
      renodx::utils::log::e("ffxi_helper: The helper was not ready in time. Showing the original scene.");
      Stop(SessionStatus::FAILED);
    }
    return false;
  }

  auto* session = new Session();
  const auto fail = [session](const char* operation, HRESULT result) {
    renodx::utils::log::e(std::format("ffxi_helper: {} failed, HRESULT={:#010x}. Showing the original scene.",
                                      operation, static_cast<uint32_t>(result)));
    if (session->process.IsValid()) {
      TerminateProcess(session->process.Get(), 1u);
    }
    delete session;
    bridge_state.status = SessionStatus::FAILED;
    return false;
  };
  const auto fail_win32 = [&fail](const char* operation) {
    return fail(operation, HRESULT_FROM_WIN32(GetLastError()));
  };
  session->width = width;
  session->height = height;
  session->start_time = std::chrono::steady_clock::now();

  if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, reinterpret_cast<LPCWSTR>(&bridge_state),
                         &session->addon_module)
      == 0) {
    return fail_win32("Addon lookup");
  }
  std::wstring addon_path(32768u, L'\0');
  addon_path.resize(
      GetModuleFileNameW(session->addon_module, addon_path.data(), static_cast<DWORD>(addon_path.size())));
  const auto executable_path = std::filesystem::path(addon_path).replace_filename(ffxi_helper::EXECUTABLE_NAME);
  if (std::error_code error; !std::filesystem::is_regular_file(executable_path, error)) {
    return fail("Finding renodx-ffxi-helper.exe beside the addon", HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND));
  }

  const D3D12_HEAP_PROPERTIES default_heap = {.Type = D3D12_HEAP_TYPE_DEFAULT};
  D3D12_RESOURCE_DESC texture_desc = {
      .Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
      .Width = width,
      .Height = height,
      .DepthOrArraySize = 1u,
      .MipLevels = 1u,
      .Format = DXGI_FORMAT_R16G16B16A16_FLOAT,
      .SampleDesc = {.Count = 1u},
  };
  HRESULT result = device->CreateCommittedResource(
      &default_heap, D3D12_HEAP_FLAG_SHARED, &texture_desc, D3D12_RESOURCE_STATE_COMMON, nullptr,
      IID_PPV_ARGS(&session->input_texture));
  if (SUCCEEDED(result)) {
    texture_desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    result = device->CreateCommittedResource(
        &default_heap, D3D12_HEAP_FLAG_SHARED, &texture_desc, D3D12_RESOURCE_STATE_COMMON, nullptr,
        IID_PPV_ARGS(&session->output_texture));
  }
  if (SUCCEEDED(result)) {
    texture_desc.Format = DXGI_FORMAT_R32_FLOAT;
    result = device->CreateCommittedResource(
        &default_heap, D3D12_HEAP_FLAG_SHARED, &texture_desc, D3D12_RESOURCE_STATE_COMMON, nullptr,
        IID_PPV_ARGS(&session->depth_texture));
  }
  if (SUCCEEDED(result)) {
    texture_desc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    texture_desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    const D3D12_CLEAR_VALUE clear_value = {.Format = texture_desc.Format};
    result = device->CreateCommittedResource(
        &default_heap, D3D12_HEAP_FLAG_SHARED, &texture_desc, D3D12_RESOURCE_STATE_COMMON, &clear_value,
        IID_PPV_ARGS(&session->motion_texture));
  }
  if (FAILED(result)) return fail("Shared texture creation", result);
  const D3D12_DESCRIPTOR_HEAP_DESC rtv_heap_desc = {.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV, .NumDescriptors = 1u};
  result = device->CreateDescriptorHeap(&rtv_heap_desc, IID_PPV_ARGS(&session->motion_rtv_heap));
  if (FAILED(result)) return fail("Motion target view creation", result);
  device->CreateRenderTargetView(session->motion_texture.Get(), nullptr,
                                 session->motion_rtv_heap->GetCPUDescriptorHandleForHeapStart());
  result = device->CreateFence(0u, D3D12_FENCE_FLAG_SHARED, IID_PPV_ARGS(&session->input_fence));
  if (SUCCEEDED(result)) {
    result = device->CreateFence(0u, D3D12_FENCE_FLAG_SHARED, IID_PPV_ARGS(&session->output_fence));
  }
  if (FAILED(result)) return fail("Shared fence creation", result);

  result = device->CreateRootSignature(0u, __depth_copy.data(), __depth_copy.size(),
                                       IID_PPV_ARGS(&session->depth_copy_root_signature));
  if (SUCCEEDED(result)) {
    const D3D12_COMPUTE_PIPELINE_STATE_DESC pipeline_desc = {
        .pRootSignature = session->depth_copy_root_signature.Get(),
        .CS = {.pShaderBytecode = __depth_copy.data(), .BytecodeLength = __depth_copy.size()},
    };
    result = device->CreateComputePipelineState(&pipeline_desc, IID_PPV_ARGS(&session->depth_copy_pipeline));
  }
  if (SUCCEEDED(result)) {
    const D3D12_DESCRIPTOR_HEAP_DESC heap_desc = {
        .Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV,
        .NumDescriptors = INPUT_SLOT_COUNT * 2u,
        .Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE,
    };
    result = device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&session->depth_copy_heap));
  }
  if (FAILED(result)) return fail("Depth copy pipeline creation", result);

  session->stop_event.Attach(CreateEventW(nullptr, TRUE, FALSE, nullptr));
  if (!session->stop_event.IsValid()) return fail_win32("Event creation");
  session->job.Attach(CreateJobObjectW(nullptr, nullptr));
  JOBOBJECT_EXTENDED_LIMIT_INFORMATION job_limits = {};
  job_limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
  if (!session->job.IsValid()
      || SetInformationJobObject(session->job.Get(), JobObjectExtendedLimitInformation, &job_limits,
                                 sizeof(job_limits))
             == 0) {
    return fail_win32("Job creation");
  }
  const UniqueHandle timing_mapping(CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0u,
                                                       sizeof(ffxi_helper::FrameTiming), nullptr));
  if (!timing_mapping.IsValid()) return fail_win32("Timing memory creation");
  session->timing = static_cast<const ffxi_helper::FrameTiming*>(
      MapViewOfFile(timing_mapping.Get(), FILE_MAP_READ, 0u, 0u, sizeof(ffxi_helper::FrameTiming)));
  if (session->timing == nullptr) return fail_win32("Timing memory mapping");
  UniqueHandle pipe_read;
  if (CreatePipe(pipe_read.GetAddressOf(), session->pipe.GetAddressOf(), nullptr, PIPE_SIZE) == 0
      || SetHandleInformation(pipe_read.Get(), HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT) == 0) {
    return fail_win32("Pipe creation");
  }

  // Limits inheritance to the pipe, whatever other inheritable handles the game has.
  SIZE_T attribute_list_size = 0u;
  InitializeProcThreadAttributeList(nullptr, 1u, 0u, &attribute_list_size);
  std::vector<uint8_t> attribute_list_storage(attribute_list_size);
  auto* attribute_list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attribute_list_storage.data());
  if (InitializeProcThreadAttributeList(attribute_list, 1u, 0u, &attribute_list_size) == 0) {
    return fail_win32("Process attribute creation");
  }
  HANDLE inherited_handle = pipe_read.Get();
  STARTUPINFOEXW startup_info = {};
  startup_info.StartupInfo.cb = sizeof(startup_info);
  startup_info.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
  startup_info.StartupInfo.hStdInput = inherited_handle;
  startup_info.lpAttributeList = attribute_list;
  PROCESS_INFORMATION process_info = {};
  const bool is_created =
      UpdateProcThreadAttribute(attribute_list, 0u, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, &inherited_handle,
                                sizeof(inherited_handle), nullptr, nullptr)
          != 0
      && CreateProcessW(executable_path.c_str(), nullptr, nullptr, nullptr, TRUE,
                        CREATE_SUSPENDED | CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT, nullptr,
                        executable_path.parent_path().c_str(), &startup_info.StartupInfo, &process_info)
             != 0;
  const DWORD create_error = GetLastError();
  DeleteProcThreadAttributeList(attribute_list);
  if (!is_created) return fail("Starting the helper", HRESULT_FROM_WIN32(create_error));
  session->process.Attach(process_info.hProcess);
  const UniqueHandle main_thread(process_info.hThread);
  // Only the helper may keep the read end, so that writing fails once it has exited.
  pipe_read.Close();
  if (AssignProcessToJobObject(session->job.Get(), session->process.Get()) == 0) return fail_win32("Job assignment");

  const auto share_with_helper = [device, session](ID3D12DeviceChild* object, uint64_t* handle_value) -> HRESULT {
    UniqueHandle local_handle;
    const HRESULT share_result =
        device->CreateSharedHandle(object, nullptr, GENERIC_ALL, nullptr, local_handle.GetAddressOf());
    if (FAILED(share_result)) return share_result;
    HANDLE helper_handle = nullptr;
    if (DuplicateHandle(GetCurrentProcess(), local_handle.Get(), session->process.Get(), &helper_handle, 0u, FALSE,
                        DUPLICATE_SAME_ACCESS)
        == 0) {
      return HRESULT_FROM_WIN32(GetLastError());
    }
    *handle_value = reinterpret_cast<uintptr_t>(helper_handle);
    return S_OK;
  };
  const LUID adapter_luid = device->GetAdapterLuid();
  ffxi_helper::InitMessage init = {
      .version = ffxi_helper::PROTOCOL_VERSION,
      .adapter_luid_low = adapter_luid.LowPart,
      .adapter_luid_high = adapter_luid.HighPart,
      .dlss_preset = static_cast<uint32_t>(dlss_preset),
      .anti_aliasing_method = static_cast<uint32_t>(method),
  };
  result = share_with_helper(session->input_texture.Get(), &init.input_texture);
  if (SUCCEEDED(result)) {
    result = share_with_helper(session->output_texture.Get(), &init.output_texture);
  }
  if (SUCCEEDED(result)) {
    result = share_with_helper(session->depth_texture.Get(), &init.depth_texture);
  }
  if (SUCCEEDED(result)) {
    result = share_with_helper(session->motion_texture.Get(), &init.motion_texture);
  }
  if (SUCCEEDED(result)) {
    result = share_with_helper(session->input_fence.Get(), &init.input_fence);
  }
  if (SUCCEEDED(result)) {
    result = share_with_helper(session->output_fence.Get(), &init.output_fence);
  }
  if (FAILED(result)) return fail("Sharing objects with the helper", result);
  HANDLE helper_timing_mapping = nullptr;
  if (DuplicateHandle(GetCurrentProcess(), timing_mapping.Get(), session->process.Get(), &helper_timing_mapping, 0u,
                      FALSE, DUPLICATE_SAME_ACCESS)
      == 0) {
    return fail_win32("Sharing the timing memory");
  }
  init.timing_mapping = reinterpret_cast<uintptr_t>(helper_timing_mapping);

  // The pipe has room for the message, so this does not wait for the helper.
  DWORD written_size = 0u;
  if (WriteFile(session->pipe.Get(), &init, sizeof(init), &written_size, nullptr) == 0) {
    return fail_win32("Sending the init message");
  }
  if (ResumeThread(main_thread.Get()) == static_cast<DWORD>(-1)) return fail_win32("Resuming the helper");
  // Last, because a running watchdog uses the session.
  session->watchdog.Attach(CreateThread(nullptr, 0u, WatchSession, session, 0u, nullptr));
  if (!session->watchdog.IsValid()) return fail_win32("Watchdog creation");

  bridge_state.session = session;
  bridge_state.status = SessionStatus::STARTING;
  return false;
}

static D3D12_RESOURCE_BARRIER MakeTransition(ID3D12Resource* resource,
                                             D3D12_RESOURCE_STATES before,
                                             D3D12_RESOURCE_STATES after) {
  return {
      .Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
      .Transition = {
          .pResource = resource,
          .Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
          .StateBefore = before,
          .StateAfter = after,
      },
  };
}

// Leaves the Scene Buffer in COPY_SOURCE until RecordOutput. depth_buffer is null, or an R24G8_TYPELESS texture with the
// size of the Scene Buffer whose depth plane is in depth_state. Changes the list's compute state and descriptor heaps.
static void RecordInput(ID3D12Device* device,
                        ID3D12GraphicsCommandList* list,
                        ID3D12Resource* scene_buffer,
                        D3D12_RESOURCE_STATES state,
                        ID3D12Resource* depth_buffer,
                        D3D12_RESOURCE_STATES depth_state,
                        uint32_t slot_index) {
  if (std::exchange(bridge_state.session->is_motion_target_open, false)) {
    const auto motion_barrier = MakeTransition(bridge_state.session->motion_texture.Get(),
                                               D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COMMON);
    list->ResourceBarrier(1u, &motion_barrier);
  }
  auto* input_texture = bridge_state.session->input_texture.Get();
  const std::array<D3D12_RESOURCE_BARRIER, 2u> barriers = {
      MakeTransition(input_texture, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST),
      MakeTransition(scene_buffer, state, D3D12_RESOURCE_STATE_COPY_SOURCE),
  };
  list->ResourceBarrier(static_cast<UINT>(barriers.size()), barriers.data());
  list->CopyResource(input_texture, scene_buffer);
  const auto input_barrier =
      MakeTransition(input_texture, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON);
  list->ResourceBarrier(1u, &input_barrier);
  if (depth_buffer == nullptr) return;

  const auto* session = bridge_state.session;
  const uint32_t descriptor_size = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
  const uint32_t first_descriptor = slot_index * 2u;
  auto cpu_handle = session->depth_copy_heap->GetCPUDescriptorHandleForHeapStart();
  cpu_handle.ptr += static_cast<SIZE_T>(first_descriptor) * descriptor_size;
  const D3D12_SHADER_RESOURCE_VIEW_DESC srv_desc = {
      .Format = DXGI_FORMAT_R24_UNORM_X8_TYPELESS,
      .ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D,
      .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING,
      .Texture2D = {.MipLevels = 1u},
  };
  device->CreateShaderResourceView(depth_buffer, &srv_desc, cpu_handle);
  cpu_handle.ptr += descriptor_size;
  const D3D12_UNORDERED_ACCESS_VIEW_DESC uav_desc = {
      .Format = DXGI_FORMAT_R32_FLOAT,
      .ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D,
  };
  device->CreateUnorderedAccessView(session->depth_texture.Get(), nullptr, &uav_desc, cpu_handle);

  std::array<D3D12_RESOURCE_BARRIER, 2u> depth_barriers = {
      MakeTransition(session->depth_texture.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS),
      MakeTransition(depth_buffer, depth_state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
  };
  // The depth plane only. The stencil plane stays in the game's state.
  depth_barriers[1].Transition.Subresource = 0u;
  // The depth buffer needs no transition when compute shaders can already read it.
  const bool is_depth_readable = (depth_state & D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE) != 0;
  const UINT depth_barrier_count = (is_depth_readable ? 1u : 2u);
  list->ResourceBarrier(depth_barrier_count, depth_barriers.data());

  ID3D12DescriptorHeap* const heaps[] = {session->depth_copy_heap.Get()};
  list->SetDescriptorHeaps(1u, heaps);
  list->SetComputeRootSignature(session->depth_copy_root_signature.Get());
  list->SetPipelineState(session->depth_copy_pipeline.Get());
  const std::array<uint32_t, 2u> size = {session->width, session->height};
  list->SetComputeRoot32BitConstants(0u, static_cast<UINT>(size.size()), size.data(), 0u);
  auto gpu_handle = session->depth_copy_heap->GetGPUDescriptorHandleForHeapStart();
  gpu_handle.ptr += static_cast<UINT64>(first_descriptor) * descriptor_size;
  list->SetComputeRootDescriptorTable(1u, gpu_handle);
  gpu_handle.ptr += descriptor_size;
  list->SetComputeRootDescriptorTable(2u, gpu_handle);
  list->Dispatch((session->width + 7u) / 8u, (session->height + 7u) / 8u, 1u);

  for (auto& barrier : depth_barriers) {
    std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
  }
  list->ResourceBarrier(depth_barrier_count, depth_barriers.data());
}

// Call after submitting the list with the input copy. Fills in the frame value. Returns false when the output must not
// be used.
static bool SubmitFrame(ID3D12CommandQueue* queue, const ffxi_helper::FrameMessage& frame) {
  auto* session = bridge_state.session;
  // Held until the wait is queued: either this sees that the helper died, or the watchdog's signal comes later and
  // releases the wait.
  const std::unique_lock lock(session->mutex);
  const uint64_t completed_value = session->output_fence->GetCompletedValue();
  if (session->dead || completed_value == UINT64_MAX) return false;
  const uint64_t frame_value = session->last_frame_value + 1u;
  if (frame_value - completed_value > MAX_PENDING_FRAMES) return false;
  if (FAILED(queue->Signal(session->input_fence.Get(), frame_value))) return false;
  ffxi_helper::FrameMessage message = frame;
  message.frame_value = frame_value;
  DWORD written_size = 0u;
  if (WriteFile(session->pipe.Get(), &message, sizeof(message), &written_size, nullptr) == 0) {
    // Makes the watchdog report the failure if the process still exists.
    TerminateProcess(session->process.Get(), 1u);
    return false;
  }
  session->last_frame_value = frame_value;
  return SUCCEEDED(queue->Wait(session->output_fence.Get(), frame_value));
}

// Returns the Scene Buffer to its original state, first replacing its content when the frame was submitted.
static void RecordOutput(ID3D12GraphicsCommandList* list,
                         ID3D12Resource* scene_buffer,
                         D3D12_RESOURCE_STATES state,
                         bool is_submitted) {
  auto scene_state = D3D12_RESOURCE_STATE_COPY_SOURCE;
  if (is_submitted) {
    auto* output_texture = bridge_state.session->output_texture.Get();
    const std::array<D3D12_RESOURCE_BARRIER, 2u> barriers = {
        MakeTransition(output_texture, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE),
        MakeTransition(scene_buffer, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COPY_DEST),
    };
    list->ResourceBarrier(static_cast<UINT>(barriers.size()), barriers.data());
    list->CopyResource(scene_buffer, output_texture);
    const auto output_barrier =
        MakeTransition(output_texture, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
    list->ResourceBarrier(1u, &output_barrier);
    scene_state = D3D12_RESOURCE_STATE_COPY_DEST;
  }
  const auto scene_barrier = MakeTransition(scene_buffer, scene_state, state);
  list->ResourceBarrier(1u, &scene_barrier);
}

}  // namespace ffxi_helper_bridge
