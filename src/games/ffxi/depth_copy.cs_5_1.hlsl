// Copies the depth plane of the game's R24G8 depth buffer to the R32_FLOAT texture shared with the helper.
cbuffer Params : register(b0) {
  uint width;
  uint height;
};

Texture2D<float> depth_in : register(t0);
RWTexture2D<float> depth_out : register(u0);

// helper_bridge.hpp creates its root signature from this shader.
[RootSignature("RootConstants(num32BitConstants = 2, b0), DescriptorTable(SRV(t0)), DescriptorTable(UAV(u0))")]
[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID) {
  if (any(id.xy >= uint2(width, height))) return;
  depth_out[id.xy] = depth_in.Load(int3(id.xy, 0));
}
