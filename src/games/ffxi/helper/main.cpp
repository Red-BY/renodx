/*
 * Copyright (C) 2026 Carlos Lopez
 * SPDX-License-Identifier: MIT
 */

#include <d3d12.h>
#include <d3dcompiler.h>
#include <dxgi1_6.h>
#include <shlobj.h>
#include <windows.h>
#include <wrl/client.h>

#include <nvsdk_ngx.h>
#include <nvsdk_ngx_helpers.h>

#include <dx12/ffx_api_dx12.h>
#include <ffx_upscale.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "./protocol.h"
#include "./shaders.hpp"

namespace {

using Microsoft::WRL::ComPtr;

constexpr uint32_t ALLOCATOR_RING_SIZE = 4u;
constexpr DWORD ALLOCATOR_WAIT_TIMEOUT_MS = 5000u;
constexpr DWORD EXIT_WAIT_TIMEOUT_MS = 1000u;
// Identifies this program to NGX. Not registered with NVIDIA.
constexpr char NGX_PROJECT_ID[] = "7c1b0a52-93de-4f0b-8e64-2d5a7f3c9b18";
constexpr double CAMERA_CUT_DISTANCE = 25.;
constexpr double CAMERA_CUT_FORWARD_DOT = 0.5;
constexpr double PROJECTION_CHANGE_THRESHOLD = 1e-3;

// NVIDIA numbers its presets consecutively, so these also check E, whose name is deprecated.
static_assert(static_cast<uint32_t>(NVSDK_NGX_DLSS_Hint_Render_Preset_Default) == 0u);
static_assert(static_cast<uint32_t>(NVSDK_NGX_DLSS_Hint_Render_Preset_F)
              == static_cast<uint32_t>(ffxi_helper::DlssPreset::F));
static_assert(static_cast<uint32_t>(NVSDK_NGX_DLSS_Hint_Render_Preset_J)
              == static_cast<uint32_t>(ffxi_helper::DlssPreset::J));
static_assert(static_cast<uint32_t>(NVSDK_NGX_DLSS_Hint_Render_Preset_K)
              == static_cast<uint32_t>(ffxi_helper::DlssPreset::K));
static_assert(static_cast<uint32_t>(NVSDK_NGX_DLSS_Hint_Render_Preset_L)
              == static_cast<uint32_t>(ffxi_helper::DlssPreset::L));
static_assert(static_cast<uint32_t>(NVSDK_NGX_DLSS_Hint_Render_Preset_M)
              == static_cast<uint32_t>(ffxi_helper::DlssPreset::M));

// Never rewritten after creation, so every frame in flight can use them.
enum DescriptorIndex : uint32_t {
  DESCRIPTOR_INDEX_DEPTH_SRV,
  DESCRIPTOR_INDEX_MOTION_SRV,
  DESCRIPTOR_INDEX_MOTION_UAV,
  DESCRIPTOR_INDEX_OUTPUT_UAV,
  DESCRIPTOR_INDEX_INPUT_SRV,
  DESCRIPTOR_INDEX_UPSCALER_INPUT_UAV,
  DESCRIPTOR_INDEX_UPSCALER_OUTPUT_SRV,
  DESCRIPTOR_INDEX_OBJECT_MOTION_SRV,
  DESCRIPTOR_INDEX_COUNT,
};

enum TimestampIndex : uint32_t {
  TIMESTAMP_INDEX_BEGIN,
  TIMESTAMP_INDEX_MOTION_VECTORS_END,
  TIMESTAMP_INDEX_DECODE_END,
  TIMESTAMP_INDEX_UPSCALER_END,
  TIMESTAMP_INDEX_END,
  TIMESTAMP_INDEX_COUNT,
};

// Row-major storage for column vectors, like FrameMessage.
using Matrix = std::array<double, 16u>;
constexpr Matrix IDENTITY = {1., 0., 0., 0., 0., 1., 0., 0., 0., 0., 1., 0., 0., 0., 0., 1.};

struct AllocatorSlot {
  ComPtr<ID3D12CommandAllocator> allocator;
  uint64_t frame_value = 0u;
  bool has_timestamps = false;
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
  uint32_t use_object_motion;
  std::array<uint32_t, 3u> padding;
};
static_assert(sizeof(ShaderConstants) == 96u);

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
  // Written by the game's scene draws.
  ComPtr<ID3D12Resource> object_motion_texture;
  result = open_shared(init.motion_texture, object_motion_texture.GetAddressOf());
  if (FAILED(result)) return fail("Opening the object motion texture", result);
  const auto timing_mapping = reinterpret_cast<HANDLE>(init.timing_mapping);
  auto* frame_timing = static_cast<ffxi_helper::FrameTiming*>(
      MapViewOfFile(timing_mapping, FILE_MAP_WRITE, 0u, 0u, sizeof(ffxi_helper::FrameTiming)));
  if (frame_timing == nullptr) return fail("Timing memory mapping", HRESULT_FROM_WIN32(GetLastError()));
  CloseHandle(timing_mapping);

