/*
 * Copyright (C) 2026 Carlos Lopez
 * SPDX-License-Identifier: MIT
 */

#include <d3d12.h>
#include <d3dcompiler.h>
#include <dxgi1_6.h>
#include <windows.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "./protocol.h"
#include "./shaders.hpp"

namespace {

using Microsoft::WRL::ComPtr;

constexpr uint32_t ALLOCATOR_RING_SIZE = 4u;
constexpr DWORD ALLOCATOR_WAIT_TIMEOUT_MS = 5000u;
constexpr DWORD EXIT_WAIT_TIMEOUT_MS = 1000u;
constexpr double CAMERA_CUT_DISTANCE = 25.;
constexpr double CAMERA_CUT_FORWARD_DOT = 0.5;
constexpr double PROJECTION_CHANGE_THRESHOLD = 1e-3;

// Never rewritten after creation, so every frame in flight can use them.
enum DescriptorIndex : uint32_t {
  DESCRIPTOR_INDEX_DEPTH_SRV,
  DESCRIPTOR_INDEX_MOTION_SRV,
  DESCRIPTOR_INDEX_MOTION_UAV,
  DESCRIPTOR_INDEX_OUTPUT_UAV,
  DESCRIPTOR_INDEX_COUNT,
};

// Row-major storage for column vectors, like FrameMessage.
using Matrix = std::array<double, 16u>;
constexpr Matrix IDENTITY = {1., 0., 0., 0., 0., 1., 0., 0., 0., 0., 1., 0., 0., 0., 0., 1.};

struct AllocatorSlot {
  ComPtr<ID3D12CommandAllocator> allocator;
  uint64_t frame_value = 0u;
};

struct Camera {
  Matrix view;
  Matrix projection;
  Matrix view_inverse;
};

// Layout of b0 in shaders.hpp.
struct ShaderConstants {
  std::array<float, 16u> reproj;
  std::array<float, 2u> size;
  std::array<float, 2u> jitter;
};
static_assert(sizeof(ShaderConstants) == 80u);

}  // namespace

