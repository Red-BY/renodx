# Final Fantasy XI (RenoDX)

Domain language for the Final Fantasy XI RenoDX mod targeting the 32-bit Direct3D 8 game running under Ashita 4 and dgVoodoo2 (Direct3D 12).

## Language

**Wrapper Stack**:
The layered graphics chain in which Final Fantasy XI's Direct3D 8 calls pass through Ashita 4 and dgVoodoo2 into Direct3D 12.
_Avoid_: translation layer, proxy chain, hook stack

**Generated Shader**:
A Direct3D 12 shader synthesized by dgVoodoo2 from Direct3D 8 fixed-function state or legacy shaders, tied to a pinned dgVoodoo2 version and configuration.
_Avoid_: translated shader, emulated shader

**Scene Buffer**:
A high-precision intermediate render target that holds the 3D scene as transfer-encoded RGB, with values above 1, before tone mapping and display encoding.
_Avoid_: HDR buffer, working RT, float target

**UI Boundary**:
The point in a frame where 3D scene rendering ends and 2D game HUD or Ashita 4 overlays begin.
_Avoid_: HUD pass, overlay split

**Output Mode**:
The user-selected display encoding (`SDR` or `HDR10`) that controls both final presentation encoding and swapchain color space.
_Avoid_: HDR toggle, color mode

**Baseline Config**:
The pinned dgVoodoo2 configuration required by the mod so **Generated Shaders** and **Scene Buffer** allocations remain deterministic across installs.
_Avoid_: preset ini, wrapper settings
