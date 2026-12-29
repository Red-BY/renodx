/*
 * Copyright (C) 2026 Carlos Lopez
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <d3d12.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <compare>
#include <cstdint>
#include <cstring>
#include <format>
#include <optional>
#include <span>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

#include <gtl/phmap.hpp>
#include <gtl/phmap_utils.hpp>

#include <include/reshade.hpp>

#include "../../utils/log.hpp"
#include "../../utils/pipeline.hpp"
#include "../../utils/shader.hpp"
#include "./motion_shader_patch.hpp"

// Gives scene draws a second version of their pipeline that also writes motion vectors to a second render target. The
// extra input comes from two vertex buffer slots, so the game's root signatures stay as they are.
namespace ffxi_motion {

constexpr uint32_t PREVIOUS_POSITION_SLOT = 30u;
constexpr uint32_t MOTION_MATRIX_SLOT = 31u;
constexpr uint32_t MAX_MOTION_DRAWS = 4096u;
constexpr uint32_t MATRIX_RING_SEGMENTS = 4u;
// The current and the previous matrix.
constexpr uint32_t DRAW_CONSTANTS_SIZE = 128u;
constexpr uint32_t NO_RECORD = UINT32_MAX;
constexpr uint64_t VERTEX_COPY_SIZE = 8u * 1024u * 1024u;
constexpr uint64_t VERTEX_COPY_ALIGNMENT = 16u;
constexpr uint64_t INDEX_READ_SIZE = 512u * 1024u;
// Copied for draws whose vertex count is not known, so that they have motion too. In the busiest recording, a slice is
// at most 48 KB, with stride 12.
constexpr uint32_t ASSUMED_VERTEX_COUNT = 4096u;
// For each index buffer.
constexpr size_t MAX_VERTEX_COUNTS = 65536u;
// Fixed function scenery with more copies in one frame is vegetation, which does not move by itself. Recorded: at most
// 10 copies of other scenery, and 115 of a plant.
constexpr uint32_t MAX_SCENERY_COPIES = 16u;
// Farther than this in one frame is another object. In world units.
constexpr double MAX_SCENERY_MOVE = 1.;
// The largest differences between two frames of scenery that stands still. Recorded: 1.1e-5 and 2.7e-4.
constexpr double MAX_STILL_TURN = 2e-5;
constexpr double MAX_STILL_MOVE = 1e-3;
// Scenery counts as moving for this long after its last move, because the game may not move it in every frame.
constexpr uint32_t MOVING_FRAME_COUNT = 30u;

using Matrix = std::array<float, 16u>;  // Row-major storage for column vectors.

static uint64_t AlignCopySize(uint64_t size) {
  return (size + VERTEX_COPY_ALIGNMENT - 1u) / VERTEX_COPY_ALIGNMENT * VERTEX_COPY_ALIGNMENT;
}

struct MotionPipeline {
  reshade::api::pipeline pipeline = {0u};  // 0 when refused.
  PositionSource position_source = PositionSource::FIXED_FUNCTION;
  uint32_t vertex_shader_hash = 0u;
  uint32_t pixel_shader_hash = 0u;
  // True when blending keeps all of the picture behind the draw, which has its own motion.
  bool keeps_background = false;
};

// Tells whether the draws of a pipeline can have their own motion as scenery.
struct SceneryPipeline {
  // Empty when they cannot.
  std::optional<PositionSource> position_source;
  uint32_t vertex_shader_hash = 0u;
  uint32_t pixel_shader_hash = 0u;
};

struct DrawKey {
  uint32_t vertex_shader_hash;
  uint32_t pixel_shader_hash;
  // The resource bound to t0.
  uint64_t texture;
  // Vertices for a draw without indices.
  uint32_t index_count;
  uint32_t first_index;
  bool operator==(const DrawKey&) const = default;
  friend size_t hash_value(const DrawKey& key) {
    return gtl::HashState::combine(0u, key.vertex_shader_hash, key.pixel_shader_hash, key.texture, key.index_count,
                                   key.first_index);
  }
};

struct DrawRecord {
  Matrix matrix;
  // Where the game had the vertices. Used only until they are copied. Null when they are not copied.
  ID3D12Resource* vertex_buffer = nullptr;
  uint64_t vertex_offset = 0u;
  uint32_t vertex_count = 0u;  // ASSUMED_VERTEX_COUNT when unknown.
  // The addon's own copy of the vertices. The address is 0 when there is no complete copy.
  D3D12_VERTEX_BUFFER_VIEW vertex_copy = {};
  // The next draw of the frame with the same key.
  uint32_t next_record = NO_RECORD;
};

struct DrawSequence {
  uint32_t first_record;
  uint32_t last_record;
  // The record in the previous frame that belongs to the next draw of this key.
  uint32_t next_previous_record;
};

struct SceneryKey {
  DrawKey draw;
  uint64_t buffer;
  uint64_t buffer_offset;
  bool operator==(const SceneryKey&) const = default;
  friend size_t hash_value(const SceneryKey& key) {
    return gtl::HashState::combine(0u, key.draw, key.buffer, key.buffer_offset);
  }
};

struct SceneryRecord {
  SceneryKey key;
  // From object space to pixels.
  Matrix matrix;
  // The first three rows of the world matrix. Set at the end of the frame, like everything below.
  std::array<double, 12u> world = {};
  // How many more frames the object counts as moving.
  uint32_t moving_frames = 0u;
  // Another draw of the frame with the same key.
  uint32_t next_record = NO_RECORD;
};

// Clearing keeps the memory for the next frame.
struct FrameRecords {
  std::vector<DrawRecord> records;
  gtl::flat_hash_map<DrawKey, DrawSequence> sequences;
  std::vector<SceneryRecord> scenery;
  // The last scenery record of each key. Set at the end of the frame, like has_moving_scenery.
  gtl::flat_hash_map<SceneryKey, uint32_t> scenery_chains;
  // How many draws each key of fixed function scenery has, including skipped ones.
  gtl::flat_hash_map<SceneryKey, uint32_t> scenery_copies;
  bool has_moving_scenery = false;
  // The viewport of the scenery, and the camera that the split found.
  float viewport_width = 0.f;
  float viewport_height = 0.f;
  bool has_camera = false;
  Matrix view = {};
  Matrix projection = {};

  void Clear() {
    records.clear();
    sequences.clear();
    scenery.clear();
    scenery_chains.clear();
    scenery_copies.clear();
    has_moving_scenery = false;
    has_camera = false;
  }
};

// A part of one of the game's vertex buffers that must be copied.
struct VertexInterval {
  ID3D12Resource* buffer;
  uint64_t begin;
  uint64_t end;
  // The start in the addon's buffer. Set when the copy is recorded.
  uint64_t destination = 0u;
};

// The 16-bit indices of a draw. The offset is in bytes from the start of the buffer.
struct IndexRange {
  uint64_t offset;
  uint32_t index_count;
  auto operator<=>(const IndexRange&) const = default;
  friend size_t hash_value(const IndexRange& range) {
    return gtl::HashState::combine(0u, range.offset, range.index_count);
  }
};

struct IndexRangeInfo {
  uint32_t vertex_count = 0u;  // 0 until the indices are read.
  // The frame of the first draw since the game last changed the indices.
  uint32_t first_frame = 0u;
};

struct IndexRead {
  uint64_t buffer;
  IndexRange range;
  uint64_t destination = 0u;  // In the readback buffer.
  auto operator<=>(const IndexRead&) const = default;
};

// Facts that stay the same as long as the buffer exists.
struct BufferInfo {
  uint64_t size = 0u;
  bool is_upload_heap = false;
  bool is_cpu_visible = false;
  // Null until the buffer is mapped.
  uint8_t* data = nullptr;
};

// By the handle of the game's buffer. A destroyed buffer must be erased, because a new one can get the same handle. A
// buffer that is being destroyed must not be unmapped, so erasing leaves that out.
struct BufferTable {
  gtl::flat_hash_map<uint64_t, BufferInfo> buffers;

  BufferTable() = default;
  BufferTable(const BufferTable&) = delete;
  BufferTable& operator=(const BufferTable&) = delete;
  ~BufferTable() { Clear(); }

  // The result is null when the heap is unknown, and valid until the next call.
  BufferInfo* Find(uint64_t handle) {
    const auto found = buffers.find(handle);
    if (found != buffers.end()) return &found->second;
    auto* buffer = reinterpret_cast<ID3D12Resource*>(static_cast<uintptr_t>(handle));
    D3D12_HEAP_PROPERTIES heap = {};
    if (FAILED(buffer->GetHeapProperties(&heap, nullptr))) return nullptr;
    const BufferInfo info = {
        .size = buffer->GetDesc().Width,
        .is_upload_heap = heap.Type == D3D12_HEAP_TYPE_UPLOAD,
        .is_cpu_visible = heap.Type == D3D12_HEAP_TYPE_UPLOAD || heap.Type == D3D12_HEAP_TYPE_READBACK
                          || (heap.Type == D3D12_HEAP_TYPE_CUSTOM
                              && (heap.CPUPageProperty == D3D12_CPU_PAGE_PROPERTY_WRITE_COMBINE
                                  || heap.CPUPageProperty == D3D12_CPU_PAGE_PROPERTY_WRITE_BACK)),
    };
    return &buffers.emplace(handle, info).first->second;
  }

  void Clear() {
    for (const auto& [handle, info] : buffers) {
      if (info.data == nullptr) continue;
      const D3D12_RANGE written_range = {};
      reinterpret_cast<ID3D12Resource*>(static_cast<uintptr_t>(handle))->Unmap(0u, &written_range);
    }
    buffers.clear();
  }
};

// The matrices of the last fixed function draw.
struct CachedMatrices {
  uint64_t buffer = 0u;  // 0 when nothing is cached.
  uint64_t offset = 0u;
  // The parts of the constants that show whether the matrices changed.
  std::array<Matrix, 2u> check_rows = {};
  std::array<Matrix, 3u> matrices = {};
  // The matrix from object space to pixels, and the viewport size it was made for.
  Matrix pixel_matrix = {};
  float viewport_width = 0.f;  // 0 when it was not made yet.
  float viewport_height = 0.f;
};

struct MotionTimingWindow {
  uint32_t frames = 0u;
  uint32_t draws = 0u;
  uint32_t matched = 0u;
  uint32_t patched = 0u;
  // Draws whose vertices did not fit in the copy.
  uint32_t clipped = 0u;
  uint64_t copied_size = 0u;
  // Draws whose vertex count is not known, so that ASSUMED_VERTEX_COUNT is copied.
  uint32_t uncounted = 0u;
  // Index ranges that were read, and counts that were discarded because the game changed or destroyed the buffer.
  uint32_t counted = 0u;
  uint32_t dropped = 0u;
  // Scenery that was checked, the part that counts as moving, the moving part without a certain match in the last
  // frame, and the part with its own motion.
  uint32_t scenery_draws = 0u;
  uint32_t scenery_moving = 0u;
  uint32_t scenery_unsure = 0u;
  uint32_t scenery_patched = 0u;
  double cpu_total_ms = 0.;
  double cpu_max_ms = 0.;
};

struct ObjectMotion {
  // Draws with equal keys pair up by their order in the frame.
  FrameRecords current;
  FrameRecords previous;
  // By the handle of the game's pipeline. The owner destroys the pipelines.
  std::unordered_map<uint64_t, MotionPipeline> pipelines;
  // Also by the handle of the game's pipeline.
  gtl::flat_hash_map<uint64_t, SceneryPipeline> scenery_pipelines;
  // Empty unless motion is being recorded.
  BufferTable buffers;

  // An upload buffer that stays mapped.
  Microsoft::WRL::ComPtr<ID3D12Resource> matrix_ring;
  uint8_t* matrix_data = nullptr;
  uint32_t segment_index = 0u;
  std::array<uint64_t, MATRIX_RING_SEGMENTS> segment_fence_values = {};

  // The vertices of the records in current and previous. Both are in COMMON between submissions.
  Microsoft::WRL::ComPtr<ID3D12Resource> current_vertices;
  Microsoft::WRL::ComPtr<ID3D12Resource> previous_vertices;
  // The used part of current_vertices.
  uint64_t copied_size = 0u;
  // The vertices of the records from first_pending_record on, whose copies are not recorded yet. The copies belong on
  // the list that has the draws, because that is as long as the game keeps its buffers.
  // Always sorted by buffer and begin. Intervals of the same buffer never overlap or touch.
  std::vector<VertexInterval> pending_copies;
  // The aligned size of pending_copies.
  uint64_t pending_size = 0u;
  reshade::api::command_list* pending_list = nullptr;
  size_t first_pending_record = 0u;
  bool has_logged_copy_limit = false;

  // How many vertices each index range can reach, by the handle of the game's index buffer. An entry must go away when
  // the game changes or destroys that part of the buffer.
  gtl::flat_hash_map<uint64_t, gtl::flat_hash_map<IndexRange, IndexRangeInfo>> vertex_counts;
  // Buffers that the game wrote or destroyed in this frame and in the last one. Their handles or contents can be new.
  gtl::flat_hash_set<uint64_t> changed_buffers;
  gtl::flat_hash_set<uint64_t> previously_changed_buffers;
  // The unknown ranges of the draws on index_request_list. Only one list at a time has requests.
  std::vector<IndexRead> index_requests;
  reshade::api::command_list* index_request_list = nullptr;
  // The ranges that the GPU is copying, and the fence value after the copies. The value is 0 when there are none.
  std::vector<IndexRead> index_reads;
  uint64_t index_fence_value = 0u;
  Microsoft::WRL::ComPtr<ID3D12CommandAllocator> index_allocator;
  Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> index_list;
  // Stays mapped.
  Microsoft::WRL::ComPtr<ID3D12Resource> index_readback;
  const uint8_t* index_data = nullptr;

  // Valid for one frame, because the game reuses the memory.
  CachedMatrices cached_matrices;

  uint32_t frame_index = 0u;
  // Patched draws of this frame.
  uint32_t draw_count = 0u;
  double frame_cpu_ms = 0.;
  MotionTimingWindow timing;

  // Records without a copy are not matched in the next frame.
  void DropPendingCopies() {
    pending_copies.clear();
    pending_size = 0u;
    pending_list = nullptr;
    first_pending_record = current.records.size();
  }

  // Call when the game changes or destroys a part of a buffer. The GPU can still be copying dropped ranges, so the
  // fence value stays.
  void DropVertexCounts(uint64_t buffer, uint64_t begin, uint64_t end) {
    const auto overlaps = [begin, end](const IndexRange& range) {
      return range.offset < end && begin < range.offset + (range.index_count * uint64_t{sizeof(uint16_t)});
    };
    const auto is_dropped = [&](const IndexRead& read) { return read.buffer == buffer && overlaps(read.range); };
    std::erase_if(index_requests, is_dropped);
    std::erase_if(index_reads, is_dropped);
    const auto found = vertex_counts.find(buffer);
    if (found == vertex_counts.end()) return;
    gtl::erase_if(found->second, [&](const auto& entry) {
      if (!overlaps(entry.first)) return false;
      if (entry.second.vertex_count != 0u) {
        ++timing.dropped;
      }
      return true;
    });
    if (found->second.empty()) {
      vertex_counts.erase(found);
    }
  }
};

// Records the pending copies on the list that has their draws. Needs no barriers: a buffer is promoted from COMMON by
// its first use in a submission and decays after it, and no list reads and writes the same one.
static void FlushVertexCopies(ObjectMotion* motion, ID3D12GraphicsCommandList* cmd_list) {
  auto& intervals = motion->pending_copies;
  for (auto& interval : intervals) {
    interval.destination = motion->copied_size;
    const uint64_t size = interval.end - interval.begin;
    cmd_list->CopyBufferRegion(motion->current_vertices.Get(), interval.destination, interval.buffer, interval.begin,
                               size);
    motion->copied_size += AlignCopySize(size);
    motion->timing.copied_size += size;
  }

  const D3D12_GPU_VIRTUAL_ADDRESS address = motion->current_vertices->GetGPUVirtualAddress();
  for (size_t i = motion->first_pending_record; i < motion->current.records.size(); ++i) {
    auto& record = motion->current.records[i];
    if (record.vertex_buffer == nullptr) continue;
    // The last interval that starts at or before the draw's vertices.
    const auto& interval = *std::prev(std::ranges::upper_bound(
        intervals, std::tuple(record.vertex_buffer, record.vertex_offset), {}, [](const VertexInterval& candidate) {
          return std::tuple(candidate.buffer, candidate.begin);
        }));
    record.vertex_copy.BufferLocation = address + interval.destination + (record.vertex_offset - interval.begin);
    record.vertex_copy.SizeInBytes = static_cast<UINT>(interval.end - record.vertex_offset);
  }
}

// Records copies of the requested index ranges on the addon's own list. Returns S_FALSE when there is nothing to submit.
static HRESULT RecordIndexReads(ObjectMotion* motion) {
  auto& requests = motion->index_requests;
  if (requests.empty() || motion->index_fence_value != 0u) return S_FALSE;
  motion->index_reads.clear();
  std::ranges::sort(requests);
  const auto duplicates = std::ranges::unique(requests);
  requests.erase(duplicates.begin(), duplicates.end());

  HRESULT result = motion->index_allocator->Reset();
  if (FAILED(result)) return result;
  result = motion->index_list->Reset(motion->index_allocator.Get(), nullptr);
  if (FAILED(result)) return result;
  uint64_t used_size = 0u;
  for (auto& request : requests) {
    const uint64_t size = request.range.index_count * uint64_t{sizeof(uint16_t)};
    // The rest is requested again by later draws.
    if (size > INDEX_READ_SIZE - used_size) continue;
    request.destination = used_size;
    motion->index_list->CopyBufferRegion(motion->index_readback.Get(), request.destination,
                                         reinterpret_cast<ID3D12Resource*>(static_cast<uintptr_t>(request.buffer)),
                                         request.range.offset, size);
    motion->index_reads.push_back(request);
    used_size += AlignCopySize(size);
  }
  return motion->index_list->Close();
}

// Call when the GPU has finished the index reads.
static void FinishIndexReads(ObjectMotion* motion) {
  for (const auto& read : motion->index_reads) {
    auto& counts = motion->vertex_counts[read.buffer];
    if (counts.size() >= MAX_VERTEX_COUNTS) {
      counts.clear();
    }
    const std::span indices(reinterpret_cast<const uint16_t*>(motion->index_data + read.destination),
                            read.range.index_count);
    counts[read.range].vertex_count = std::ranges::max(indices) + 1u;
  }
  motion->timing.counted += static_cast<uint32_t>(motion->index_reads.size());
  motion->index_reads.clear();
  motion->index_fence_value = 0u;
}

// Logs the result once. The caller keeps refused results, so that it does not try again.
static MotionPipeline CreateMotionPipeline(reshade::api::device* device,
                                           const renodx::utils::pipeline::PipelineInfo& info) {
  MotionPipeline result;
  bool has_other_stage = false;
  for (const auto& shader : info.shader_details) {
    if (shader.stage == reshade::api::pipeline_stage::vertex_shader) {
      result.vertex_shader_hash = shader.shader_hash;
    } else if (shader.stage == reshade::api::pipeline_stage::pixel_shader) {
      result.pixel_shader_hash = shader.shader_hash;
    } else {
      has_other_stage = true;
    }
  }
  const auto refuse = [&result](const char* reason) {
    renodx::utils::log::w(std::format(
        "ffxi_motion: No motion vectors for vertex shader {:#010x} with pixel shader {:#010x}: {}.",
        result.vertex_shader_hash, result.pixel_shader_hash, reason));
    return result;
  };

  // A shallow copy. The cached pipeline info keeps owning the data.
  std::vector<reshade::api::pipeline_subobject> subobjects(info.details.subobjects.begin(),
                                                           info.details.subobjects.end());
  const auto find_subobject = [&subobjects](reshade::api::pipeline_subobject_type type) {
    const auto found = std::ranges::find(subobjects, type, &reshade::api::pipeline_subobject::type);
    return (found == subobjects.end() || found->count == 0u || found->data == nullptr ? nullptr : &*found);
  };
  auto* vertex_shader = find_subobject(reshade::api::pipeline_subobject_type::vertex_shader);
  auto* pixel_shader = find_subobject(reshade::api::pipeline_subobject_type::pixel_shader);
  if (vertex_shader == nullptr || pixel_shader == nullptr || has_other_stage) {
    return refuse("needs a vertex and a pixel shader only");
  }
  auto* input_layout = find_subobject(reshade::api::pipeline_subobject_type::input_layout);
  auto* blend_state = find_subobject(reshade::api::pipeline_subobject_type::blend_state);
  auto* render_target_formats = find_subobject(reshade::api::pipeline_subobject_type::render_target_formats);
  const auto* depth_stencil_state = find_subobject(reshade::api::pipeline_subobject_type::depth_stencil_state);
  const auto* topology = find_subobject(reshade::api::pipeline_subobject_type::primitive_topology);
  const auto* sample_count = find_subobject(reshade::api::pipeline_subobject_type::sample_count);
  if (input_layout == nullptr || blend_state == nullptr || render_target_formats == nullptr
      || depth_stencil_state == nullptr || topology == nullptr || sample_count == nullptr) {
    return refuse("incomplete pipeline state");
  }

  const auto topology_value = *static_cast<const reshade::api::primitive_topology*>(topology->data);
  if (topology_value != reshade::api::primitive_topology::triangle_list
      && topology_value != reshade::api::primitive_topology::triangle_strip) {
    return refuse("not a triangle pipeline");
  }
  if (render_target_formats->count != 1u) return refuse("not one render target");
  if (*static_cast<const uint32_t*>(sample_count->data) != 1u) return refuse("multisampled");
  const auto& depth_stencil_desc = *static_cast<const reshade::api::depth_stencil_desc*>(depth_stencil_state->data);
  if (!depth_stencil_desc.depth_enable || !depth_stencil_desc.depth_write_mask) return refuse("does not write depth");

  auto blend_desc = *static_cast<const reshade::api::blend_desc*>(blend_state->data);
  if (blend_desc.logic_op_enable[0]) return refuse("uses a logic operation");
  result.keeps_background =
      blend_desc.blend_enable[0] && blend_desc.dest_color_blend_factor[0] != reshade::api::blend_factor::zero
      && blend_desc.dest_color_blend_factor[0] != reshade::api::blend_factor::one_minus_source_alpha;
  for (const auto factor : {blend_desc.source_color_blend_factor[0], blend_desc.dest_color_blend_factor[0],
                            blend_desc.source_alpha_blend_factor[0], blend_desc.dest_alpha_blend_factor[0]}) {
    if (factor == reshade::api::blend_factor::source1_color
        || factor == reshade::api::blend_factor::one_minus_source1_color
        || factor == reshade::api::blend_factor::source1_alpha
        || factor == reshade::api::blend_factor::one_minus_source1_alpha) {
      return refuse("uses dual source blending");
    }
  }

  auto vertex_shader_desc = *static_cast<const reshade::api::shader_desc*>(vertex_shader->data);
  const auto patched_vertex_shader = PatchVertexShader(
      {static_cast<const uint8_t*>(vertex_shader_desc.code), vertex_shader_desc.code_size});
  if (patched_vertex_shader.code.empty()) return refuse(patched_vertex_shader.refusal);

  const auto* input_elements = static_cast<const reshade::api::input_element*>(input_layout->data);
  std::vector<reshade::api::input_element> elements(input_elements, input_elements + input_layout->count);
  if (std::ranges::any_of(elements, [](const auto& element) {
        return element.buffer_binding == PREVIOUS_POSITION_SLOT || element.buffer_binding == MOTION_MATRIX_SLOT;
      })) {
    return refuse("no free vertex buffer slots");
  }
  const auto position = std::ranges::find_if(elements, [&patched_vertex_shader](const auto& element) {
    return element.semantic_index == patched_vertex_shader.position_semantic_index
           && _stricmp(element.semantic, patched_vertex_shader.position_semantic.c_str()) == 0;
  });
  if (position == elements.end() || position->buffer_binding != 0u || position->instance_step_rate != 0u
      || position->format != reshade::api::format::r32g32b32_float) {
    return refuse("unsupported position input");
  }

  auto pixel_shader_desc = *static_cast<const reshade::api::shader_desc*>(pixel_shader->data);
  std::span<const uint8_t> pixel_shader_code(static_cast<const uint8_t*>(pixel_shader_desc.code),
                                             pixel_shader_desc.code_size);
  renodx::utils::shader::ForEachRuntimeReplacement(
      device, [&](uint32_t shader_hash, std::span<const uint8_t> bytecode) {
        if (shader_hash == result.pixel_shader_hash) {
          pixel_shader_code = bytecode;
        }
      });
  const auto patched_pixel_shader = PatchPixelShader(pixel_shader_code);
  if (patched_pixel_shader.code.empty()) return refuse(patched_pixel_shader.refusal);

  auto previous_position = *position;
  previous_position.semantic = "RENODX_PREVIOUS_POSITION";
  previous_position.semantic_index = 0u;
  previous_position.buffer_binding = PREVIOUS_POSITION_SLOT;
  elements.push_back(previous_position);
  for (uint32_t i = 0u; i < 8u; ++i) {
    elements.push_back({
        .semantic = "RENODX_MOTION_MATRIX",
        .semantic_index = i,
        .format = reshade::api::format::r32g32b32a32_float,
        .buffer_binding = MOTION_MATRIX_SLOT,
        .offset = 16u * i,
        .stride = DRAW_CONSTANTS_SIZE,
        .instance_step_rate = 1u,
    });
  }
  input_layout->count = static_cast<uint32_t>(elements.size());
  input_layout->data = elements.data();

  vertex_shader_desc.code = patched_vertex_shader.code.data();
  vertex_shader_desc.code_size = patched_vertex_shader.code.size();
  vertex_shader->data = &vertex_shader_desc;
  pixel_shader_desc.code = patched_pixel_shader.code.data();
  pixel_shader_desc.code_size = patched_pixel_shader.code.size();
  pixel_shader->data = &pixel_shader_desc;

  std::array formats = {
      *static_cast<const reshade::api::format*>(render_target_formats->data),
      reshade::api::format::r16g16b16a16_float,
  };
  render_target_formats->count = static_cast<uint32_t>(formats.size());
  render_target_formats->data = formats.data();
  blend_desc.blend_enable[1] = false;
  blend_desc.logic_op_enable[1] = false;
  blend_desc.render_target_write_mask[1] = 0xFu;
  blend_state->data = &blend_desc;

  // Same choice as utils::shader::WithReplacementPipeline.
  auto layout = info.layout;
  if (info.details.replacement_layout.handle != 0u) {
    layout = info.details.replacement_layout;
  } else if (info.details.injection_layout.handle != 0u) {
    layout = info.details.injection_layout;
  }
  if (!device->create_pipeline(layout, static_cast<uint32_t>(subobjects.size()), subobjects.data(), &result.pipeline)) {
    result.pipeline = {0u};
    return refuse("pipeline creation failed");
  }
  result.position_source = patched_vertex_shader.position_source;
  renodx::utils::log::i(std::format("ffxi_motion: Motion vectors for vertex shader {:#010x} with pixel shader {:#010x}.",
                                    result.vertex_shader_hash, result.pixel_shader_hash));
  return result;
}

}  // namespace ffxi_motion
