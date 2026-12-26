/*
 * Copyright (C) 2026 Carlos Lopez
 * SPDX-License-Identifier: MIT
 */

#include <d3d12.h>
#include <dxgi1_6.h>
#include <windows.h>
#include <wrl/client.h>

#include <array>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <string>
#include <string_view>
#include <utility>

#include "./protocol.h"

namespace {

using Microsoft::WRL::ComPtr;

constexpr uint32_t ALLOCATOR_RING_SIZE = 4u;
constexpr DWORD ALLOCATOR_WAIT_TIMEOUT_MS = 5000u;
constexpr DWORD EXIT_WAIT_TIMEOUT_MS = 1000u;

struct AllocatorSlot {
  ComPtr<ID3D12CommandAllocator> allocator;
  uint64_t frame_value = 0u;
};

}  // namespace

// Copies the shared input texture to the shared output texture once per frame value read from standard input.
int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
  // The game folder holds 32-bit graphics DLLs with system names.
  SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32);

  std::wstring module_path(32768u, L'\0');
  module_path.resize(GetModuleFileNameW(nullptr, module_path.data(), static_cast<DWORD>(module_path.size())));
  std::ofstream log_file(std::filesystem::path(module_path).replace_filename(ffxi_helper::LOG_NAME), std::ios::trunc);
  const auto log = [&log_file](std::string_view message) { log_file << message << std::endl; };

  ComPtr<ID3D12Fence> output_fence;
  const auto fail = [&](std::string_view operation, HRESULT result) {
    log(std::format("{} failed, HRESULT={:#010x}.", operation, static_cast<uint32_t>(result)));
    if (output_fence != nullptr) {
      output_fence->Signal(UINT64_MAX);
    }
    return 1;
  };

  // Returns ERROR_HANDLE_EOF when the addon closed the pipe between two messages.
  const HANDLE input = GetStdHandle(STD_INPUT_HANDLE);
  const auto read_message = [input](void* data, DWORD size) -> DWORD {
    DWORD offset = 0u;
    while (offset < size) {
      DWORD read_size = 0u;
      if (ReadFile(input, static_cast<uint8_t*>(data) + offset, size - offset, &read_size, nullptr) == 0) {
        const DWORD error = GetLastError();
        if (error != ERROR_BROKEN_PIPE) return error;
        return (offset == 0u ? ERROR_HANDLE_EOF : ERROR_INVALID_DATA);
      }
      offset += read_size;
    }
    return ERROR_SUCCESS;
  };

  ffxi_helper::InitMessage init = {};
  if (const DWORD error = read_message(&init, sizeof(init)); error != ERROR_SUCCESS) {
    return fail("Reading the init message", HRESULT_FROM_WIN32(error));
  }
  if (init.version != ffxi_helper::PROTOCOL_VERSION) {
    log(std::format("Protocol version {} does not match {}. Use the addon and helper from the same build.",
                    init.version, ffxi_helper::PROTOCOL_VERSION));
    return 1;
  }

  ComPtr<IDXGIFactory4> factory;
  HRESULT result = CreateDXGIFactory2(0u, IID_PPV_ARGS(&factory));
  if (FAILED(result)) return fail("DXGI factory creation", result);
  ComPtr<IDXGIAdapter1> adapter;
  result = factory->EnumAdapterByLuid({.LowPart = init.adapter_luid_low, .HighPart = init.adapter_luid_high},
                                      IID_PPV_ARGS(&adapter));
  if (FAILED(result)) return fail("Adapter lookup", result);
  ComPtr<ID3D12Device> device;
  result = D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&device));
  if (FAILED(result)) return fail("Device creation", result);

  const auto open_shared = [&device](uint64_t handle_value, auto* object) {
    const auto handle = reinterpret_cast<HANDLE>(handle_value);
    const HRESULT open_result = device->OpenSharedHandle(handle, IID_PPV_ARGS(object));
    CloseHandle(handle);
    return open_result;
  };
  // The output fence comes first, so that a later failure can release the game's queue.
  result = open_shared(init.output_fence, output_fence.GetAddressOf());
  if (FAILED(result)) return fail("Opening the output fence", result);
  ComPtr<ID3D12Fence> input_fence;
  result = open_shared(init.input_fence, input_fence.GetAddressOf());
  if (FAILED(result)) return fail("Opening the input fence", result);
  ComPtr<ID3D12Resource> input_texture;
  result = open_shared(init.input_texture, input_texture.GetAddressOf());
  if (FAILED(result)) return fail("Opening the input texture", result);
  ComPtr<ID3D12Resource> output_texture;
  result = open_shared(init.output_texture, output_texture.GetAddressOf());
  if (FAILED(result)) return fail("Opening the output texture", result);

  const D3D12_COMMAND_QUEUE_DESC queue_desc = {
      .Type = D3D12_COMMAND_LIST_TYPE_DIRECT,
      .Priority = D3D12_COMMAND_QUEUE_PRIORITY_HIGH,
  };
  ComPtr<ID3D12CommandQueue> queue;
  result = device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue));
  if (FAILED(result)) return fail("Queue creation", result);
  std::array<AllocatorSlot, ALLOCATOR_RING_SIZE> slots;
  for (auto& slot : slots) {
    result = device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&slot.allocator));
    if (FAILED(result)) return fail("Command allocator creation", result);
  }
  ComPtr<ID3D12GraphicsCommandList> list;
  result = device->CreateCommandList(0u, D3D12_COMMAND_LIST_TYPE_DIRECT, slots[0].allocator.Get(), nullptr,
                                     IID_PPV_ARGS(&list));
  if (SUCCEEDED(result)) {
    result = list->Close();
  }
  if (FAILED(result)) return fail("Command list creation", result);
  const HANDLE fence_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  if (fence_event == nullptr) return fail("Event creation", HRESULT_FROM_WIN32(GetLastError()));

  const auto wait_for_frame = [&](uint64_t value, DWORD timeout_ms) -> HRESULT {
    if (output_fence->GetCompletedValue() < value) {
      const HRESULT event_result = output_fence->SetEventOnCompletion(value, fence_event);
      if (FAILED(event_result)) return event_result;
      WaitForSingleObject(fence_event, timeout_ms);
    }
    const uint64_t completed_value = output_fence->GetCompletedValue();
    if (completed_value == UINT64_MAX) {
      const HRESULT removed_reason = device->GetDeviceRemovedReason();
      return (FAILED(removed_reason) ? removed_reason : E_ABORT);
    }
    return (completed_value >= value ? S_OK : HRESULT_FROM_WIN32(ERROR_TIMEOUT));
  };

  result = output_fence->Signal(ffxi_helper::READY_FENCE_VALUE);
  if (FAILED(result)) return fail("Ready signal", result);
  const auto texture_desc = input_texture->GetDesc();
  log(std::format("Ready, {}x{}.", texture_desc.Width, texture_desc.Height));

  uint64_t last_frame_value = ffxi_helper::READY_FENCE_VALUE;
  for (uint32_t slot_index = 0u;; slot_index = (slot_index + 1u) % ALLOCATOR_RING_SIZE) {
    uint64_t frame_value = 0u;
    const DWORD error = read_message(&frame_value, sizeof(frame_value));
    if (error == ERROR_HANDLE_EOF) break;
    if (error != ERROR_SUCCESS) return fail("Reading a frame value", HRESULT_FROM_WIN32(error));
    if (frame_value <= last_frame_value) return fail("Checking a frame value", E_INVALIDARG);

    auto& slot = slots[slot_index];
    result = wait_for_frame(slot.frame_value, ALLOCATOR_WAIT_TIMEOUT_MS);
    if (FAILED(result)) return fail("Waiting for a command allocator", result);
    result = slot.allocator->Reset();
    if (FAILED(result)) return fail("Command allocator reset", result);
    result = list->Reset(slot.allocator.Get(), nullptr);
    if (FAILED(result)) return fail("Command list reset", result);

    std::array<D3D12_RESOURCE_BARRIER, 2u> barriers = {{
        {
            .Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
            .Transition = {
                .pResource = input_texture.Get(),
                .Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                .StateBefore = D3D12_RESOURCE_STATE_COMMON,
                .StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE,
            },
        },
        {
            .Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
            .Transition = {
                .pResource = output_texture.Get(),
                .Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                .StateBefore = D3D12_RESOURCE_STATE_COMMON,
                .StateAfter = D3D12_RESOURCE_STATE_COPY_DEST,
            },
        },
    }};
    list->ResourceBarrier(static_cast<UINT>(barriers.size()), barriers.data());
    list->CopyResource(output_texture.Get(), input_texture.Get());
    for (auto& barrier : barriers) {
      std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
    }
    list->ResourceBarrier(static_cast<UINT>(barriers.size()), barriers.data());
    result = list->Close();
    if (FAILED(result)) return fail("Command list close", result);

    result = queue->Wait(input_fence.Get(), frame_value);
    if (FAILED(result)) return fail("Input fence wait", result);
    ID3D12CommandList* const submitted_lists[] = {list.Get()};
    queue->ExecuteCommandLists(1u, submitted_lists);
    result = queue->Signal(output_fence.Get(), frame_value);
    if (FAILED(result)) return fail("Output fence signal", result);
    slot.frame_value = frame_value;
    last_frame_value = frame_value;
  }

  result = wait_for_frame(last_frame_value, EXIT_WAIT_TIMEOUT_MS);
  if (FAILED(result)) {
    log(std::format("The last frame did not finish before exit, HRESULT={:#010x}.", static_cast<uint32_t>(result)));
  }
  log("The addon closed the pipe. Exiting.");
  return 0;
}