// Writes the shared output texture once per FrameMessage read from standard input.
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
  // The version comes first, because the size of the rest depends on it.
  if (const DWORD error = read_message(&init.version, sizeof(init.version)); error != ERROR_SUCCESS) {
    return fail("Reading the protocol version", HRESULT_FROM_WIN32(error));
  }
  if (init.version != ffxi_helper::PROTOCOL_VERSION) {
    log(std::format("Protocol version {} does not match {}. Use the addon and helper from the same build.",
                    init.version, ffxi_helper::PROTOCOL_VERSION));
    return 1;
  }
  if (const DWORD error = read_message(reinterpret_cast<uint8_t*>(&init) + sizeof(init.version),
                                       sizeof(init) - sizeof(init.version));
      error != ERROR_SUCCESS) {
    return fail("Reading the init message", HRESULT_FROM_WIN32(error));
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
  ComPtr<ID3D12Resource> depth_texture;
  result = open_shared(init.depth_texture, depth_texture.GetAddressOf());
  if (FAILED(result)) return fail("Opening the depth texture", result);

  const auto texture_desc = input_texture->GetDesc();
  const auto width = static_cast<uint32_t>(texture_desc.Width);
  const uint32_t height = texture_desc.Height;
  const D3D12_HEAP_PROPERTIES default_heap = {.Type = D3D12_HEAP_TYPE_DEFAULT};
  const D3D12_RESOURCE_DESC motion_desc = {
      .Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
      .Width = width,
      .Height = height,
      .DepthOrArraySize = 1u,
      .MipLevels = 1u,
      .Format = DXGI_FORMAT_R16G16_FLOAT,
      .SampleDesc = {.Count = 1u},
      .Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
  };
  ComPtr<ID3D12Resource> motion_texture;
  result = device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &motion_desc,
                                           D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, nullptr,
                                           IID_PPV_ARGS(&motion_texture));
  if (FAILED(result)) return fail("Motion texture creation", result);

  const D3D12_DESCRIPTOR_HEAP_DESC descriptor_heap_desc = {
      .Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV,
      .NumDescriptors = DESCRIPTOR_INDEX_COUNT,
      .Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE,
  };
  ComPtr<ID3D12DescriptorHeap> descriptor_heap;
  result = device->CreateDescriptorHeap(&descriptor_heap_desc, IID_PPV_ARGS(&descriptor_heap));
  if (FAILED(result)) return fail("Descriptor heap creation", result);
  const uint32_t descriptor_size = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
  const auto get_cpu_descriptor = [&](DescriptorIndex index) -> D3D12_CPU_DESCRIPTOR_HANDLE {
    return {descriptor_heap->GetCPUDescriptorHandleForHeapStart().ptr + (static_cast<SIZE_T>(index) * descriptor_size)};
  };
  // Null descriptions use the format of each texture.
  device->CreateShaderResourceView(depth_texture.Get(), nullptr, get_cpu_descriptor(DESCRIPTOR_INDEX_DEPTH_SRV));
  device->CreateShaderResourceView(motion_texture.Get(), nullptr, get_cpu_descriptor(DESCRIPTOR_INDEX_MOTION_SRV));
  device->CreateUnorderedAccessView(motion_texture.Get(), nullptr, nullptr,
                                    get_cpu_descriptor(DESCRIPTOR_INDEX_MOTION_UAV));
  device->CreateUnorderedAccessView(output_texture.Get(), nullptr, nullptr,
                                    get_cpu_descriptor(DESCRIPTOR_INDEX_OUTPUT_UAV));

  const D3D12_DESCRIPTOR_RANGE srv_range = {
      .RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV,
      .NumDescriptors = 1u,
  };
  const D3D12_DESCRIPTOR_RANGE uav_range = {
      .RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV,
      .NumDescriptors = 1u,
  };
  const std::array<D3D12_ROOT_PARAMETER, 3u> root_parameters = {{
      {
          .ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS,
          .Constants = {.Num32BitValues = sizeof(ShaderConstants) / sizeof(uint32_t)},
      },
      {
          .ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE,
          .DescriptorTable = {.NumDescriptorRanges = 1u, .pDescriptorRanges = &srv_range},
      },
      {
          .ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE,
          .DescriptorTable = {.NumDescriptorRanges = 1u, .pDescriptorRanges = &uav_range},
      },
  }};
  const D3D12_ROOT_SIGNATURE_DESC root_signature_desc = {
      .NumParameters = static_cast<UINT>(root_parameters.size()),
      .pParameters = root_parameters.data(),
  };
  ComPtr<ID3DBlob> root_signature_blob;
  result = D3D12SerializeRootSignature(&root_signature_desc, D3D_ROOT_SIGNATURE_VERSION_1, &root_signature_blob,
                                       nullptr);
  ComPtr<ID3D12RootSignature> root_signature;
  if (SUCCEEDED(result)) {
    result = device->CreateRootSignature(0u, root_signature_blob->GetBufferPointer(),
                                         root_signature_blob->GetBufferSize(), IID_PPV_ARGS(&root_signature));
  }
  if (FAILED(result)) return fail("Root signature creation", result);

  const auto create_pipeline = [&](std::string_view source, ComPtr<ID3D12PipelineState>* pipeline) -> HRESULT {
    ComPtr<ID3DBlob> shader;
    ComPtr<ID3DBlob> errors;
    // Strictness keeps the shaders' handling of non-finite values.
    constexpr UINT COMPILE_FLAGS = D3DCOMPILE_OPTIMIZATION_LEVEL3 | D3DCOMPILE_IEEE_STRICTNESS;
    const HRESULT compile_result = D3DCompile(source.data(), source.size(), nullptr, nullptr, nullptr, "main",
                                              "cs_5_1", COMPILE_FLAGS, 0u, &shader, &errors);
    if (FAILED(compile_result)) {
      if (errors != nullptr) {
        log(static_cast<const char*>(errors->GetBufferPointer()));
      }
      return compile_result;
    }
    const D3D12_COMPUTE_PIPELINE_STATE_DESC pipeline_desc = {
        .pRootSignature = root_signature.Get(),
        .CS = {.pShaderBytecode = shader->GetBufferPointer(), .BytecodeLength = shader->GetBufferSize()},
    };
    return device->CreateComputePipelineState(&pipeline_desc, IID_PPV_ARGS(pipeline->ReleaseAndGetAddressOf()));
  };
  ComPtr<ID3D12PipelineState> motion_vectors_pipeline;
  result = create_pipeline(ffxi_helper::MOTION_VECTORS_CS, &motion_vectors_pipeline);
  if (FAILED(result)) return fail("Motion vector pipeline creation", result);
  ComPtr<ID3D12PipelineState> debug_depth_pipeline;
  result = create_pipeline(ffxi_helper::DEBUG_DEPTH_CS, &debug_depth_pipeline);
  if (FAILED(result)) return fail("Depth debug pipeline creation", result);
  ComPtr<ID3D12PipelineState> debug_motion_pipeline;
  result = create_pipeline(ffxi_helper::DEBUG_MOTION_CS, &debug_motion_pipeline);
  if (FAILED(result)) return fail("Motion debug pipeline creation", result);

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

  const auto multiply = [](const Matrix& a, const Matrix& b) {
    Matrix product = {};
    for (size_t row = 0u; row < 4u; ++row) {
      for (size_t column = 0u; column < 4u; ++column) {
        for (size_t i = 0u; i < 4u; ++i) {
          product[(row * 4u) + column] += a[(row * 4u) + i] * b[(i * 4u) + column];
        }
      }
    }
    return product;
  };
  // Gauss-Jordan elimination. A singular matrix gives non-finite values, which Motion Debug shows in white.
  const auto invert = [](Matrix matrix) {
    Matrix inverse = IDENTITY;
    for (size_t column = 0u; column < 4u; ++column) {
      size_t pivot = column;
      for (size_t row = column + 1u; row < 4u; ++row) {
        if (std::abs(matrix[(row * 4u) + column]) > std::abs(matrix[(pivot * 4u) + column])) {
          pivot = row;
        }
      }
      for (size_t i = 0u; i < 4u; ++i) {
        std::swap(matrix[(pivot * 4u) + i], matrix[(column * 4u) + i]);
        std::swap(inverse[(pivot * 4u) + i], inverse[(column * 4u) + i]);
      }
      const double scale = 1. / matrix[(column * 4u) + column];
      for (size_t i = 0u; i < 4u; ++i) {
        matrix[(column * 4u) + i] *= scale;
        inverse[(column * 4u) + i] *= scale;
      }
      for (size_t row = 0u; row < 4u; ++row) {
        if (row == column) continue;
        const double factor = matrix[(row * 4u) + column];
        for (size_t i = 0u; i < 4u; ++i) {
          matrix[(row * 4u) + i] -= factor * matrix[(column * 4u) + i];
          inverse[(row * 4u) + i] -= factor * inverse[(column * 4u) + i];
        }
      }
    }
    return inverse;
  };
  const auto make_transition = [](const ComPtr<ID3D12Resource>& resource, D3D12_RESOURCE_STATES before,
                                  D3D12_RESOURCE_STATES after) -> D3D12_RESOURCE_BARRIER {
    return {
        .Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
        .Transition = {
            .pResource = resource.Get(),
            .Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
            .StateBefore = before,
            .StateAfter = after,
        },
    };
  };
  const auto dispatch = [&](const ComPtr<ID3D12PipelineState>& pipeline, DescriptorIndex srv, DescriptorIndex uav) {
    const auto gpu_start = descriptor_heap->GetGPUDescriptorHandleForHeapStart();
    list->SetPipelineState(pipeline.Get());
    list->SetComputeRootDescriptorTable(1u, {gpu_start.ptr + (static_cast<UINT64>(srv) * descriptor_size)});
    list->SetComputeRootDescriptorTable(2u, {gpu_start.ptr + (static_cast<UINT64>(uav) * descriptor_size)});
    list->Dispatch((width + 7u) / 8u, (height + 7u) / 8u, 1u);
  };

  result = output_fence->Signal(ffxi_helper::READY_FENCE_VALUE);
  if (FAILED(result)) return fail("Ready signal", result);
  log(std::format("Ready, {}x{}.", width, height));

  // The camera of the last frame when it can be used for motion vectors.
  std::optional<Camera> previous_camera;
  uint64_t last_frame_value = ffxi_helper::FIRST_FRAME_FENCE_VALUE - 1u;
  for (uint32_t slot_index = 0u;; slot_index = (slot_index + 1u) % ALLOCATOR_RING_SIZE) {
    ffxi_helper::FrameMessage frame = {};
    const DWORD error = read_message(&frame, sizeof(frame));
    if (error == ERROR_HANDLE_EOF) break;
    if (error != ERROR_SUCCESS) return fail("Reading a frame message", HRESULT_FROM_WIN32(error));
    if (frame.frame_value <= last_frame_value) return fail("Checking a frame value", E_INVALIDARG);

    // Without all inputs, or in a mode this build does not support, the frame passes through unchanged.
    constexpr uint32_t REQUIRED_FLAGS = ffxi_helper::FRAME_FLAG_HAS_CAMERA | ffxi_helper::FRAME_FLAG_HAS_DEPTH;
    auto mode = static_cast<ffxi_helper::HelperMode>(frame.mode);
    if ((frame.flags & REQUIRED_FLAGS) != REQUIRED_FLAGS
        || (mode != ffxi_helper::HelperMode::DEBUG_DEPTH && mode != ffxi_helper::HelperMode::DEBUG_MOTION)) {
      mode = ffxi_helper::HelperMode::COPY;
    }

    ShaderConstants constants = {
        .size = {static_cast<float>(width), static_cast<float>(height)},
        .jitter = {frame.jitter_x, frame.jitter_y},
    };
    if (mode == ffxi_helper::HelperMode::DEBUG_MOTION) {
      Camera camera = {};
      std::ranges::copy(frame.view, camera.view.begin());
      std::ranges::copy(frame.projection, camera.projection.begin());
      camera.view_inverse = invert(camera.view);
      bool is_reset = !previous_camera.has_value() || (frame.flags & ffxi_helper::FRAME_FLAG_RESET_HISTORY) != 0u
                      || frame.frame_value != last_frame_value + 1u;
      if (!is_reset) {
        const auto& [previous_view, previous_projection, previous_view_inverse] = *previous_camera;
        const double distance = std::hypot(camera.view_inverse[3] - previous_view_inverse[3],
                                           camera.view_inverse[7] - previous_view_inverse[7],
                                           camera.view_inverse[11] - previous_view_inverse[11]);
        // The third view row is the backward direction, so the signs cancel out.
        const double forward_dot = (camera.view[8] * previous_view[8]) + (camera.view[9] * previous_view[9])
                                   + (camera.view[10] * previous_view[10]);
        const double forward_lengths = std::hypot(camera.view[8], camera.view[9], camera.view[10])
                                       * std::hypot(previous_view[8], previous_view[9], previous_view[10]);
        is_reset = distance > CAMERA_CUT_DISTANCE || forward_dot < CAMERA_CUT_FORWARD_DOT * forward_lengths
                   || std::abs(camera.projection[0] - previous_projection[0]) > PROJECTION_CHANGE_THRESHOLD
                   || std::abs(camera.projection[5] - previous_projection[5]) > PROJECTION_CHANGE_THRESHOLD;
      }
      Matrix reproj = IDENTITY;
      if (!is_reset) {
        // Joining the views first cancels large world coordinates.
        const Matrix view_to_previous_view = multiply(previous_camera->view, camera.view_inverse);
        reproj = multiply(previous_camera->projection, multiply(view_to_previous_view, invert(camera.projection)));
      }
      std::ranges::transform(reproj, constants.reproj.begin(), [](double value) { return static_cast<float>(value); });
      previous_camera = camera;
    } else {
      // Also starts a new history after a mode switch.
      previous_camera.reset();
    }

    auto& slot = slots[slot_index];
    result = wait_for_frame(slot.frame_value, ALLOCATOR_WAIT_TIMEOUT_MS);
    if (FAILED(result)) return fail("Waiting for a command allocator", result);
    result = slot.allocator->Reset();
    if (FAILED(result)) return fail("Command allocator reset", result);
    result = list->Reset(slot.allocator.Get(), nullptr);
    if (FAILED(result)) return fail("Command list reset", result);

    // Shared textures are in COMMON whenever the other process can use them.
    const bool is_copy = (mode == ffxi_helper::HelperMode::COPY);
    std::array<D3D12_RESOURCE_BARRIER, 2u> barriers = {
        make_transition((is_copy ? input_texture : depth_texture), D3D12_RESOURCE_STATE_COMMON,
                        (is_copy ? D3D12_RESOURCE_STATE_COPY_SOURCE : D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE)),
        make_transition(output_texture, D3D12_RESOURCE_STATE_COMMON,
                        (is_copy ? D3D12_RESOURCE_STATE_COPY_DEST : D3D12_RESOURCE_STATE_UNORDERED_ACCESS)),
    };
    list->ResourceBarrier(static_cast<UINT>(barriers.size()), barriers.data());
    if (is_copy) {
      list->CopyResource(output_texture.Get(), input_texture.Get());
    } else {
      ID3D12DescriptorHeap* const heaps[] = {descriptor_heap.Get()};
      list->SetDescriptorHeaps(1u, heaps);
      list->SetComputeRootSignature(root_signature.Get());
      list->SetComputeRoot32BitConstants(0u, sizeof(constants) / sizeof(uint32_t), &constants, 0u);
      if (mode == ffxi_helper::HelperMode::DEBUG_MOTION) {
        auto motion_barrier = make_transition(motion_texture, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                                              D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        list->ResourceBarrier(1u, &motion_barrier);
        dispatch(motion_vectors_pipeline, DESCRIPTOR_INDEX_DEPTH_SRV, DESCRIPTOR_INDEX_MOTION_UAV);
        std::swap(motion_barrier.Transition.StateBefore, motion_barrier.Transition.StateAfter);
        list->ResourceBarrier(1u, &motion_barrier);
        dispatch(debug_motion_pipeline, DESCRIPTOR_INDEX_MOTION_SRV, DESCRIPTOR_INDEX_OUTPUT_UAV);
      } else {
        dispatch(debug_depth_pipeline, DESCRIPTOR_INDEX_DEPTH_SRV, DESCRIPTOR_INDEX_OUTPUT_UAV);
      }
    }
    for (auto& barrier : barriers) {
      std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
    }
    list->ResourceBarrier(static_cast<UINT>(barriers.size()), barriers.data());
    result = list->Close();
    if (FAILED(result)) return fail("Command list close", result);

    result = queue->Wait(input_fence.Get(), frame.frame_value);
    if (FAILED(result)) return fail("Input fence wait", result);
    ID3D12CommandList* const submitted_lists[] = {list.Get()};
    queue->ExecuteCommandLists(1u, submitted_lists);
    result = queue->Signal(output_fence.Get(), frame.frame_value);
    if (FAILED(result)) return fail("Output fence signal", result);
    slot.frame_value = frame.frame_value;
    last_frame_value = frame.frame_value;
  }

  if (last_frame_value >= ffxi_helper::FIRST_FRAME_FENCE_VALUE) {
    result = wait_for_frame(last_frame_value, EXIT_WAIT_TIMEOUT_MS);
    if (FAILED(result)) {
      log(std::format("The last frame did not finish before exit, HRESULT={:#010x}.", static_cast<uint32_t>(result)));
    }
  }
  log("The addon closed the pipe. Exiting.");
  return 0;
}
