# RenoDX for Final Fantasy XI

HDR, tone mapping and anti-aliasing mod for **Final Fantasy XI**. The game runs through **dgVoodoo2** on Direct3D 12.

## Requirements

- **Launcher**: Developed and tested only with **Ashita 4**. The vanilla client and Windower may also work, but are untested.
- **4GB patch**: `...\SquareEnix\PlayOnlineViewer\pol.exe` must be patched with [NTCore's 4GB Patch](https://ntcore.com/software/4gb-patch/). See [4GB Patch](#4gb-patch).
- **dgVoodoo2**: Version [2.87.8](https://github.com/dege-diosg/dgVoodoo2/releases/tag/v2.87.8) (config version `0x287`). The release zip includes it with the right settings. Newer versions are untested. `dgVoodoo.conf` needs:
  - `[General]` `OutputAPI = d3d12_fl12_0`, `FullScreenMode = false`
  - `[GeneralExt]` `PresentationModel = flip_discard`, `ColorSpace = appdriven`
  - `[DirectX]` `VRAM = 4096`, `dgVoodooWatermark = false`, `Filtering = appdriven` (the addon applies its own **Anisotropic Filtering** setting)
  - `[DirectXExt]` `Default3DRenderFormat = argb16161616`, `Dithering = disabled`
- **ReShade**: 32-bit [ReShade](https://reshade.me/) 6.8.0 or newer with full add-on support (tested with 6.9.1), loaded as `dxgi.dll` in `...\SquareEnix\PlayOnlineViewer\`.

## Installation

1. Download [renodx-ffxi.zip](https://github.com/Red-BY/renodx/releases/download/ffxi-snapshot/renodx-ffxi.zip) and extract all files into `...\SquareEnix\PlayOnlineViewer\`.
2. Apply the [4GB Patch](#4gb-patch) and install **ReShade**. See [Requirements](#requirements).
3. Start the game, press `Home` to open ReShade and select **RenoDX for Final Fantasy XI** under **Add-ons**.

To update, extract all files again, but keep your `dgVoodoo.conf` if you changed it. RenoDX settings are in `ReShade.ini` and are not changed.

### Anti-Aliasing Files

The release zip includes these files. If you build the mod yourself, put them next to `renodx-ffxi.addon32`.

- **All methods**: `renodx-ffxi-helper.exe`. Always use an addon and helper from the same build.
- **DLAA**: `nvngx_dlss.dll` 310.9.16 from [NVIDIA's DLSS repository](https://github.com/NVIDIA/DLSS/tree/v310.9.16/lib/Windows_x86_64/rel).
- **FSR 3** and **FSR 4**: `amd_fidelityfx_loader_dx12.dll` and `amd_fidelityfx_upscaler_dx12.dll` from [AMD's FSR SDK 2.4.0](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/tree/v2.4.0/Kits/FidelityFX/signedbin).

FSR also needs the [Microsoft Visual C++ Redistributable](https://aka.ms/vc14/vc_redist.x64.exe) (x64), which is not in the zip.

## Recommended Game Settings

Set these in Final Fantasy XI Config, or in your launcher's settings if it has its own:

- **Window mode**: `Borderless Window`.
- **Background resolution**: with anti-aliasing on, start with your screen resolution, for example `3840x2160` on a 4K screen. Its cost grows with this resolution: `4096x4096` has about twice as many pixels as `3840x2160`. Raise it only if your GPU has room. The **Performance** page shows what it costs.
- **Anti-Aliasing Method**: use `DLAA` on NVIDIA RTX GPUs and `FSR 4` on Radeon RX 6000 and newer. `FSR 3` works on a wide variety of GPUs. See [Anti-Aliasing Files](#anti-aliasing-files) for what each one needs.
- **DLAA Preset**: keep `K`, the best choice for most players. If your GPU struggles, try the lighter `E` or `F` (CNN). `L` and `M` are very heavy and are not recommended here: they are made for upscaling from low resolutions, which DLAA does not do.

[Portfix](https://github.com/voetre/portfix) is also recommended, but not required. It fixes several of the game's visual effects and supports Ashita and Windower.

## 4GB Patch

Without the patch, the game can use only 2 GB of memory. It can then crash when ReShade reloads its effects, for example after a change of **Output Mode**.

1. If `pol.exe.Backup` already exists next to `pol.exe` and PlayOnline has updated `pol.exe` since it was made, delete or rename that backup. The tool keeps an existing backup, so undoing the patch would otherwise restore an outdated `pol.exe`.
2. Download the tool from the [official page](https://ntcore.com/software/4gb-patch/) and select `...\SquareEnix\PlayOnlineViewer\pol.exe`. The tool saves the original as `pol.exe.Backup`.
3. Start the game, open the RenoDX overlay and select **Info**. **4GB Patch** is `On` when the running game can use more than 2 GB of memory. If it is `Missing`, the patch is not active. The **HDR** page then also shows a notice, and `ReShade.log` has a line that starts with `The 4GB patch is missing`.

A PlayOnline update can replace `pol.exe` and remove the patch. If **4GB Patch** is `Missing` again, repeat these steps.

The patch changes `pol.exe`, so its Square Enix signature is no longer valid. To undo the patch, delete `pol.exe` and rename `pol.exe.Backup` to `pol.exe`. If the patched game does not start, NTCore's separate 4GB Loader may help because it does not change the file, but it has not been tested with Ashita.

## Known Issues

- **Untested GPUs**: `FSR 4`, and all anti-aliasing on AMD and Intel GPUs, are untested.
- **Restarts**: **Anisotropic Filtering** changes apply after a game restart. Turning anti-aliasing on for the first time also needs one.

The full list is under [Known Limitations](./docs/technical.md#known-limitations). Report problems in the [RenoDX Discord](https://discord.com/invite/renodx). Include the version from `renodx-ffxi-version.txt`, `ReShade.log`, and `renodx-ffxi-helper.log` if you use anti-aliasing.

## Development

- [Technical notes](./docs/technical.md): how the mod works, all known limitations, Prism, and how to build it.
- [Capability inventory](./docs/capabilities.md): what the addon uses from RenoDX and ReShade, and why.
- [Manual verification](./docs/testing.md): in-game checks after a change.
- [Glossary](./GLOSSARY.md) and [wrapper decision record](./docs/adr/0001-wrapper-and-float-rt-baseline.md).

## Credits

- **[Luma Framework](https://github.com/Filoppi/Luma-Framework)** by Filippo Tarpini and contributors, including Hlib Omelchenko: reference for running DLSS from a 32-bit game and for motion vectors. No Luma code is included.
- **NVIDIA DLSS**: **DLAA** uses NVIDIA DLSS. `nvngx_dlss.dll` and the NVIDIA library in `renodx-ffxi-helper.exe` are under the [NVIDIA RTX SDKs License](./release/renodx-ffxi-nvidia-license.txt), not this repository's MIT License. This mod is not affiliated with or endorsed by NVIDIA.
- **[AMD FSR SDK](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK)**: used for **FSR 3** and **FSR 4**, under AMD's own terms. This mod is not affiliated with or endorsed by AMD.
- **[dgVoodoo2](https://github.com/dege-diosg/dgVoodoo2)** by Dege, under its own terms.
- **[Prism](https://oopydoopy.github.io/Prism-Primary-Tool/)** by OopyDoopy (MIT).
- **Other software**: see [renodx-ffxi-notices.txt](./release/renodx-ffxi-notices.txt).
