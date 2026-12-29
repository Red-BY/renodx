#define FFXI_INTERFACE_COMPOSITE_ARRAY
#include "./common.hlsli"

// Second composite draw, with MAX blending: the interface up to UI white.
float4 main(
    float4 v0 : SV_POSITION,
    float4 v1 : TEXCOORD8,
    float4 v2 : COLOR0,
    nointerpolation float3 v3 : COLOR1,
    float4 v4 : TEXCOORD9,
    float4 v5 : TEXCOORD0) : SV_TARGET {
  return ComputeInterfaceComposite(v5.xy, v3, false);
}
