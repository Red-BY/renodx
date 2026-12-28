#include "./common.hlsli"

// First draw back to the display, with MIN blending: highlights stay, but never above the display.
float4 main(float4 position : SV_POSITION) : SV_TARGET {
  float4 color = t0[0].Load(int3(position.xy, 0));
  if (IsUiScaled()) color.rgb *= UI_HEADROOM;
  return color;
}
