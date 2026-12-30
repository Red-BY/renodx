/*
 * Copyright (C) 2026 Carlos Lopez
 * SPDX-License-Identifier: MIT
 */

#pragma once

// HLSL cs_5_1 sources, compiled when the helper starts. All of them use the same root signature: b0, t0, u0 and t1.
namespace ffxi_helper {

// Comes before each of the sources below.
constexpr char COMMON_HLSL[] = R"(
cbuffer Constants : register(b0) {
  // Current clip space to previous clip space, for column vectors.
  row_major float4x4 reproj;
  float2 size;
  float2 jitter;
  uint use_object_motion;
};

// A viewport that moved left or up leaves the last column or row undrawn. Their pixels use the closest drawn one.
uint2 GetDrawnPixel(uint2 pixel) {
  return min(pixel, uint2(size) - 1u - uint2(jitter < 0.f));
}
)";

constexpr char MOTION_VECTORS_CS[] = R"(
Texture2D<float> depth_texture : register(t0);
Texture2D<float4> object_motion_texture : register(t1);
RWTexture2D<float2> motion_texture : register(u0);

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID) {
  const int3 drawn_pixel = int3(GetDrawnPixel(id.xy), 0);
  const float depth = depth_texture.Load(drawn_pixel);
  const float4 object_motion = object_motion_texture.Load(drawn_pixel);
  // z is 1 - depth of the surface that wrote the motion. A later surface in front of it has only camera motion.
  if (use_object_motion != 0u && all(isfinite(object_motion)) && object_motion.z > 0.f
      && abs((1.f - depth) - object_motion.z) <= 0.01f * object_motion.z) {
    motion_texture[id.xy] = object_motion.xy;
    return;
  }
  const float2 current_pixel = float2(id.xy) + 0.5f - jitter;
  const float2 current_uv = current_pixel / size;
  const float4 current_clip = float4(2.f * current_uv.x - 1.f, 1.f - 2.f * current_uv.y, depth, 1.f);
  const float4 previous_clip = mul(reproj, current_clip);
  float2 motion;
  if (previous_clip.w <= 1e-6f) {
    motion = 0.f;
  } else {
    const float2 previous_ndc = previous_clip.xy / previous_clip.w;
    motion = float2(0.5f * previous_ndc.x + 0.5f, 0.5f - 0.5f * previous_ndc.y) * size - current_pixel;
  }
  motion_texture[id.xy] = motion;
}
)";

constexpr char DEBUG_DEPTH_CS[] = R"(
Texture2D<float> depth_texture : register(t0);
RWTexture2D<float4> output_texture : register(u0);

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID) {
  const float depth = depth_texture.Load(int3(id.xy, 0));
  // Magenta marks the far plane.
  if (depth >= 0.999999f) {
    output_texture[id.xy] = float4(1.f, 0.f, 1.f, 1.f);
    return;
  }
  // The game's depth is 1 - 0.1 / distance. Logarithmic, so that near and far surfaces are both visible.
  const float distance = 0.1f / (1.f - depth);
  output_texture[id.xy] = float4(saturate(log2(distance) / log2(1000.f)).xxx, 1.f);
}
)";

constexpr char DEBUG_MOTION_CS[] = R"(
Texture2D<float2> motion_texture : register(t0);
RWTexture2D<float4> output_texture : register(u0);

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID) {
  const float2 motion = motion_texture.Load(int3(id.xy, 0));
  if (!all(isfinite(motion))) {
    output_texture[id.xy] = 1.f;
    return;
  }
  float3 color = 0.1f;
  // atan2(0, 0) is undefined.
  if (any(motion != 0.f)) {
    const float hue = frac(atan2(motion.y, motion.x) / (2.f * 3.14159265f));
    const float3 hue_color = saturate(abs(frac(hue + float3(0.f, 2.f / 3.f, 1.f / 3.f)) * 6.f - 3.f) - 1.f);
    color = lerp(color, hue_color, saturate(log2(1.f + length(motion)) / log2(65.f)));
  }
  output_texture[id.xy] = float4(color, 1.f);
}
)";

// The Scene Buffer holds sRGB-encoded values without an upper limit. The upscaler needs linear ones.
constexpr char SRGB_DECODE_CS[] = R"(
Texture2D<float4> input_texture : register(t0);
RWTexture2D<float4> linear_texture : register(u0);

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID) {
  float3 color = input_texture.Load(int3(GetDrawnPixel(id.xy), 0)).rgb;
  color = max(0.f, isfinite(color) ? color : 0.f);
  color = color <= 0.04045f ? color / 12.92f : pow((color + 0.055f) / 1.055f, 2.4f);
  linear_texture[id.xy] = float4(color, 1.f);
}
)";

// Encodes the upscaler's output and takes the alpha from the original scene.
constexpr char SRGB_ENCODE_CS[] = R"(
Texture2D<float4> linear_texture : register(t0);
Texture2D<float4> input_texture : register(t1);
RWTexture2D<float4> output_texture : register(u0);

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID) {
  float3 color = linear_texture.Load(int3(id.xy, 0)).rgb;
  color = max(0.f, isfinite(color) ? color : 0.f);
  color = color <= 0.0031308f ? color * 12.92f : 1.055f * pow(color, 1.f / 2.4f) - 0.055f;
  output_texture[id.xy] = float4(color, input_texture.Load(int3(GetDrawnPixel(id.xy), 0)).a);
}
)";

}  // namespace ffxi_helper
