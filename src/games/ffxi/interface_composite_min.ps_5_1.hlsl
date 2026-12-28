#define FFXI_INTERFACE_COMPOSITE_ARRAY
#include "./common.hlsli"

// First composite draw, with MIN blending: highlights stay, but never above the display.
float4 main(
    float4 v0 : SV_POSITION,
    float4 v1 : TEXCOORD8,
    float4 v2 : COLOR0,
    nointerpolation float3 v3 : COLOR1,
    float4 v4 : TEXCOORD9,
    float4 v5 : TEXCOORD0) : SV_TARGET {
  return ComputeInterfaceComposite(v5.xy, v3, true);
}
