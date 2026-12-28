#include "./common.hlsli"

// Second draw back to the display, with MAX blending: the interface up to UI white.
float4 main(float4 position : SV_POSITION) : SV_TARGET {
  float4 color = t0[0].Load(int3(position.xy, 0));
  if (IsUiScaled()) color.rgb *= UI_HEADROOM;
  // The UI buffer holds colors outside BT.709 as 0. Keep the display's negative value there.
  color.rgb = (color.rgb > 0.f) ? saturate(color.rgb) : -65504.f;
  return color;
}