  const auto texture_desc = input_texture->GetDesc();
  const auto width = static_cast<uint32_t>(texture_desc.Width);
  const uint32_t height = texture_desc.Height;
  const D3D12_HEAP_PROPERTIES default_heap = {.Type = D3D12_HEAP_TYPE_DEFAULT};
  D3D12_RESOURCE_DESC work_texture_desc = {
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
  result = device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &work_texture_desc,
                                           D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, nullptr,
                                           IID_PPV_ARGS(&motion_texture));
  if (FAILED(result)) return fail("Motion texture creation", result);
  // The scene in linear color, before and after the upscaler.
  work_texture_desc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
  ComPtr<ID3D12Resource> upscaler_input_texture;
  result = device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &work_texture_desc,
                                           D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, nullptr,
                                           IID_PPV_ARGS(&upscaler_input_texture));
  if (FAILED(result)) return fail("DLSS input texture creation", result);
  ComPtr<ID3D12Resource> upscaler_output_texture;
  result = device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &work_texture_desc,
                                           D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr,
                                           IID_PPV_ARGS(&upscaler_output_texture));
  if (FAILED(result)) return fail("DLSS output texture creation", result);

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
  device->CreateShaderResourceView(input_texture.Get(), nullptr, get_cpu_descriptor(DESCRIPTOR_INDEX_INPUT_SRV));
  device->CreateUnorderedAccessView(upscaler_input_texture.Get(), nullptr, nullptr,
                                    get_cpu_descriptor(DESCRIPTOR_INDEX_UPSCALER_INPUT_UAV));
  device->CreateShaderResourceView(upscaler_output_texture.Get(), nullptr,
                                   get_cpu_descriptor(DESCRIPTOR_INDEX_UPSCALER_OUTPUT_SRV));
  device->CreateShaderResourceView(object_motion_texture.Get(), nullptr,
                                   get_cpu_descriptor(DESCRIPTOR_INDEX_OBJECT_MOTION_SRV));

  const D3D12_DESCRIPTOR_RANGE srv_range = {
      .RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV,
      .NumDescriptors = 1u,
  };
  const D3D12_DESCRIPTOR_RANGE uav_range = {
      .RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV,
      .NumDescriptors = 1u,
  };
  const D3D12_DESCRIPTOR_RANGE second_srv_range = {
      .RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV,
      .NumDescriptors = 1u,
      .BaseShaderRegister = 1u,
  };
  const std::array<D3D12_ROOT_PARAMETER, 4u> root_parameters = {{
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
      {
          .ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE,
          .DescriptorTable = {.NumDescriptorRanges = 1u, .pDescriptorRanges = &second_srv_range},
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

  const auto create_pipeline = [&](std::string_view main_source, ComPtr<ID3D12PipelineState>* pipeline) -> HRESULT {
    const std::string source = std::string(ffxi_helper::COMMON_HLSL).append(main_source);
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
  ComPtr<ID3D12PipelineState> srgb_decode_pipeline;
  result = create_pipeline(ffxi_helper::SRGB_DECODE_CS, &srgb_decode_pipeline);
  if (FAILED(result)) return fail("sRGB decode pipeline creation", result);
  ComPtr<ID3D12PipelineState> srgb_encode_pipeline;
  result = create_pipeline(ffxi_helper::SRGB_ENCODE_CS, &srgb_encode_pipeline);
  if (FAILED(result)) return fail("sRGB encode pipeline creation", result);

  const D3D12_COMMAND_QUEUE_DESC queue_desc = {
      .Type = D3D12_COMMAND_LIST_TYPE_DIRECT,
      .Priority = D3D12_COMMAND_QUEUE_PRIORITY_HIGH,
  };
  ComPtr<ID3D12CommandQueue> queue;
  result = device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue));
  if (FAILED(result)) return fail("Queue creation", result);
  uint64_t timestamp_frequency = 0u;
  result = queue->GetTimestampFrequency(&timestamp_frequency);
  if (FAILED(result)) return fail("Reading the timestamp frequency", result);
  const D3D12_QUERY_HEAP_DESC timestamp_heap_desc = {
      .Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP,
      .Count = ALLOCATOR_RING_SIZE * TIMESTAMP_INDEX_COUNT,
  };
  ComPtr<ID3D12QueryHeap> timestamp_heap;
  result = device->CreateQueryHeap(&timestamp_heap_desc, IID_PPV_ARGS(&timestamp_heap));
  if (FAILED(result)) return fail("Timestamp heap creation", result);
  const D3D12_HEAP_PROPERTIES readback_heap = {.Type = D3D12_HEAP_TYPE_READBACK};
  const D3D12_RESOURCE_DESC timestamp_buffer_desc = {
      .Dimension = D3D12_RESOURCE_DIMENSION_BUFFER,
      .Width = timestamp_heap_desc.Count * sizeof(uint64_t),
      .Height = 1u,
      .DepthOrArraySize = 1u,
      .MipLevels = 1u,
      .Format = DXGI_FORMAT_UNKNOWN,
      .SampleDesc = {.Count = 1u},
      .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR,
  };
  ComPtr<ID3D12Resource> timestamp_buffer;
  result = device->CreateCommittedResource(&readback_heap, D3D12_HEAP_FLAG_NONE, &timestamp_buffer_desc,
                                           D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&timestamp_buffer));
  if (FAILED(result)) return fail("Timestamp buffer creation", result);
  // Stays mapped.
  void* timestamp_data = nullptr;
  result = timestamp_buffer->Map(0u, nullptr, &timestamp_data);
  if (FAILED(result)) return fail("Timestamp buffer mapping", result);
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
  const auto get_gpu_descriptor = [&](DescriptorIndex index) -> D3D12_GPU_DESCRIPTOR_HANDLE {
    return {descriptor_heap->GetGPUDescriptorHandleForHeapStart().ptr + (static_cast<UINT64>(index) * descriptor_size)};
  };
  const auto dispatch = [&](const ComPtr<ID3D12PipelineState>& pipeline, DescriptorIndex srv, DescriptorIndex uav) {
    list->SetPipelineState(pipeline.Get());
    list->SetComputeRootDescriptorTable(1u, get_gpu_descriptor(srv));
    list->SetComputeRootDescriptorTable(2u, get_gpu_descriptor(uav));
    list->Dispatch((width + 7u) / 8u, (height + 7u) / 8u, 1u);
  };
  const auto bind_compute_state = [&](const ShaderConstants& constants) {
    ID3D12DescriptorHeap* const heaps[] = {descriptor_heap.Get()};
    list->SetDescriptorHeaps(1u, heaps);
    list->SetComputeRootSignature(root_signature.Get());
    list->SetComputeRoot32BitConstants(0u, sizeof(constants) / sizeof(uint32_t), &constants, 0u);
  };
  // Call only with a closed list. Runs it and waits until the GPU is done.
  const auto submit_and_wait = [&]() -> HRESULT {
    ID3D12CommandList* const submitted_lists[] = {list.Get()};
    queue->ExecuteCommandLists(1u, submitted_lists);
    ComPtr<ID3D12Fence> fence;
    HRESULT wait_result = device->CreateFence(0u, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence));
    if (SUCCEEDED(wait_result)) {
      wait_result = queue->Signal(fence.Get(), 1u);
    }
    if (SUCCEEDED(wait_result)) {
      wait_result = fence->SetEventOnCompletion(1u, fence_event);
    }
    if (SUCCEEDED(wait_result) && WaitForSingleObject(fence_event, ALLOCATOR_WAIT_TIMEOUT_MS) != WAIT_OBJECT_0) {
      wait_result = HRESULT_FROM_WIN32(ERROR_TIMEOUT);
    }
    // Removing the device completes every fence.
    return (SUCCEEDED(wait_result) ? device->GetDeviceRemovedReason() : wait_result);
  };

  // Anti-aliasing is optional. Without it the other modes still work, and its frames pass through unchanged. Only the
  // selected method starts, so each one works without the files of the other.
  const auto dlss_start = std::chrono::steady_clock::now();
  bool is_ngx_initialized = false;
  NVSDK_NGX_Parameter* dlss_parameters = nullptr;
  // Null when DLAA is unavailable.
  NVSDK_NGX_Handle* dlss_feature = nullptr;
  // Call only when the GPU is done with the feature.
  const auto release_dlss_feature = [&] {
    if (dlss_feature == nullptr) return;
    if (const auto release_result = NVSDK_NGX_D3D12_ReleaseFeature(dlss_feature); NVSDK_NGX_FAILED(release_result)) {
      log(std::format("DLSS feature release failed, NGX result={:#010x}.", static_cast<uint32_t>(release_result)));
    }
    dlss_feature = nullptr;
  };
  // Call only when the GPU is done with the feature.
  const auto release_dlss = [&] {
    release_dlss_feature();
    if (dlss_parameters != nullptr) {
      NVSDK_NGX_D3D12_DestroyParameters(dlss_parameters);
      dlss_parameters = nullptr;
    }
    if (is_ngx_initialized) {
      if (const auto shutdown_result = NVSDK_NGX_D3D12_Shutdown1(device.Get()); NVSDK_NGX_FAILED(shutdown_result)) {
        log(std::format("NGX shutdown failed, NGX result={:#010x}.", static_cast<uint32_t>(shutdown_result)));
      }
      is_ngx_initialized = false;
    }
  };
  // Call only when the GPU is idle and there is no feature. Waits until the new feature can be used. Returns errors of
  // Direct3D, and sets *ngx_result to the result of NGX.
  const auto create_dlss_feature = [&](uint32_t preset, NVSDK_NGX_Result* ngx_result) -> HRESULT {
    const auto start = std::chrono::steady_clock::now();
    HRESULT create_result = slots[0].allocator->Reset();
    if (SUCCEEDED(create_result)) {
      create_result = list->Reset(slots[0].allocator.Get(), nullptr);
    }
    if (FAILED(create_result)) return create_result;
    dlss_parameters->Set(NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_DLAA, static_cast<unsigned int>(preset));
    NVSDK_NGX_DLSS_Create_Params create_params = {
        .Feature = {
            .InWidth = width,
            .InHeight = height,
            .InTargetWidth = width,
            .InTargetHeight = height,
            .InPerfQualityValue = NVSDK_NGX_PerfQuality_Value_DLAA,
        },
        .InFeatureCreateFlags = NVSDK_NGX_DLSS_Feature_Flags_IsHDR | NVSDK_NGX_DLSS_Feature_Flags_MVLowRes
                                | NVSDK_NGX_DLSS_Feature_Flags_AutoExposure,
    };
    *ngx_result = NGX_D3D12_CREATE_DLSS_EXT(list.Get(), 1u, 1u, &dlss_feature, dlss_parameters, &create_params);
    create_result = list->Close();
    if (FAILED(create_result) || NVSDK_NGX_FAILED(*ngx_result)) return create_result;

    create_result = submit_and_wait();
    if (SUCCEEDED(create_result)) {
      log(std::format("DLSS preset {} is ready after {:.0f}ms.", static_cast<char>('A' + preset - 1u),
                      std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count()));
    }
    return create_result;
  };

  if (init.anti_aliasing_method == static_cast<uint32_t>(ffxi_helper::AntiAliasingMethod::DLAA)) {
    // NGX writes its logs here. The helper's folder is the game's, so NGX must not fall back to it.
    std::filesystem::path ngx_data_path;
    PWSTR local_app_data = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, KF_FLAG_DEFAULT, nullptr, &local_app_data))) {
      ngx_data_path = std::filesystem::path(local_app_data) / L"renodx-ffxi-helper";
      std::error_code error;
      std::filesystem::create_directories(ngx_data_path, error);
      if (error) {
        ngx_data_path.clear();
      }
    }
    CoTaskMemFree(local_app_data);
    if (ngx_data_path.empty()) {
      log("DLAA is unavailable: no folder for NGX in the local application data.");
    } else {
      const std::wstring dlss_directory = std::filesystem::path(module_path).parent_path();
      const wchar_t* const dlss_paths[] = {dlss_directory.c_str()};
      const NVSDK_NGX_FeatureCommonInfo feature_info = {
          .PathListInfo = {.Path = dlss_paths, .Length = static_cast<unsigned int>(std::size(dlss_paths))},
      };
      std::string_view operation = "NGX initialization";
      NVSDK_NGX_Result ngx_result = NVSDK_NGX_D3D12_Init_with_ProjectID(
          NGX_PROJECT_ID, NVSDK_NGX_ENGINE_TYPE_CUSTOM, "1.0", ngx_data_path.c_str(), device.Get(), &feature_info);
      is_ngx_initialized = NVSDK_NGX_SUCCEED(ngx_result);
      if (NVSDK_NGX_SUCCEED(ngx_result)) {
        operation = "NGX parameter creation";
        ngx_result = NVSDK_NGX_D3D12_GetCapabilityParameters(&dlss_parameters);
      }
      if (NVSDK_NGX_SUCCEED(ngx_result)) {
        operation = "Finding DLSS";
        int is_available = 0;
        ngx_result = dlss_parameters->Get(NVSDK_NGX_Parameter_SuperSampling_Available, &is_available);
        if (NVSDK_NGX_SUCCEED(ngx_result) && is_available == 0) {
          int init_result = NVSDK_NGX_Result_FAIL_FeatureNotSupported;
          dlss_parameters->Get(NVSDK_NGX_Parameter_SuperSampling_FeatureInitResult, &init_result);
          ngx_result = static_cast<NVSDK_NGX_Result>(init_result);
        }
      }
      if (NVSDK_NGX_SUCCEED(ngx_result)) {
        operation = "DLSS feature creation";
        result = create_dlss_feature(init.dlss_preset, &ngx_result);
        if (FAILED(result)) return fail("DLSS feature creation", result);
      }
      if (NVSDK_NGX_SUCCEED(ngx_result)) {
        log(std::format(
            "DLAA is available. NGX started in {:.0f}ms.",
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - dlss_start).count()));
      } else {
        log(std::format("DLAA is unavailable: {} failed, NGX result={:#010x}.", operation,
                        static_cast<uint32_t>(ngx_result)));
        release_dlss();
      }
    }
  }

  PfnFfxDestroyContext ffx_destroy_context = nullptr;
  PfnFfxDispatch ffx_dispatch = nullptr;
  // Null when FSR is unavailable.
  ffxContext fsr_context = nullptr;
  // AMD requires the descriptions to exist as long as the context.
  ffxOverrideVersion fsr_override_desc = {.header = {.type = FFX_API_DESC_TYPE_OVERRIDE_VERSION}};
  ffxCreateBackendDX12Desc fsr_backend_desc = {
      .header = {.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_DX12},
      .device = device.Get(),
  };
  ffxCreateContextDescUpscaleVersion fsr_version_desc = {
      .header = {.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE_VERSION, .pNext = &fsr_backend_desc.header},
      .version = FFX_UPSCALER_VERSION,
  };
  ffxCreateContextDescUpscale fsr_context_desc = {
      .header = {.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE, .pNext = &fsr_version_desc.header},
      .flags = FFX_UPSCALE_ENABLE_HIGH_DYNAMIC_RANGE | FFX_UPSCALE_ENABLE_AUTO_EXPOSURE
               | FFX_UPSCALE_ENABLE_DEPTH_INFINITE,
      .maxRenderSize = {.width = width, .height = height},
      .maxUpscaleSize = {.width = width, .height = height},
  };
  // Uses the same motion vectors and jitter as DLSS. The textures must be in their usual states, and the depth texture
  // readable by compute shaders.
  const auto record_fsr = [&](const ffxi_helper::FrameMessage& frame, float frame_time_ms, bool is_reset) {
    const ffxDispatchDescUpscale dispatch_desc = {
        .header = {.type = FFX_API_DISPATCH_DESC_TYPE_UPSCALE},
        .commandList = list.Get(),
        .color = ffxApiGetResourceDX12(upscaler_input_texture.Get()),
        .depth = ffxApiGetResourceDX12(depth_texture.Get()),
        .motionVectors = ffxApiGetResourceDX12(motion_texture.Get()),
        .output = ffxApiGetResourceDX12(upscaler_output_texture.Get(), FFX_API_RESOURCE_STATE_UNORDERED_ACCESS),
        .jitterOffset = {.x = frame.jitter_x, .y = frame.jitter_y},
        .motionVectorScale = {.x = 1.f, .y = 1.f},
        .renderSize = {.width = width, .height = height},
        .upscaleSize = {.width = width, .height = height},
        .frameTimeDelta = frame_time_ms,
        .preExposure = 1.f,
        .reset = is_reset,
        .cameraNear = frame.projection[11] / frame.projection[10],
        // The game's far plane is infinite.
        .cameraFar = std::numeric_limits<float>::max(),
        .cameraFovAngleVertical = 2.f * std::atan(1.f / std::abs(frame.projection[5])),
        .viewSpaceToMetersFactor = 1.f,
    };
    return ffx_dispatch(&fsr_context, &dispatch_desc.header);
  };

  const auto method = static_cast<ffxi_helper::AntiAliasingMethod>(init.anti_aliasing_method);
  if (method == ffxi_helper::AntiAliasingMethod::FSR_3 || method == ffxi_helper::AntiAliasingMethod::FSR_4) {
    HMODULE ffx_loader = nullptr;
    // The upscaler comes first, so that AMD's loader uses this file.
    for (const auto* name : {L"amd_fidelityfx_upscaler_dx12.dll", L"amd_fidelityfx_loader_dx12.dll"}) {
      const auto path = std::filesystem::path(module_path).replace_filename(name);
      // The DLLs that they import must also come from System32.
      ffx_loader = LoadLibraryExW(path.c_str(), nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
      if (ffx_loader == nullptr) {
        const DWORD load_error = GetLastError();
        log(std::format("FSR is unavailable: loading {} failed, error {}.", path.filename().string(), load_error));
        break;
      }
    }
    PfnFfxCreateContext ffx_create_context = nullptr;
    PfnFfxQuery ffx_query = nullptr;
    if (ffx_loader != nullptr) {
      ffx_create_context = reinterpret_cast<PfnFfxCreateContext>(GetProcAddress(ffx_loader, "ffxCreateContext"));
      ffx_destroy_context = reinterpret_cast<PfnFfxDestroyContext>(GetProcAddress(ffx_loader, "ffxDestroyContext"));
      ffx_query = reinterpret_cast<PfnFfxQuery>(GetProcAddress(ffx_loader, "ffxQuery"));
      ffx_dispatch = reinterpret_cast<PfnFfxDispatch>(GetProcAddress(ffx_loader, "ffxDispatch"));
    }
    if (ffx_create_context != nullptr && ffx_destroy_context != nullptr && ffx_query != nullptr
        && ffx_dispatch != nullptr) {
      uint64_t version_count = 0u;
      ffxQueryDescGetVersions versions_query = {
          .header = {.type = FFX_API_QUERY_DESC_TYPE_GET_VERSIONS},
          .createDescType = FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE,
          .device = device.Get(),
          .outputCount = &version_count,
      };
      ffx_query(nullptr, &versions_query.header);
      std::vector<uint64_t> version_ids(version_count);
      std::vector<const char*> version_names(version_count);
      if (version_count != 0u) {
        versions_query.versionIds = version_ids.data();
        versions_query.versionNames = version_names.data();
        if (ffx_query(nullptr, &versions_query.header) != FFX_API_RETURN_OK) {
          version_count = 0u;
        }
      }
      // AMD sorts the list from new to old, so the first match is the newest one. It holds only what this GPU supports.
      const std::string_view version_prefix = (method == ffxi_helper::AntiAliasingMethod::FSR_4 ? "4." : "3.");
      std::optional<uint64_t> version_id;
      for (size_t i = 0u; i < version_count; ++i) {
        const std::string_view name = (version_names[i] != nullptr ? version_names[i] : "unknown");
        log(std::format("FSR {} is offered.", name));
        if (!version_id.has_value() && name.starts_with(version_prefix)) {
          version_id = version_ids[i];
        }
      }

      if (!version_id.has_value()) {
        log(std::format("FSR is unavailable: this GPU is not offered a version {}x.", version_prefix));
      } else {
        const auto start = std::chrono::steady_clock::now();
        fsr_override_desc.versionId = *version_id;
        fsr_backend_desc.header.pNext = &fsr_override_desc.header;
        ffxReturnCode_t ffx_result = ffx_create_context(&fsr_context, &fsr_context_desc.header, nullptr);
        if (ffx_result != FFX_API_RETURN_OK) {
          fsr_context = nullptr;
          log(std::format("FSR is unavailable: context creation failed, FFX result={}.", ffx_result));
        } else {
          ffxQueryGetProviderVersion version_query = {.header = {.type = FFX_API_QUERY_DESC_TYPE_GET_PROVIDER_VERSION}};
          ffx_query(&fsr_context, &version_query.header);
          const std::string version_name =
              (version_query.versionName != nullptr ? version_query.versionName : "unknown");

          // Some errors appear only in a dispatch. This one uses empty textures, before the addon starts the jitter.
          result = slots[0].allocator->Reset();
          if (SUCCEEDED(result)) {
            result = list->Reset(slots[0].allocator.Get(), nullptr);
          }
          if (FAILED(result)) return fail("FSR test list reset", result);
          auto depth_barrier = make_transition(depth_texture, D3D12_RESOURCE_STATE_COMMON,
                                               D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
          list->ResourceBarrier(1u, &depth_barrier);
          ffxi_helper::FrameMessage test_frame = {};
          test_frame.projection[5] = 1.f;
          test_frame.projection[10] = -1.f;
          test_frame.projection[11] = -0.1f;
          ffx_result = record_fsr(test_frame, 16.f, true);
          std::swap(depth_barrier.Transition.StateBefore, depth_barrier.Transition.StateAfter);
          list->ResourceBarrier(1u, &depth_barrier);
          result = list->Close();
          if (SUCCEEDED(result) && ffx_result == FFX_API_RETURN_OK) {
            result = submit_and_wait();
          }
          if (FAILED(result)) return fail(std::format("FSR {} test", version_name), result);
          if (ffx_result == FFX_API_RETURN_OK) {
            log(std::format(
                "FSR {} is available after {:.0f}ms.", version_name,
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count()));
          } else {
            log(std::format("FSR is unavailable: the {} test dispatch failed, FFX result={}.", version_name,
                            ffx_result));
            ffx_destroy_context(&fsr_context, nullptr);
            fsr_context = nullptr;
          }
        }
      }
    } else if (ffx_loader != nullptr) {
      log("FSR is unavailable: amd_fidelityfx_loader_dx12.dll is not the expected file.");
    }
  }

  const bool has_anti_aliasing = dlss_feature != nullptr || fsr_context != nullptr;
  result = output_fence->Signal(has_anti_aliasing ? ffxi_helper::READY_ANTI_ALIASING_FENCE_VALUE
                                                  : ffxi_helper::READY_FENCE_VALUE);
  if (FAILED(result)) return fail("Ready signal", result);
  log(std::format("Ready, {}x{}.", width, height));

  // The camera of the last frame when it can be used for motion vectors.
  std::optional<Camera> previous_camera;
  auto previous_mode = ffxi_helper::HelperMode::COPY;
  uint32_t dlss_preset = init.dlss_preset;
  uint64_t last_frame_value = ffxi_helper::FIRST_FRAME_FENCE_VALUE - 1u;
  auto previous_frame_time = std::chrono::steady_clock::now();
  for (uint32_t slot_index = 0u;; slot_index = (slot_index + 1u) % ALLOCATOR_RING_SIZE) {
    ffxi_helper::FrameMessage frame = {};
    const DWORD error = read_message(&frame, sizeof(frame));
    if (error == ERROR_HANDLE_EOF) break;
    if (error != ERROR_SUCCESS) return fail("Reading a frame message", HRESULT_FROM_WIN32(error));
    if (frame.frame_value <= last_frame_value) return fail("Checking a frame value", E_INVALIDARG);
    const auto frame_time = std::chrono::steady_clock::now();
    const float frame_time_ms = std::clamp(
        std::chrono::duration<float, std::milli>(frame_time - std::exchange(previous_frame_time, frame_time)).count(),
        1.f, 100.f);

    // Without all inputs, or in a mode that is unavailable, the frame passes through unchanged.
    constexpr uint32_t REQUIRED_FLAGS = ffxi_helper::FRAME_FLAG_HAS_CAMERA | ffxi_helper::FRAME_FLAG_HAS_DEPTH;
    auto mode = static_cast<ffxi_helper::HelperMode>(frame.mode);
    if ((frame.flags & REQUIRED_FLAGS) != REQUIRED_FLAGS
        || (mode != ffxi_helper::HelperMode::DEBUG_DEPTH && mode != ffxi_helper::HelperMode::DEBUG_MOTION
            && (mode != ffxi_helper::HelperMode::ANTI_ALIASING || !has_anti_aliasing))) {
      mode = ffxi_helper::HelperMode::COPY;
    }

    if (mode == ffxi_helper::HelperMode::ANTI_ALIASING && dlss_feature != nullptr && frame.dlss_preset != dlss_preset) {
      result = wait_for_frame(last_frame_value, ALLOCATOR_WAIT_TIMEOUT_MS);
      if (FAILED(result)) return fail("Waiting for the last frame", result);
      release_dlss_feature();
      auto ngx_result = NVSDK_NGX_Result_Success;
      result = create_dlss_feature(frame.dlss_preset, &ngx_result);
      if (SUCCEEDED(result) && NVSDK_NGX_FAILED(ngx_result)) {
        result = static_cast<HRESULT>(ngx_result);
      }
      // Ends the helper, so that the addon stops the jitter.
      if (FAILED(result)) return fail(std::format("Creating DLSS preset {}", frame.dlss_preset), result);
      dlss_preset = frame.dlss_preset;
      // Starts a new history.
      previous_camera.reset();
    }

    ShaderConstants constants = {
        .size = {static_cast<float>(width), static_cast<float>(height)},
        .jitter = {frame.jitter_x, frame.jitter_y},
    };
    bool is_reset = true;
    if (mode == ffxi_helper::HelperMode::DEBUG_MOTION || mode == ffxi_helper::HelperMode::ANTI_ALIASING) {
      Camera camera = {};
      std::ranges::copy(frame.view, camera.view.begin());
      std::ranges::copy(frame.projection, camera.projection.begin());
      camera.view_inverse = invert(camera.view);
      is_reset = !previous_camera.has_value() || (frame.flags & ffxi_helper::FRAME_FLAG_RESET_HISTORY) != 0u
                 || frame.frame_value != last_frame_value + 1u || mode != previous_mode;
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
        constants.use_object_motion = ((frame.flags & ffxi_helper::FRAME_FLAG_HAS_OBJECT_MOTION) != 0u ? 1u : 0u);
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
    previous_mode = mode;

    auto& slot = slots[slot_index];
    result = wait_for_frame(slot.frame_value, ALLOCATOR_WAIT_TIMEOUT_MS);
    if (FAILED(result)) return fail("Waiting for a command allocator", result);
    const uint32_t first_timestamp = slot_index * TIMESTAMP_INDEX_COUNT;
    if (std::exchange(slot.has_timestamps, false)) {
      const auto* timestamps = static_cast<const uint64_t*>(timestamp_data) + first_timestamp;
      if (std::is_sorted(timestamps, timestamps + TIMESTAMP_INDEX_COUNT)) {
        const auto get_ns = [&](TimestampIndex begin, TimestampIndex end) {
          const double time_ns =
              static_cast<double>(timestamps[end] - timestamps[begin]) * 1e9 / static_cast<double>(timestamp_frequency);
          return static_cast<uint32_t>(std::min(time_ns, 4e9));
        };
        const uint32_t sequence = frame_timing->sequence.load(std::memory_order_relaxed);
        frame_timing->sequence.store(sequence + 1u, std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_release);
        frame_timing->frame_value.store(static_cast<uint32_t>(slot.frame_value), std::memory_order_relaxed);
        frame_timing->motion_vectors_ns.store(
            get_ns(TIMESTAMP_INDEX_BEGIN, TIMESTAMP_INDEX_MOTION_VECTORS_END), std::memory_order_relaxed);
        frame_timing->upscaler_ns.store(get_ns(TIMESTAMP_INDEX_DECODE_END, TIMESTAMP_INDEX_UPSCALER_END),
                                        std::memory_order_relaxed);
        frame_timing->color_conversion_ns.store(
            get_ns(TIMESTAMP_INDEX_MOTION_VECTORS_END, TIMESTAMP_INDEX_DECODE_END)
                + get_ns(TIMESTAMP_INDEX_UPSCALER_END, TIMESTAMP_INDEX_END),
            std::memory_order_relaxed);
        frame_timing->sequence.store(sequence + 2u, std::memory_order_release);
      }
    }
    result = slot.allocator->Reset();
    if (FAILED(result)) return fail("Command allocator reset", result);
    result = list->Reset(slot.allocator.Get(), nullptr);
    if (FAILED(result)) return fail("Command list reset", result);
    const bool is_timed = mode == ffxi_helper::HelperMode::ANTI_ALIASING
                          && (frame.flags & ffxi_helper::FRAME_FLAG_MEASURE_TIME) != 0u;
    const auto write_timestamp = [&](TimestampIndex index) {
      if (!is_timed) return;
      list->EndQuery(timestamp_heap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, first_timestamp + index);
    };
    write_timestamp(TIMESTAMP_INDEX_BEGIN);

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
      bind_compute_state(constants);
      if (mode == ffxi_helper::HelperMode::ANTI_ALIASING) {
        std::array<D3D12_RESOURCE_BARRIER, 4u> input_barriers = {
            make_transition(motion_texture, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                            D3D12_RESOURCE_STATE_UNORDERED_ACCESS),
            make_transition(upscaler_input_texture, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                            D3D12_RESOURCE_STATE_UNORDERED_ACCESS),
            make_transition(object_motion_texture, D3D12_RESOURCE_STATE_COMMON,
                            D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
            make_transition(input_texture, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
        };
        list->ResourceBarrier(static_cast<UINT>(input_barriers.size()), input_barriers.data());
        list->SetComputeRootDescriptorTable(3u, get_gpu_descriptor(DESCRIPTOR_INDEX_OBJECT_MOTION_SRV));
        dispatch(motion_vectors_pipeline, DESCRIPTOR_INDEX_DEPTH_SRV, DESCRIPTOR_INDEX_MOTION_UAV);
        if (is_timed) {
          // Keeps the two passes from overlapping, so that each has its own time.
          const D3D12_RESOURCE_BARRIER uav_barrier = {.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV, .UAV = {}};
          list->ResourceBarrier(1u, &uav_barrier);
        }
        write_timestamp(TIMESTAMP_INDEX_MOTION_VECTORS_END);
        dispatch(srgb_decode_pipeline, DESCRIPTOR_INDEX_INPUT_SRV, DESCRIPTOR_INDEX_UPSCALER_INPUT_UAV);
        for (auto& barrier : input_barriers) {
          std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
        }
        // The last one is for the input texture, which the encode pass still reads.
        list->ResourceBarrier(static_cast<UINT>(input_barriers.size()) - 1u, input_barriers.data());
        write_timestamp(TIMESTAMP_INDEX_DECODE_END);

        if (dlss_feature != nullptr) {
          NVSDK_NGX_D3D12_DLSS_Eval_Params eval_params = {
              .Feature = {.pInColor = upscaler_input_texture.Get(), .pInOutput = upscaler_output_texture.Get()},
              .pInDepth = depth_texture.Get(),
              .pInMotionVectors = motion_texture.Get(),
              .InJitterOffsetX = frame.jitter_x,
              .InJitterOffsetY = frame.jitter_y,
              .InRenderSubrectDimensions = {.Width = width, .Height = height},
              .InReset = (is_reset ? 1 : 0),
              .InMVScaleX = 1.f,
              .InMVScaleY = 1.f,
              .InPreExposure = 1.f,
              .InExposureScale = 1.f,
          };
          const NVSDK_NGX_Result eval_result =
              NGX_D3D12_EVALUATE_DLSS_EXT(list.Get(), dlss_feature, dlss_parameters, &eval_params);
          // Ends the helper, so that the addon stops the jitter.
          if (NVSDK_NGX_FAILED(eval_result)) return fail("DLSS evaluation", static_cast<HRESULT>(eval_result));
        } else {
          // Ends the helper, so that the addon stops the jitter.
          if (const auto ffx_result = record_fsr(frame, frame_time_ms, is_reset); ffx_result != FFX_API_RETURN_OK) {
            return fail(std::format("FSR dispatch with FFX result {}", ffx_result), E_FAIL);
          }
        }
        write_timestamp(TIMESTAMP_INDEX_UPSCALER_END);

        // DLSS and FSR change the list's bindings.
        bind_compute_state(constants);
        auto upscaler_output_barrier = make_transition(upscaler_output_texture, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                                                       D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        list->ResourceBarrier(1u, &upscaler_output_barrier);
        list->SetComputeRootDescriptorTable(3u, get_gpu_descriptor(DESCRIPTOR_INDEX_INPUT_SRV));
        dispatch(srgb_encode_pipeline, DESCRIPTOR_INDEX_UPSCALER_OUTPUT_SRV, DESCRIPTOR_INDEX_OUTPUT_UAV);
        std::swap(upscaler_output_barrier.Transition.StateBefore, upscaler_output_barrier.Transition.StateAfter);
        const std::array<D3D12_RESOURCE_BARRIER, 2u> end_barriers = {upscaler_output_barrier, input_barriers.back()};
        list->ResourceBarrier(static_cast<UINT>(end_barriers.size()), end_barriers.data());
      } else if (mode == ffxi_helper::HelperMode::DEBUG_MOTION) {
        std::array<D3D12_RESOURCE_BARRIER, 2u> motion_barriers = {
            make_transition(motion_texture, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                            D3D12_RESOURCE_STATE_UNORDERED_ACCESS),
            make_transition(object_motion_texture, D3D12_RESOURCE_STATE_COMMON,
                            D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
        };
        list->ResourceBarrier(static_cast<UINT>(motion_barriers.size()), motion_barriers.data());
        list->SetComputeRootDescriptorTable(3u, get_gpu_descriptor(DESCRIPTOR_INDEX_OBJECT_MOTION_SRV));
        dispatch(motion_vectors_pipeline, DESCRIPTOR_INDEX_DEPTH_SRV, DESCRIPTOR_INDEX_MOTION_UAV);
        for (auto& barrier : motion_barriers) {
          std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
        }
        list->ResourceBarrier(static_cast<UINT>(motion_barriers.size()), motion_barriers.data());
        dispatch(debug_motion_pipeline, DESCRIPTOR_INDEX_MOTION_SRV, DESCRIPTOR_INDEX_OUTPUT_UAV);
      } else {
        dispatch(debug_depth_pipeline, DESCRIPTOR_INDEX_DEPTH_SRV, DESCRIPTOR_INDEX_OUTPUT_UAV);
      }
    }
    for (auto& barrier : barriers) {
      std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
    }
    list->ResourceBarrier(static_cast<UINT>(barriers.size()), barriers.data());
    write_timestamp(TIMESTAMP_INDEX_END);
    if (is_timed) {
      list->ResolveQueryData(timestamp_heap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, first_timestamp, TIMESTAMP_INDEX_COUNT,
                             timestamp_buffer.Get(), first_timestamp * sizeof(uint64_t));
      slot.has_timestamps = true;
    }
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

  result = S_OK;
  if (last_frame_value >= ffxi_helper::FIRST_FRAME_FENCE_VALUE) {
    result = wait_for_frame(last_frame_value, EXIT_WAIT_TIMEOUT_MS);
  }
  if (SUCCEEDED(result)) {
    release_dlss();
    if (fsr_context != nullptr) {
      ffx_destroy_context(&fsr_context, nullptr);
    }
  } else {
    log(std::format("The last frame did not finish before exit, HRESULT={:#010x}.", static_cast<uint32_t>(result)));
  }
  log("The addon closed the pipe. Exiting.");
  return 0;
}
