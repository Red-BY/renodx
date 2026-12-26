/*
 * Copyright (C) 2026 Carlos Lopez
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// Adds motion vector output to the DXBC bytecode of dgVoodoo2's scene shaders. The vertex shader also transforms the
// current position with a current matrix and the previous position with a previous one. It reads the matrices and the
// previous position as extra vertex data. After division by w, the pixel shader writes {previous.xy - current.xy,
// current.z, current.z} to a second render target.
// Shader model 5.1 only, because constant buffer operands differ in older models.
namespace ffxi_motion {

enum class PositionSource : uint8_t {
  FIXED_FUNCTION,
  PROGRAMMABLE,
};

struct PatchedShader {
  std::vector<uint8_t> code;  // Empty when refused.
  const char* refusal = nullptr;
  // Vertex shaders only.
  PositionSource position_source = PositionSource::FIXED_FUNCTION;
  std::string position_semantic;
  uint32_t position_semantic_index = 0u;
};

namespace internal {

constexpr uint32_t CHUNK_DXBC = 0x43425844u;
constexpr uint32_t CHUNK_ISGN = 0x4E475349u;
constexpr uint32_t CHUNK_ISG1 = 0x31475349u;
constexpr uint32_t CHUNK_OSGN = 0x4E47534Fu;
constexpr uint32_t CHUNK_OSG1 = 0x3147534Fu;
constexpr uint32_t CHUNK_OSG5 = 0x3547534Fu;
constexpr uint32_t CHUNK_SHEX = 0x58454853u;

constexpr size_t CONTAINER_HEADER_SIZE = 32u;
constexpr size_t CHECKSUM_OFFSET = 4u;
constexpr size_t CHECKSUM_SIZE = 16u;
constexpr size_t CONTAINER_VERSION_OFFSET = CHECKSUM_OFFSET + CHECKSUM_SIZE;
constexpr size_t CONTAINER_SIZE_OFFSET = 24u;
constexpr size_t CHUNK_COUNT_OFFSET = 28u;
constexpr uint32_t MAX_CHUNKS = 32u;

constexpr uint32_t SIGNATURE_HEADER_SIZE = 8u;
constexpr uint32_t SIGNATURE_ELEMENT_SIZE = 24u;
constexpr uint32_t MAX_SIGNATURE_ELEMENTS = 64u;
constexpr uint32_t SYSTEM_VALUE_POSITION = 1u;
constexpr uint32_t COMPONENT_TYPE_FLOAT = 3u;

constexpr uint32_t PIXEL_SHADER_5_1 = 0x00000051u;
constexpr uint32_t VERTEX_SHADER_5_1 = 0x00010051u;

constexpr uint32_t OPCODE_DP4 = 17u;
constexpr uint32_t OPCODE_CUSTOM_DATA = 53u;
constexpr uint32_t OPCODE_MOV = 54u;
constexpr uint32_t OPCODE_RET = 62u;
constexpr uint32_t OPCODE_FIRST_DECLARATION = 88u;
constexpr uint32_t OPCODE_DCL_CONSTANT_BUFFER = 89u;
constexpr uint32_t OPCODE_DCL_TEMPS = 104u;
constexpr uint32_t OPCODE_LAST_DECLARATION = 106u;
constexpr uint32_t OPCODE_FIRST_UNSUPPORTED = 143u;
// if, loop and switch.
constexpr std::array BLOCK_START_OPCODES = {31u, 48u, 76u};
// endif, endloop and endswitch.
constexpr std::array BLOCK_END_OPCODES = {21u, 22u, 23u};
// break, breakc, case, continue, continuec, default and else.
constexpr std::array BLOCK_OPCODES = {2u, 3u, 6u, 7u, 8u, 10u, 18u};
// call, callc, label, retc and fcall.
constexpr std::array UNSUPPORTED_OPCODES = {4u, 5u, 44u, 63u, 120u};
// imul, sincos, udiv, umul, uaddc, usubb and swapc.
constexpr std::array TWO_DESTINATION_OPCODES = {38u, 77u, 78u, 81u, 132u, 133u, 142u};
constexpr uint32_t SATURATE_BIT = 1u << 13u;
constexpr uint32_t EXTENDED_BIT = 1u << 31u;

constexpr uint32_t OPERAND_TEMP = 0u;
constexpr uint32_t OPERAND_INPUT = 1u;
constexpr uint32_t OPERAND_OUTPUT = 2u;
constexpr uint32_t OPERAND_IMMEDIATE32 = 4u;
constexpr uint32_t OPERAND_CONSTANT_BUFFER = 8u;
constexpr uint32_t SELECT_SWIZZLE = 1u;
constexpr uint32_t SWIZZLE_XYZW = 0xE4u;

constexpr uint32_t MOTION_REGISTER = 14u;
constexpr uint32_t MAX_VERTEX_INPUT_REGISTER = 22u;
constexpr uint32_t MAX_TEMPS = 4096u;

struct Chunk {
  uint32_t tag = 0u;
  std::vector<uint8_t> data;
};

struct SignatureElement {
  std::string name;
  uint32_t semantic_index = 0u;
  uint32_t system_value = 0u;
  uint32_t component_type = COMPONENT_TYPE_FLOAT;
  uint32_t register_index = 0u;
  uint8_t mask = 0xFu;
  // Inputs: the components that are read. Outputs: the components that are never written.
  uint8_t second_mask = 0u;
};

struct Instruction {
  uint32_t opcode = 0u;
  size_t offset = 0u;
  size_t length = 0u;
};

struct Shader {
  uint32_t container_version = 0u;
  std::vector<Chunk> chunks;
  std::vector<SignatureElement> inputs;
  std::vector<SignatureElement> outputs;
  std::vector<uint32_t> tokens;
  std::vector<Instruction> instructions;
};

struct Operand {
  uint32_t type = 0u;
  uint32_t selection_mode = 0u;
  uint32_t selection = 0u;
  bool has_four_components = false;
  bool is_extended = false;
  bool is_relative = false;
  uint32_t dimension = 0u;
  std::array<uint32_t, 3u> indexes = {};
};

static uint32_t Read32(std::span<const uint8_t> data, size_t offset) {
  uint32_t value = 0u;
  std::memcpy(&value, data.data() + offset, sizeof(value));
  return value;
}

static void Append32(std::vector<uint8_t>* data, uint32_t value) {
  const size_t offset = data->size();
  data->resize(offset + sizeof(value));
  std::memcpy(data->data() + offset, &value, sizeof(value));
}

static bool IsDeclaration(const Instruction& instruction) {
  return instruction.opcode == OPCODE_CUSTOM_DATA
         || (instruction.opcode >= OPCODE_FIRST_DECLARATION && instruction.opcode <= OPCODE_LAST_DECLARATION);
}

// The container's checksum: MD5 with a different last block. Expects at least a whole container header.
static std::array<uint8_t, CHECKSUM_SIZE> ComputeChecksum(std::span<const uint8_t> code) {
  constexpr std::array<uint32_t, 64u> ROUND_CONSTANTS = {
      0xD76AA478u, 0xE8C7B756u, 0x242070DBu, 0xC1BDCEEEu, 0xF57C0FAFu, 0x4787C62Au, 0xA8304613u, 0xFD469501u,
      0x698098D8u, 0x8B44F7AFu, 0xFFFF5BB1u, 0x895CD7BEu, 0x6B901122u, 0xFD987193u, 0xA679438Eu, 0x49B40821u,
      0xF61E2562u, 0xC040B340u, 0x265E5A51u, 0xE9B6C7AAu, 0xD62F105Du, 0x02441453u, 0xD8A1E681u, 0xE7D3FBC8u,
      0x21E1CDE6u, 0xC33707D6u, 0xF4D50D87u, 0x455A14EDu, 0xA9E3E905u, 0xFCEFA3F8u, 0x676F02D9u, 0x8D2A4C8Au,
      0xFFFA3942u, 0x8771F681u, 0x6D9D6122u, 0xFDE5380Cu, 0xA4BEEA44u, 0x4BDECFA9u, 0xF6BB4B60u, 0xBEBFBC70u,
      0x289B7EC6u, 0xEAA127FAu, 0xD4EF3085u, 0x04881D05u, 0xD9D4D039u, 0xE6DB99E5u, 0x1FA27CF8u, 0xC4AC5665u,
      0xF4292244u, 0x432AFF97u, 0xAB9423A7u, 0xFC93A039u, 0x655B59C3u, 0x8F0CCC92u, 0xFFEFF47Du, 0x85845DD1u,
      0x6FA87E4Fu, 0xFE2CE6E0u, 0xA3014314u, 0x4E0811A1u, 0xF7537E82u, 0xBD3AF235u, 0x2AD7D2BBu, 0xEB86D391u,
  };
  constexpr std::array<std::array<int, 4u>, 4u> ROUND_SHIFTS = {{
      {7, 12, 17, 22},
      {5, 9, 14, 20},
      {4, 11, 16, 23},
      {6, 10, 15, 21},
  }};
  constexpr size_t BLOCK_SIZE = 64u;

  std::array<uint32_t, 4u> state = {0x67452301u, 0xEFCDAB89u, 0x98BADCFEu, 0x10325476u};
  const auto transform = [&](const uint8_t* block) {
    std::array<uint32_t, 16u> words = {};
    std::memcpy(words.data(), block, BLOCK_SIZE);
    auto [a, b, c, d] = state;
    for (uint32_t i = 0u; i < 64u; ++i) {
      uint32_t mixed = 0u;
      uint32_t word_index = 0u;
      switch (i / 16u) {
        case 0u:
          mixed = (b & c) | (~b & d);
          word_index = i;
          break;
        case 1u:
          mixed = (d & b) | (~d & c);
          word_index = ((5u * i) + 1u) % 16u;
          break;
        case 2u:
          mixed = b ^ c ^ d;
          word_index = ((3u * i) + 5u) % 16u;
          break;
        default:
          mixed = c ^ (b | ~d);
          word_index = (7u * i) % 16u;
          break;
      }
      const uint32_t rotated =
          std::rotl(a + mixed + ROUND_CONSTANTS[i] + words[word_index], ROUND_SHIFTS[i / 16u][i % 4u]);
      a = d;
      d = c;
      c = b;
      b += rotated;
    }
    state = {state[0] + a, state[1] + b, state[2] + c, state[3] + d};
  };

  const auto hashed = code.subspan(CHECKSUM_OFFSET + CHECKSUM_SIZE);
  for (size_t offset = 0u; offset + BLOCK_SIZE <= hashed.size(); offset += BLOCK_SIZE) {
    transform(hashed.data() + offset);
  }

  const auto tail = hashed.last(hashed.size() % BLOCK_SIZE);
  const auto bit_count = static_cast<uint32_t>(hashed.size() * 8u);
  const uint32_t bit_count_tag = (bit_count >> 2u) | 1u;
  std::array<uint8_t, BLOCK_SIZE> block = {};
  if (tail.size() < 56u) {
    std::memcpy(block.data(), &bit_count, sizeof(bit_count));
    std::ranges::copy(tail, block.begin() + sizeof(bit_count));
    block[sizeof(bit_count) + tail.size()] = 0x80u;
  } else {
    std::ranges::copy(tail, block.begin());
    block[tail.size()] = 0x80u;
    transform(block.data());
    block = {};
    std::memcpy(block.data(), &bit_count, sizeof(bit_count));
  }
  std::memcpy(block.data() + 60u, &bit_count_tag, sizeof(bit_count_tag));
  transform(block.data());

  std::array<uint8_t, CHECKSUM_SIZE> checksum = {};
  std::memcpy(checksum.data(), state.data(), checksum.size());
  return checksum;
}

static bool ReadSignature(std::span<const uint8_t> data, std::vector<SignatureElement>* elements) {
  if (data.size() < SIGNATURE_HEADER_SIZE) return false;
  const uint32_t count = Read32(data, 0u);
  const size_t first_offset = Read32(data, 4u);
  if (count > MAX_SIGNATURE_ELEMENTS || first_offset > data.size()
      || data.size() - first_offset < count * SIGNATURE_ELEMENT_SIZE) {
    return false;
  }
  for (uint32_t i = 0u; i < count; ++i) {
    const auto element = data.subspan(first_offset + (i * SIGNATURE_ELEMENT_SIZE), SIGNATURE_ELEMENT_SIZE);
    const size_t name_offset = Read32(element, 0u);
    if (name_offset >= data.size()) return false;
    const auto name = data.subspan(name_offset);
    const auto name_end = std::ranges::find(name, uint8_t{0u});
    if (name_end == name.end()) return false;
    elements->push_back({
        .name = std::string(name.begin(), name_end),
        .semantic_index = Read32(element, 4u),
        .system_value = Read32(element, 8u),
        .component_type = Read32(element, 12u),
        .register_index = Read32(element, 16u),
        .mask = element[20],
        .second_mask = element[21],
    });
  }
  return true;
}

static std::vector<uint8_t> WriteSignature(const std::vector<SignatureElement>& elements) {
  std::vector<uint8_t> data;
  std::vector<uint8_t> names;
  std::map<std::string, uint32_t> offsets_by_name;
  const size_t names_offset = SIGNATURE_HEADER_SIZE + (elements.size() * SIGNATURE_ELEMENT_SIZE);
  Append32(&data, static_cast<uint32_t>(elements.size()));
  Append32(&data, SIGNATURE_HEADER_SIZE);
  for (const auto& element : elements) {
    const auto [entry, is_new] =
        offsets_by_name.try_emplace(element.name, static_cast<uint32_t>(names_offset + names.size()));
    if (is_new) {
      names.insert(names.end(), element.name.begin(), element.name.end());
      names.push_back(0u);
    }
    Append32(&data, entry->second);
    Append32(&data, element.semantic_index);
    Append32(&data, element.system_value);
    Append32(&data, element.component_type);
    Append32(&data, element.register_index);
    Append32(&data, element.mask | (static_cast<uint32_t>(element.second_mask) << 8u));
  }
  data.insert(data.end(), names.begin(), names.end());
  data.resize((data.size() + 3u) & ~size_t{3u}, 0xABu);
  return data;
}

// Returns why the shader cannot be read, or null.
static const char* ReadShader(std::span<const uint8_t> code, uint32_t program_version, Shader* shader) {
  if (code.size() < CONTAINER_HEADER_SIZE || Read32(code, 0u) != CHUNK_DXBC
      || Read32(code, CONTAINER_SIZE_OFFSET) != code.size()) {
    return "not a DXBC container";
  }
  if (!std::ranges::equal(ComputeChecksum(code), code.subspan(CHECKSUM_OFFSET, CHECKSUM_SIZE))) return "wrong checksum";
  shader->container_version = Read32(code, CONTAINER_VERSION_OFFSET);
  const uint32_t chunk_count = Read32(code, CHUNK_COUNT_OFFSET);
  if (chunk_count > MAX_CHUNKS || code.size() - CONTAINER_HEADER_SIZE < chunk_count * sizeof(uint32_t)) {
    return "damaged container";
  }
  std::map<uint32_t, uint32_t> counts_by_tag;
  for (uint32_t i = 0u; i < chunk_count; ++i) {
    const size_t offset = Read32(code, CONTAINER_HEADER_SIZE + (i * sizeof(uint32_t)));
    if (offset > code.size() || code.size() - offset < 8u) return "damaged container";
    const uint32_t tag = Read32(code, offset);
    const size_t size = Read32(code, offset + 4u);
    if (code.size() - offset - 8u < size) return "damaged container";
    const auto data = code.subspan(offset + 8u, size);
    ++counts_by_tag[tag];
    shader->chunks.push_back({.tag = tag, .data = {data.begin(), data.end()}});

    if (tag == CHUNK_ISG1 || tag == CHUNK_OSG1 || tag == CHUNK_OSG5) return "unsupported signature";
    if (tag == CHUNK_ISGN && !ReadSignature(data, &shader->inputs)) return "damaged input signature";
    if (tag == CHUNK_OSGN && !ReadSignature(data, &shader->outputs)) return "damaged output signature";
    if (tag == CHUNK_SHEX) {
      if (size < 2u * sizeof(uint32_t) || size % sizeof(uint32_t) != 0u) return "damaged bytecode";
      shader->tokens.resize(size / sizeof(uint32_t));
      std::memcpy(shader->tokens.data(), data.data(), size);
    }
  }
  if (counts_by_tag[CHUNK_ISGN] != 1u || counts_by_tag[CHUNK_OSGN] != 1u || counts_by_tag[CHUNK_SHEX] != 1u) {
    return "unexpected chunks";
  }

  const auto& tokens = shader->tokens;
  if (tokens[0] != program_version) return "unsupported shader model";
  if (tokens[1] != tokens.size()) return "damaged bytecode";
  for (size_t offset = 2u; offset < tokens.size();) {
    const uint32_t opcode = tokens[offset] & 0x7FFu;
    size_t length = (tokens[offset] >> 24u) & 0x7Fu;
    if (opcode == OPCODE_CUSTOM_DATA) {
      length = (offset + 1u < tokens.size() ? tokens[offset + 1u] : 0u);
      if (length < 2u) return "damaged bytecode";
    }
    if (length == 0u || tokens.size() - offset < length) return "damaged bytecode";
    if (opcode >= OPCODE_FIRST_UNSUPPORTED) return "unsupported instruction";
    shader->instructions.push_back({.opcode = opcode, .offset = offset, .length = length});
    offset += length;
  }
  return nullptr;
}

// Uses the shader's signatures and tokens, and keeps its other chunks.
static std::vector<uint8_t> WriteShader(Shader* shader) {
  shader->tokens[1] = static_cast<uint32_t>(shader->tokens.size());
  std::vector<uint8_t> code(CONTAINER_HEADER_SIZE + (shader->chunks.size() * sizeof(uint32_t)));
  for (size_t i = 0u; i < shader->chunks.size(); ++i) {
    auto& [tag, data] = shader->chunks[i];
    if (tag == CHUNK_ISGN) {
      data = WriteSignature(shader->inputs);
    } else if (tag == CHUNK_OSGN) {
      data = WriteSignature(shader->outputs);
    } else if (tag == CHUNK_SHEX) {
      data.resize(shader->tokens.size() * sizeof(uint32_t));
      std::memcpy(data.data(), shader->tokens.data(), data.size());
    }
    const auto offset = static_cast<uint32_t>(code.size());
    std::memcpy(code.data() + CONTAINER_HEADER_SIZE + (i * sizeof(uint32_t)), &offset, sizeof(offset));
    Append32(&code, tag);
    Append32(&code, static_cast<uint32_t>(data.size()));
    code.insert(code.end(), data.begin(), data.end());
  }
  const std::array<uint32_t, 3u> header = {
      shader->container_version,
      static_cast<uint32_t>(code.size()),
      static_cast<uint32_t>(shader->chunks.size()),
  };
  std::memcpy(code.data(), &CHUNK_DXBC, sizeof(CHUNK_DXBC));
  std::memcpy(code.data() + CONTAINER_VERSION_OFFSET, header.data(), sizeof(header));
  std::ranges::copy(ComputeChecksum(code), code.begin() + CHECKSUM_OFFSET);
  return code;
}

// Moves position behind the operand. Returns nothing when the operand is damaged or has 64-bit parts.
static std::optional<Operand> ReadOperand(std::span<const uint32_t> tokens, size_t* position) {
  if (*position >= tokens.size()) return std::nullopt;
  const uint32_t token = tokens[(*position)++];
  Operand operand = {
      .type = (token >> 12u) & 0xFFu,
      .selection_mode = (token >> 2u) & 0x3u,
      .selection = (token >> 4u) & 0xFFu,
      .has_four_components = (token & 0x3u) == 2u,
      .is_extended = (token & EXTENDED_BIT) != 0u,
      .dimension = (token >> 20u) & 0x3u,
  };
  for (uint32_t extension = token; (extension & EXTENDED_BIT) != 0u;) {
    if (*position >= tokens.size()) return std::nullopt;
    extension = tokens[(*position)++];
  }
  if (operand.type == OPERAND_IMMEDIATE32) {
    *position += (operand.has_four_components ? 4u : 1u);
    return operand;
  }
  for (uint32_t i = 0u; i < operand.dimension; ++i) {
    // 0 is a 32-bit value, 2 a register, and 3 the sum of both.
    const uint32_t representation = (token >> (22u + (3u * i))) & 0x7u;
    if (representation != 0u && representation != 2u && representation != 3u) return std::nullopt;
    if (representation != 2u) {
      if (*position >= tokens.size()) return std::nullopt;
      operand.indexes[i] = tokens[(*position)++];
    }
    if (representation != 0u) {
      operand.is_relative = true;
      if (!ReadOperand(tokens, position).has_value()) return std::nullopt;
    }
  }
  return operand;
}

// Returns why SV_Position is not the position input times the matrices of the source, or null.
static const char* CheckPosition(const Shader& shader,
                                 uint32_t position_input,
                                 uint32_t position_output,
                                 PositionSource source) {
  const bool is_fixed_function = (source == PositionSource::FIXED_FUNCTION);
  const uint32_t buffer_register = (is_fixed_function ? 0u : 4u);
  const uint32_t buffer_space = (is_fixed_function ? 0u : 2u);
  const uint32_t min_row_count = (is_fixed_function ? 39u : 4u);
  // World, view and projection, or all of them in one matrix.
  const auto first_rows = (is_fixed_function ? std::vector{15u, 23u, 35u} : std::vector{0u});
  constexpr const char* NOT_A_TRANSFORM = "SV_Position is not a plain transform of POSITION";

  // What each component of a register holds: (stage * 4) + component of the position after that many matrices, or
  // nothing.
  using Tags = std::array<std::optional<uint32_t>, 4u>;
  std::vector<Tags> temp_tags;
  std::array<Tags, 32u> output_tags = {};
  std::optional<uint32_t> buffer_id;
  uint32_t block_depth = 0u;

  const auto get_source_tags = [&](const Operand& operand) {
    Tags tags = {};
    if (!operand.has_four_components || operand.selection_mode != SELECT_SWIZZLE || operand.is_extended
        || operand.is_relative || operand.dimension != 1u) {
      return tags;
    }
    for (uint32_t i = 0u; i < 4u; ++i) {
      const uint32_t component = (operand.selection >> (2u * i)) & 0x3u;
      if (operand.type == OPERAND_INPUT && operand.indexes[0] == position_input) {
        tags[i] = component;
      } else if (operand.type == OPERAND_TEMP && operand.indexes[0] < temp_tags.size()) {
        tags[i] = temp_tags[operand.indexes[0]][component];
      }
    }
    return tags;
  };
  // Returns false when the written register is unknown.
  const auto write_tags = [&](const Operand& operand, const Tags& tags) {
    const bool is_output = (operand.type == OPERAND_OUTPUT);
    if (!is_output && operand.type != OPERAND_TEMP) return true;
    const uint32_t index = operand.indexes[0];
    if (operand.is_relative || operand.dimension != 1u || !operand.has_four_components || operand.selection_mode != 0u
        || index >= (is_output ? output_tags.size() : temp_tags.size())) {
      return false;
    }
    auto& written_tags = (is_output ? output_tags[index] : temp_tags[index]);
    for (uint32_t i = 0u; i < 4u; ++i) {
      if ((operand.selection & (1u << i)) != 0u) {
        written_tags[i] = tags[i];
      }
    }
    return true;
  };

  for (const auto& instruction : shader.instructions) {
    const auto& [opcode, offset, length] = instruction;
    const auto tokens = std::span(shader.tokens).subspan(offset, length);
    if (opcode == OPCODE_DCL_TEMPS && length == 2u) {
      if (tokens[1] > MAX_TEMPS) return "damaged bytecode";
      temp_tags.resize(tokens[1]);
    } else if (opcode == OPCODE_DCL_CONSTANT_BUFFER && length == 7u) {
      // Operand, range id, first register, last register, row count and space.
      if (tokens[3] == buffer_register && tokens[4] == buffer_register && tokens[5] >= min_row_count
          && tokens[6] == buffer_space) {
        buffer_id = tokens[2];
      }
    }
    if (IsDeclaration(instruction)) continue;
    if (std::ranges::find(UNSUPPORTED_OPCODES, opcode) != UNSUPPORTED_OPCODES.end()) return "unsupported flow control";
    if (std::ranges::find(BLOCK_START_OPCODES, opcode) != BLOCK_START_OPCODES.end()) {
      ++block_depth;
      continue;
    }
    if (std::ranges::find(BLOCK_END_OPCODES, opcode) != BLOCK_END_OPCODES.end()) {
      if (block_depth == 0u) return "damaged bytecode";
      --block_depth;
      continue;
    }
    if (std::ranges::find(BLOCK_OPCODES, opcode) != BLOCK_OPCODES.end()) continue;

    size_t position = 1u;
    for (uint32_t extension = tokens[0]; (extension & EXTENDED_BIT) != 0u;) {
      if (position >= tokens.size()) return "damaged bytecode";
      extension = tokens[position++];
    }
    if (position == tokens.size()) continue;
    const auto destination = ReadOperand(tokens, &position);
    if (!destination.has_value()) return "damaged bytecode";

    Tags tags = {};
    const bool is_plain = (tokens[0] & (SATURATE_BIT | EXTENDED_BIT)) == 0u;
    if (is_plain && opcode == OPCODE_MOV) {
      const auto moved = ReadOperand(tokens, &position);
      if (!moved.has_value()) return "damaged bytecode";
      tags = get_source_tags(*moved);
    } else if (is_plain && opcode == OPCODE_DP4 && std::has_single_bit(destination->selection)) {
      auto vector = ReadOperand(tokens, &position);
      auto row = ReadOperand(tokens, &position);
      if (!vector.has_value() || !row.has_value()) return "damaged bytecode";
      if (vector->type == OPERAND_CONSTANT_BUFFER) {
        std::swap(vector, row);
      }
      const auto component = static_cast<uint32_t>(std::countr_zero(destination->selection));
      const auto vector_tags = get_source_tags(*vector);
      const uint32_t stage = vector_tags[0].value_or(0u) / 4u;
      bool is_whole_vector = (stage < first_rows.size());
      for (uint32_t i = 0u; i < 4u; ++i) {
        is_whole_vector &= (vector_tags[i] == (stage * 4u) + i);
      }
      if (is_whole_vector && component < 4u && row->type == OPERAND_CONSTANT_BUFFER && row->has_four_components
          && row->selection_mode == SELECT_SWIZZLE && row->selection == SWIZZLE_XYZW && !row->is_extended
          && !row->is_relative && row->dimension == 3u && row->indexes[0] == buffer_id
          && row->indexes[1] == buffer_register && row->indexes[2] == first_rows[stage] + component) {
        tags[component] = ((stage + 1u) * 4u) + component;
      }
    }
    // A block may not run, or run more than once.
    if (block_depth != 0u) {
      tags = {};
    }
    if (!write_tags(*destination, tags)) return NOT_A_TRANSFORM;
    if (std::ranges::find(TWO_DESTINATION_OPCODES, opcode) != TWO_DESTINATION_OPCODES.end()) {
      const auto second_destination = ReadOperand(tokens, &position);
      if (!second_destination.has_value()) return "damaged bytecode";
      if (!write_tags(*second_destination, {})) return NOT_A_TRANSFORM;
    }
  }
  for (uint32_t i = 0u; i < 4u; ++i) {
    if (output_tags[position_output][i] != (first_rows.size() * 4u) + i) return NOT_A_TRANSFORM;
  }
  return nullptr;
}

// Inserts the declarations before dcl_temps or the first instruction that is not a declaration, and the code before the
// instruction at code_offset, which must not be a declaration.
static void InsertTokens(Shader* shader,
                         std::span<const uint32_t> declarations,
                         std::span<const uint32_t> code,
                         size_t code_offset) {
  const auto declarations_end = std::ranges::find_if(shader->instructions, [](const Instruction& instruction) {
    return instruction.opcode == OPCODE_DCL_TEMPS || !IsDeclaration(instruction);
  });
  auto& tokens = shader->tokens;
  tokens.insert(tokens.begin() + static_cast<ptrdiff_t>(code_offset), code.begin(), code.end());
  tokens.insert(tokens.begin() + static_cast<ptrdiff_t>(declarations_end->offset),
                declarations.begin(), declarations.end());
}

}  // namespace internal

static PatchedShader PatchVertexShader(std::span<const uint8_t> code) {
  internal::Shader shader;
  if (const char* refusal = internal::ReadShader(code, internal::VERTEX_SHADER_5_1, &shader); refusal != nullptr) {
    return {.refusal = refusal};
  }

  const auto position_input = std::ranges::find_if(shader.inputs, [](const auto& element) {
    return element.name == "POSITION" && element.semantic_index == 0u;
  });
  const auto position_output =
      std::ranges::find(shader.outputs, internal::SYSTEM_VALUE_POSITION, &internal::SignatureElement::system_value);
  if (position_input == shader.inputs.end() || position_output == shader.outputs.end()) {
    return {.refusal = "no position"};
  }
  if (std::ranges::any_of(shader.outputs, [](const auto& element) {
        return element.register_index >= internal::MOTION_REGISTER;
      })) {
    return {.refusal = "no free output registers"};
  }
  const uint32_t last_input =
      std::ranges::max_element(shader.inputs, {}, &internal::SignatureElement::register_index)->register_index;
  if (last_input > internal::MAX_VERTEX_INPUT_REGISTER) return {.refusal = "no free input registers"};
  if (shader.instructions.empty() || shader.instructions.back().opcode != internal::OPCODE_RET
      || std::ranges::count(shader.instructions, internal::OPCODE_RET, &internal::Instruction::opcode) != 1) {
    return {.refusal = "does not end with its only ret"};
  }

  const uint32_t position_register = position_input->register_index;
  PatchedShader result = {
      .position_semantic = position_input->name,
      .position_semantic_index = position_input->semantic_index,
  };
  for (const auto source : {PositionSource::FIXED_FUNCTION, PositionSource::PROGRAMMABLE}) {
    result.position_source = source;
    result.refusal = internal::CheckPosition(shader, position_register, position_output->register_index, source);
    if (result.refusal == nullptr) break;
  }
  if (result.refusal != nullptr) return result;

  const uint32_t previous_input = last_input + 1u;
  shader.inputs.push_back({
      .name = "RENODX_PREVIOUS_POSITION",
      .register_index = previous_input,
      .second_mask = 0xFu,
  });
  std::vector<uint32_t> declarations = {0x0300005Fu, 0x001010F2u, previous_input};
  for (uint32_t i = 0u; i < 8u; ++i) {
    const uint32_t register_index = previous_input + 1u + i;
    shader.inputs.push_back({
        .name = "RENODX_MOTION_MATRIX",
        .semantic_index = i,
        .register_index = register_index,
        .second_mask = 0xFu,
    });
    // dcl_input v[register_index].xyzw
    declarations.insert(declarations.end(), {0x0300005Fu, 0x001010F2u, register_index});
  }
  std::vector<uint32_t> instructions;
  for (uint32_t i = 0u; i < 2u; ++i) {
    const uint32_t register_index = internal::MOTION_REGISTER + i;
    const uint32_t input = (i == 0u ? position_register : previous_input);
    shader.outputs.push_back({.name = "RENODX_MOTION", .semantic_index = i, .register_index = register_index});
    // dcl_output o[register_index].xyzw
    declarations.insert(declarations.end(), {0x03000065u, 0x001020F2u, register_index});
    for (uint32_t component = 0u; component < 4u; ++component) {
      // dp4 o[register_index].component, v[input].xyzw, v[matrix row].xyzw
      instructions.insert(instructions.end(), {
                                                  0x07000011u,
                                                  0x00102002u | (0x10u << component),
                                                  register_index,
                                                  0x00101E46u,
                                                  input,
                                                  0x00101E46u,
                                                  previous_input + 1u + (4u * i) + component,
                                              });
    }
  }
  internal::InsertTokens(&shader, declarations, instructions, shader.instructions.back().offset);
  result.code = internal::WriteShader(&shader);
  return result;
}

static PatchedShader PatchPixelShader(std::span<const uint8_t> code) {
  internal::Shader shader;
  if (const char* refusal = internal::ReadShader(code, internal::PIXEL_SHADER_5_1, &shader); refusal != nullptr) {
    return {.refusal = refusal};
  }
  if (shader.outputs.size() != 1u || shader.outputs[0].semantic_index != 0u
      || !std::ranges::equal(shader.outputs[0].name, std::string_view("sv_target"), [](unsigned char a, char b) {
           return std::tolower(a) == b;
         })) {
    return {.refusal = "SV_Target 0 is not the only output"};
  }
  if (std::ranges::any_of(shader.inputs, [](const auto& element) {
        return element.register_index == internal::MOTION_REGISTER
               || element.register_index == internal::MOTION_REGISTER + 1u;
      })) {
    return {.refusal = "no free input registers"};
  }
  const auto first_instruction = std::ranges::find_if_not(shader.instructions, internal::IsDeclaration);
  if (first_instruction == shader.instructions.end()) return {.refusal = "damaged bytecode"};

  for (uint32_t i = 0u; i < 2u; ++i) {
    shader.inputs.push_back({
        .name = "RENODX_MOTION",
        .semantic_index = i,
        .register_index = internal::MOTION_REGISTER + i,
        .second_mask = 0xFu,
    });
  }
  shader.outputs.push_back({.name = shader.outputs[0].name, .semantic_index = 1u, .register_index = 1u});
  std::vector<uint32_t> declarations = {
      // dcl_input_ps linear v14.xyzw
      0x03001062u, 0x001010F2u, internal::MOTION_REGISTER,
      // dcl_input_ps linear v15.xyzw
      0x03001062u, 0x001010F2u, internal::MOTION_REGISTER + 1u,
      // dcl_output o1.xyzw
      0x03000065u, 0x001020F2u, 1u,
  };
  uint32_t temp = 0u;
  const auto temps = std::ranges::find(shader.instructions, internal::OPCODE_DCL_TEMPS, &internal::Instruction::opcode);
  if (temps == shader.instructions.end()) {
    declarations.insert(declarations.end(), {0x02000068u, 2u});
  } else {
    if (temps->length != 2u || shader.tokens[temps->offset + 1u] > internal::MAX_TEMPS - 2u) {
      return {.refusal = "damaged bytecode"};
    }
    temp = shader.tokens[temps->offset + 1u];
    shader.tokens[temps->offset + 1u] += 2u;
  }
  const std::array instructions = {
      // div r[temp].xyz, v14.xyzx, v14.wwww
      0x0700000Eu, 0x00100072u, temp, 0x00101246u, internal::MOTION_REGISTER, 0x00101FF6u, internal::MOTION_REGISTER,
      // div r[temp + 1].xy, v15.xyxx, v15.wwww
      0x0700000Eu, 0x00100032u, temp + 1u, 0x00101046u, internal::MOTION_REGISTER + 1u,
      0x00101FF6u, internal::MOTION_REGISTER + 1u,
      // add o1.xy, r[temp + 1].xyxx, -r[temp].xyxx
      0x08000000u, 0x00102032u, 1u, 0x00100046u, temp + 1u, 0x80100046u, 0x00000041u, temp,
      // mov o1.zw, r[temp].zzzz
      0x05000036u, 0x001020C2u, 1u, 0x00100AA6u, temp,
  };
  internal::InsertTokens(&shader, declarations, instructions, first_instruction->offset);
  return {.code = internal::WriteShader(&shader)};
}

}  // namespace ffxi_motion
