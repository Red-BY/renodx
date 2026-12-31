# Pin dgVoodoo2 0x287 D3D12 + Ashita 4 with 16-bit 3D Render Targets

Final Fantasy XI is a 32-bit Direct3D 8 game with no native modern shader or HDR pipeline. We pin the mod baseline to **dgVoodoo2 v2.87 (`0x287`)** using `OutputAPI = d3d12_fl12_0`, **Ashita 4** in Windowed/Borderless mode, and dgVoodoo2's `Default3DRenderFormat = argb16161616` with `Dithering = disabled` while keeping `ColorSpace = appdriven` so RenoDX owns the swapchain `HDR10`/`SDR` output via `SwapChainPass`. This setting allocates `r16g16b16a16_typeless` resources that dgVoodoo2 views as `r16g16b16a16_unorm`; the addon upgrades those views to `r16g16b16a16_float`.

## Considered Options

- **dgVoodoo2 D3D11 (`d3d11_fl11_0`)**: More common in existing dgVoodoo2 RenoDX mods (such as `castlevanialos`), but the target environment uses D3D12. The addon has no D3D11 support. We would add it only if DevKit inspection or resource handling hits a D3D12-specific blocker.
- **RenoDX-only resource upgrades with `Default3DRenderFormat = auto` (8-bit)**: Forces C++ hooks to intercept and upgrade every dgVoodoo2-internal D3D12 render target and view alias. Letting dgVoodoo2 allocate 16-bit-per-channel 3D render targets means RenoDX only has to change view formats to float on the large targets, which reduces hook fragility.
- **Allowing Display Commander / REST alongside RenoDX**: Display Commander hooks swapchain/HDR presentation and conflicts with RenoDX's `SwapChainPass` and color-space management; REST can interfere with shader/RT tracking. Both are excluded from the supported stack.

## Consequences

- Every dgVoodoo2 version upgrade or major config change can alter synthesized D3D12 shader hashes, so `dgVoodoo.conf` (`0x287`) is part of the mod contract.
- Because the game and wrapper are 32-bit, all RenoDX builds must target `x86` (`renodx-ffxi.addon32`).
- HDR headroom requires both the float view upgrade and a replacement for each generated shader that saturates RGB. Generated shaders without a replacement still clamp at `1.0`. We extend headroom by replacing those shaders, not by inverse-tonemapping SDR.
