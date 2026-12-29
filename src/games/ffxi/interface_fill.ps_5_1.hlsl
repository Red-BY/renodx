#include "./common.hlsli"

// Copies the display buffer to the addon's UI buffer.
float4 main(float4 position : SV_POSITION) : SV_TARGET {
  float4 color = t0[0].Load(int3(position.xy, 0));
  if (IsUiScaled()) color.rgb /= UI_HEADROOM;
  return saturate(color);
}
