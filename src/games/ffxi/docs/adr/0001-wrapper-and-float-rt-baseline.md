# Pin dgVoodoo2 0x287 D3D12 + Ashita 4 with Native Float16 3D Render Targets

Final Fantasy XI is a 32-bit Direct3D 8 game with no native modern shader or HDR pipeline. We pin the mod baseline to **dgVoodoo2 v2.87 (`0x287`)** using `OutputAPI = d3d12_fl12_0`, **Ashita 4** in Windowed/Borderless mode, and dgVoodoo2's native `Default3DRenderFormat = argb16161616` with `Dithering = disabled` while keeping `ColorSpace = appdriven` so RenoDX owns the swapchain `HDR10`/`SDR` output via `SwapChainPass`.

## Considered Options

- **dgVoodoo2 D3D11 (`d3d11_fl11_0`)**: More common in existing dgVoodoo2 RenoDX mods (such as `castlevanialos`), but the target environment uses D3D12. We retain D3D11 only as an explicit fallback if DevKit inspection or resource handling hits a D3D12-specific blocker.
- **RenoDX-only resource upgrades with `Default3DRenderFormat = auto` (8-bit)**: Forces C++ hooks to intercept and upgrade every dgVoodoo2-internal D3D12 render target and view alias. Letting dgVoodoo2 natively allocate 16-bit float 3D render targets reduces hook fragility while leaving RenoDX free to upgrade only any remaining UNORM buffers.
- **Allowing Display Commander / REST alongside RenoDX**: Display Commander hooks swapchain/HDR presentation and conflicts with RenoDX's `SwapChainPass` and color-space management; REST can interfere with shader/RT tracking. Both are excluded from the supported stack.

## Consequences

- Every dgVoodoo2 version upgrade or major config change can alter synthesized D3D12 shader hashes, so `dgVoodoo.conf` (`0x287`) is part of the mod contract.
- Because the game and wrapper are 32-bit, all RenoDX builds must target `x86` (`renodx-ffxi.addon32`).
- True HDR headroom still depends on DevKit confirming that dgVoodoo2's generated scene/lighting shaders can be unclamped above `1.0`; if not, we stop and re-evaluate rather than inverse-tonemapping SDR.
