# RenoDX for Final Fantasy XI

RenoDX HDR and tone mapping mod for **Final Fantasy XI** (32-bit Direct3D 8) running through **dgVoodoo2 v2.87 (`0x287`)** on Direct3D 12.

See [GLOSSARY.md](./GLOSSARY.md) for project terminology and [docs/adr/0001-wrapper-and-float-rt-baseline.md](./docs/adr/0001-wrapper-and-float-rt-baseline.md) for the wrapper/render-target decision record.

## Requirements & Baseline Config

Because dgVoodoo2 synthesizes the D3D12 shaders from Direct3D 8 fixed-function state, shader hashes depend on the dgVoodoo2 version and backend:

- **Launcher**: Developed and tested only with **Ashita 4**. The vanilla client and Windower may also work, but are untested.
- **4GB patch**: `...\SquareEnix\PlayOnlineViewer\pol.exe` must be patched with [NTCore's 4GB Patch](https://ntcore.com/software/4gb-patch/). See [4GB Patch](#4gb-patch).
- **dgVoodoo2**: Version `0x287` (`v2.87`) with the following baseline settings in `dgVoodoo.conf`:
  - `[General]` `OutputAPI = d3d12_fl12_0`, `FullScreenMode = false`
  - `[GeneralExt]` `PresentationModel = flip_discard`, `ColorSpace = appdriven`
  - `[DirectX]` `Filtering = appdriven` (the addon applies its own **Anisotropic Filtering** setting)
  - `[DirectXExt]` `Default3DRenderFormat = argb16161616`, `Dithering = disabled`
- **ReShade**: 32-bit ReShade loaded as `dxgi.dll` in `...\SquareEnix\PlayOnlineViewer\`.
- **Unsupported addons**: Disable **Display Commander** and **ReshadeEffectShaderToggler (REST)** alongside RenoDX (`relimiter.addon32` is fine).

### Recommended Game Settings

Set these in Final Fantasy XI Config, or in your launcher's settings if it has its own:

- **Window mode**: `Borderless Window`.
- **Background resolution**: with anti-aliasing on, start with your screen resolution, for example `3840x2160` on a 4K screen. Its cost grows with this resolution: `4096x4096` has about twice as many pixels as `3840x2160`. Raise it only if your GPU has room. The **Performance** page shows what it costs.
- **Anti-Aliasing Method**: use `DLAA` on NVIDIA RTX GPUs and `FSR 4` on Radeon RX 6000 and newer. `FSR 3` works on a wide variety of GPUs. See [Anti-Aliasing Helper](#anti-aliasing-helper) for the files that each one needs.
- **DLAA Preset**: keep `K`, the best choice for most players. If your GPU struggles, try the lighter `E` or `F` (CNN). `L` and `M` are very heavy and are not recommended here: they are made for upscaling from low resolutions, which DLAA does not do.

### 4GB Patch

Without the patch, the game can use only 2 GB of memory. It can then crash when ReShade reloads its effects, for example after a change of **Output Mode**.

1. Close the game and PlayOnline.
2. If `pol.exe.Backup` already exists next to `pol.exe` and PlayOnline has updated `pol.exe` since it was made, delete or rename that backup. The tool keeps an existing backup, so undoing the patch would otherwise restore an outdated `pol.exe`.
3. Download the tool from the [official page](https://ntcore.com/software/4gb-patch/) and select `...\SquareEnix\PlayOnlineViewer\pol.exe`. Do not select Ashita's `bootloader\pol.exe`. The tool saves the original as `pol.exe.Backup`.
4. Start the game, open the RenoDX overlay and select **Info**. **4GB Patch** is `On` when the running game can use more than 2 GB of memory. If it is `Missing`, the patch is not active. The **HDR** page then also shows a notice, and `ReShade.log` has a line that starts with `The 4GB patch is missing`.

A PlayOnline update can replace `pol.exe` and remove the patch. If **4GB Patch** is `Missing` again, repeat these steps.

The patch changes `pol.exe`, so its Square Enix signature is no longer valid. To undo the patch, delete `pol.exe` and rename `pol.exe.Backup` to `pol.exe`. If the patched game does not start, NTCore's separate 4GB Loader may help because it does not change the file, but it has not been tested with Ashita.

## How It Works

1. `Default3DRenderFormat = argb16161616` allocates 64-bit `r16g16b16a16_typeless` render targets; `addon.cpp` upgrades full-size display and 3D scene targets (`min_dimensions = 1024×720`) from `r16g16b16a16_unorm` views to `r16g16b16a16_float`, leaving tiny dynamic textures untouched. The game's UI buffer may be upgraded too, so the interface is drawn into the addon's own `UNORM16` buffer instead.
2. Twenty dgVoodoo2-generated `ps_5_1` shaders are replaced, with shared code in `common.hlsli`. Eighteen unclamp RGB (`D3DTOP_MODULATE2X`, `MODULATE4X`, specular, bump lighting, cubemap reflections) while keeping alpha clamped to `[0, 1]`; `0x607B2AA1` and `0xBCE32EDA` keep their original clamps and scale RGB when the UI buffer has headroom. The Vanilla tone mapper keeps the original saturation points.
3. `0x8C5BA69F.ps_5_1.hlsl` serves several kinds of draw. `addon.cpp` classifies each one from the bound render target, the texture bound to `t0`, the vertex shader, and the resource last blitted to the display buffer (the Scene Buffer):
   - **Scene → Display blit** (window-sized target, `t0` is an upgraded render target, drawn with the screen-space vertex shader `0x150A0E4C`, and the target is not the Scene Buffer): decodes sRGB, applies the selected tone mapper, and encodes via `RenderIntermediatePass`. `Prism` (default in `HDR10`) calls `prism.hlsl` directly. `Vanilla` (default in `SDR`) and `RenoDRT` use RenoDX `ToneMapPass`, and `RenoDRT` always uses the `Neutwo` method.
   - **UI background** (after the display blit in the same frame, `t0` is the Scene Buffer, drawn with `0x150A0E4C` into any target other than the display buffer): takes the same path as the display blit into the addon's `UNORM16` UI buffer. When headroom is active (non-Vanilla HDR with **Peak Brightness** above **UI Brightness**), both the scene copy and `0x607B2AA1`/`0xBCE32EDA` interface layers divide RGB by `8` so highlights fit below `1.0`, and `0x41CE20BC` is replaced by a two-draw composite that limits each texel before filtering (`MIN` limited to `max(scene, 1)`, then `MAX` limited to `1`) so scene highlights stay behind transparent interface without letting additive layers exceed the display or brighten filtered glyph edges. Without headroom (Vanilla, SDR, Preset Off, or peak at or below UI white), RGB stays unscaled and clips at `[0, 1]`. When UI size equals the window size, the game draws `0x607B2AA1`/`0xBCE32EDA` layers straight onto the `float16` display buffer; on the first such draw the addon copies the display buffer into its own `UNORM16` buffer (divided by `8` whenever a preset is active, unscaled only with Preset Off), redirects the layers there, and composites back (`MIN` then `MAX`, preserving negative wide-gamut values) before any other shader, a barrier on the display buffer, or the end of the command list.
   - **SDR draws** (ordinary textures drawn to the display buffer, or any other draw to a non-square target narrower than the window that is not the Scene Buffer): clamps to SDR `[0, 1]` so UI panels do not blow out over HDR highlights.
   - **3D scene draws** (everything else, such as a `4096×4096` Scene Buffer): outputs unclamped RGB.
4. Battle damage numbers are drawn into the Scene Buffer before tone mapping, with `0xA468F74B` and vertex shader `0x150A0E4C`. World particles use the same pixel shader with a different vertex shader and stay unclamped. For the numbers, `addon.cpp` sets a per-draw flag, and the shader clamps them to SDR and rescales them so the display blit puts them at **UI Brightness**. `OnCreatePipeline` switches their `SRC_ALPHA + ONE` blend to `MAX`, so they cannot add up with the scene into an HDR highlight; the blend is fixed when the pipeline is created, so it stays on with Preset Off. With anti-aliasing on, they are drawn after it, so they stay sharp.
5. Character name plates are also drawn into the Scene Buffer, with `0x020AB888` and the same vertex shader. They get the same per-draw flag, clamp and rescale. Their normal alpha blend is unchanged. With anti-aliasing on, they are also drawn after it.
6. `OnCreateSampler` upgrades two groups of samplers to anisotropic filtering at the level set by **Anisotropic Filtering** (default 16×): every mipmapped sampler (`max_lod > 0`), and every bilinear sampler (`0x14`, including the `4096×4096 → 3840×2160` scene downsample blit). Mipmapped `MAG=POINT` samplers (`0x1`) are included, so those textures are also smoothed up close. Point samplers without mips (`0x0`, `0x10`: map, slider brackets, logo, text) are untouched.
7. `SwapChainPass` encodes the final display buffer to **HDR10 (PQ)** or **SDR** via the runtime **Output Mode** toggle. On swapchain initialization (falling back to the first present if display info is not yet available), `addon.cpp` queries the display via `GetDisplayInfo` and updates **Output Mode** when Windows display HDR state has changed since the last detection (`HDR10` when Windows HDR is active, `SDR` otherwise). **Gamma Correction** defaults to `2.2` in `HDR10`, and is disabled and forced off in `SDR`. Each preset keeps separate **Tone Mapping** and **Color Grading** values for `HDR10` and `SDR`. The SDR values use the same config keys with `SDR` at the end, for example `ToneMapTypeSDR`. `SyncOutputMode` switches the keys when the output mode changes. **Tone Mapper** defaults to `Prism` in `HDR10` and `Vanilla` in `SDR`. The brightness settings are shared, apply only in `HDR10`, and are not reset in `SDR`. Values saved by older versions are used for `HDR10`.
8. `settings_ui.hpp` draws the settings overlay in the Falcom Engine+ style. It replaces only the drawing code: settings, presets and saved values still come from `src/utils/settings.hpp`. **HDR** holds the Display Output, Tone Mapping and Color Grading sections, and **Graphics** holds the Anti-Aliasing and General sections, with the settings in items 9 and 10. **Info** shows status, and **Performance** shows what the addon's work costs. Debug builds also have a **Debug** page with test settings. A new section appears under **HDR** unless its name is added to `CATEGORIES` or to the Graphics sections in `is_active_row`.
9. **Anisotropic Filtering** changes state that is fixed when a sampler is created. `DllMain` reads it once at startup, so changes apply after a game restart, and the overlay shows a notice until then. It is global: presets, Preset Off and **Reset All** do not change it. **Off** leaves the game's own sampler state unmodified.
10. **Anti-Aliasing Method** (`Off` by default) sends the 3D scene through the 64-bit `renodx-ffxi-helper.exe`, which anti-aliases it at its own resolution with NVIDIA DLAA or AMD FSR. To do this, `scene_split.hpp` submits dgVoodoo2's D3D12 command list before the first name plate or damage number, or before the scene is drawn to the display buffer when there is none, and then reopens it with the same state. The state tracking this needs is added at startup only when anti-aliasing is on, so turning it on for the first time needs a game restart. After that it can be turned off and on while playing. The tracking stays until the next start. Switching to another method starts a new helper, so the original scene shows for a few seconds. The setting's config key is `DLAA` (`0` Off, `1` DLAA, `2` FSR 3, `3` FSR 4). For FSR, the helper loads AMD's two DLLs from its own folder and uses the newest version of the selected FSR that AMD offers for the GPU. FSR 4 is offered only on supported Radeon GPUs. There is no automatic change to the other one. `renodx-ffxi-helper.log` shows the version. FSR sharpening is off. Presets, Preset Off and **Reset All** do not change **Anti-Aliasing Method**. **DLAA Preset** (default `K`) selects the DLSS model and applies without a restart: the helper replaces only the DLSS feature and starts a new history. The list holds the presets that give different images in `nvngx_dlss.dll` 310.9.16. All other presets are the same as `K`. With DLL 310.3.0, `L` and `M` are also the same as `K`. Check this again when the DLL version changes.
11. **Performance** measures only while the page is open and refreshes twice a second. **Frame** is the time between presents, and **Frame Share** is each row's average divided by the average frame time, not the FPS that turning a feature off would gain. **Anti-Aliasing** (GPU) is the time between two timestamps in the game's queue; it includes the scene, depth and vertex copies, waiting for the helper, and any other GPU work in between, and GPU times rise when the GPU lowers its clock at low load. Under it, the helper reports **DLAA or FSR** (the selected method itself), **Motion Vectors**, and **Color Conversion** (sRGB decode and encode), and **Copies and Waiting** is the rest of **Anti-Aliasing** (not below 0, with no maximum because the parts come from slightly different frames); replace the addon and `renodx-ffxi-helper.exe` together. **Object Motion** (CPU) covers `UpdateObjectMotion` and the scenery comparison, not pipeline lookup, bind callbacks or extra driver work; its GPU cost runs inside the game's own draws and cannot be isolated. **Anti-Aliasing Frame** (CPU) starts after the checks, the state snapshot and `PrepareFrame`. **Scene Draws**, **Scene Text** and **Interface Draws** (CPU) time only this addon's own shader callbacks, not the shared RenoDX code that calls them. GPU frame time, the GPU cost of tone mapping and interface draws, the swap chain proxy and shared RenoDX code (`src/mods`, `src/utils`) are not measured.

## Known Limitations

- **Window-sized display buffer**: The final blit is recognized only when the game's display buffer has the same size as the swapchain.
- **Background resolution equal to the window size**: Depth of field and cross-fades draw a copy of the scene back into the Scene Buffer. They are recognized by that target, so an effect in the first frame after the Scene Buffer is created can be tone mapped twice.
- **Highlights behind transparent UI**: When headroom is off (Vanilla, SDR, Preset Off, peak at or below UI white, temporarily while an unsupported draw logs `Unsupported interface draw: pixel shader 0x... Highlights behind the interface are off while it is used.`, or until restart after an unsupported blend, which logs `Highlights behind the interface are off until restart`, or an unsupported composite pipeline), scene parts brighter than UI Brightness are clipped in each channel behind transparent UI. With headroom on, subtractive shadows over highlights are weaker than in the original (a `0.5` shadow over `2.0` leaves `1.5`, where a clipped copy left `0.5`), and a layer blended over text that already passed UI white can look slightly brighter than the original.
- **UI background order**: Before the first switch to the addon's UI buffer, a scene copy without a display blit before it in the same frame is not recognized and is treated by its size. None was seen in 280 recorded frames.
- **Extra scene targets**: Non-square effect targets that are narrower than the window and are not the Scene Buffer are clamped to SDR.
- **First frame**: When the Scene Buffer is window-sized, or non-square and narrower than the window, `0x8C5BA69F` scene draws are clamped until the first final blit after that buffer is created. The interface also uses the game's UI buffer for its first frame until the first scene copy after the composite registers it.
- **Unreadable `t0` descriptor**: Classification falls back to target size only.
- **Still clamped at 1.0**: `0xC20F73D9`, `0x5AA5078C`, `0x8E52541A`, `0x222C20ED`, `0x53DC6BA5` and `0xB765752A` are non-fogged `MODULATE2X` shaders that may draw UI. Each needs DevKit identification before it is replaced.
- **Damage number and name plate brightness**: Both are still tone mapped and graded with the scene. They can end up slightly below UI Brightness. With `RenoDRT`, a 1000-nit peak and default brightness, white is about 2% lower. Lower peaks and higher UI Brightness increase the difference.
- **Damage numbers and name plates in Vanilla**: The Vanilla tone mapper keeps both at Game Brightness. The `MAX` blend for damage numbers is fixed when the pipeline is created, so it also applies in Vanilla and with Preset Off, where the additive layer can look slightly dimmer than the original.
- **Other scene text**: Melee and offensive spell damage numbers were confirmed in game to follow UI Brightness. Healing numbers were not tested. Other pop-up text may use other shaders and stay HDR. Any other draw that uses one of the two shader pairs is also limited to UI Brightness.
- **Anisotropic Filtering reach**: UI draws that use a bilinear sampler are upgraded too. For the `4096×4096 → 3840×2160` scene blit, 2×, 4×, 8× and 16× should look the same, and only **Off** should differ.
- **Prism and in-world text**: Prism compresses highlights earlier than `RenoDRT`, so damage numbers and name plates end up further below UI Brightness.
- **Names behind scenery in Anti-Aliasing**: Names are drawn without jitter but are tested against the jittered scene depth. Names partly behind scenery can shimmer slightly at the edge that hides them.
- **Object motion for one frame**: A character has only camera motion in its first frame, and sometimes for one more frame when the game changes its index buffer. When the number of identical models changes, some of them can have wrong motion for one frame. Scenery that starts to move, such as a door or a windmill that appears, also has only camera motion for one frame.
- **Identical moving objects close together**: When it is not certain which one was which in the last frame, they have only camera motion.
- **Objects with many copies**: Scenery such as plants that is drawn more than 16 times in one frame can have only camera motion.
- **Ships**: Their own motion has not been checked in game.
- **Draws after scene text in Anti-Aliasing**: Anything drawn into the Scene Buffer after the first name plate or damage number is not anti-aliased. `ReShade.log` has one `misses anti-aliasing` line for each different shader pair if this happens. Effect particles (`0x0705E76E` with `0xA468F74B`) are known to do this in combat.
- **FSR**: Only `FSR 3` on an NVIDIA GPU has been tested in game. `FSR 4`, and AMD and Intel GPUs, are untested. Particles, spells and other transparent effects can leave trails, because FSR gets no mask for them.

## Prism

`prism.hlsl` is an unmodified copy of [Prism](https://oopydoopy.github.io/Prism-Primary-Tool/) v1.1.1 by OopyDoopy (MIT). Do not edit it. The FFXI wiring is in `0x8C5BA69F.ps_5_1.hlsl`, `shared.h` and `addon.cpp`. **Primaries** (`Intermediate` and `Advanced`, when `Prism` is selected) switches between `Prism Default` and tool-generated `Neutral` (`0°` Oklab hue drift) primaries, and **Shoulder** (`Advanced`) switches between `Reinhard` and `C-Infinity Rolloff`. The defaults are `Neutral` and `C-Infinity Rolloff` in both output modes. As in the Prism tool, **White Clip** (`Advanced`, 1 to 100, default 100) applies to both shoulders, and **Compression Strength** (`Advanced`, 1 to 5, default 1.5) appears only with `C-Infinity Rolloff`. Input and output gamut are fixed to BT709. The tool's Prism Default preset sets the strength to 5, but its Reinhard shoulder ignores that value, so **Primaries** does not change it here.

### Tuning Prism primaries

1. Install `EXRCapture.addon32` next to the game.
2. In `0x8C5BA69F.ps_5_1.hlsl`, temporarily replace `tonemapped = renodx::draw::ToneMapPass(linear_color);` with `tonemapped = linear_color;` and rebuild, so that `RenoDRT` shows the scene without tone mapping. Note your current settings, then set **Output Mode** to `HDR10`, **Tone Mapper** to `RenoDRT`, **Gamma Correction** to `Off`, **Peak Brightness** to `4000` and **Game Brightness** to `80`.
3. In the capture addon, select HDR10 PQ/BT.2020 as the source and set SDR reference white to `80`. A value of `1.0` in the EXR is then game white. Highlights are clipped at 50 times game white.
4. Capture several scenes with bright and saturated colors. The capture includes the UI, so hide it if possible.
5. Load the EXR files in the [web tool](https://oopydoopy.github.io/Prism-Primary-Tool/), tune the primaries, and select **Download RenoDX HLSL**.
6. Undo the change from step 2. Then replace `prism.hlsl` with the download and rebuild. If the new version changes `CreateResolved`, update its call in `0x8C5BA69F.ps_5_1.hlsl`. Update the version above.
7. Restore your settings.

## Build

Configure and build the 32-bit (`x86`) target from a VS 2022 Developer Prompt with LLVM (`clang-cl.exe`) on `PATH`:

```powershell
cmake --preset clang-x86
cmake --build --preset clang-x86-release --target ffxi
```

Output artifact: `build32/Release/renodx-ffxi.addon32` (use `clang-x86-debug` when running alongside `renodx-devkit.addon32` so both addons share the same Debug CRT/ABI).

### Anti-Aliasing Helper

`renodx-ffxi-helper.exe` is a separate 64-bit program, needed only for anti-aliasing. Build it from an **x64** VS 2022 Developer Prompt with LLVM on `PATH`:

```powershell
cmake -S src/games/ffxi/helper -B build/ffxi-helper -G "Ninja" -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_COMPILER=clang-cl.exe
cmake --build build/ffxi-helper
```

Output artifact: `build/ffxi-helper/renodx-ffxi-helper.exe`. Copy it next to `renodx-ffxi.addon32`, and always use an addon and helper from the same build.

**DLAA** also needs an NVIDIA RTX GPU and `nvngx_dlss.dll` next to the helper. Use version 310.9.16 from NVIDIA's official repository: download `lib/Windows_x86_64/rel/nvngx_dlss.dll` at the tag [v310.9.16](https://github.com/NVIDIA/DLSS/tree/v310.9.16/lib/Windows_x86_64/rel). The `external/DLSS` submodule has an older version, in which presets `L` and `M` are the same as `K`. Never commit it or add it to a release. NGX writes its logs to `%LOCALAPPDATA%\renodx-ffxi-helper`.

**FSR 3** and **FSR 4** need two files from [AMD's FSR SDK 2.4.0](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/tree/v2.4.0/Kits/FidelityFX/signedbin) next to the helper: `amd_fidelityfx_loader_dx12.dll` and `amd_fidelityfx_upscaler_dx12.dll`. They also need the [Microsoft Visual C++ Redistributable](https://aka.ms/vs/17/release/vc_redist.x64.exe) (x64). Never commit the DLLs. The AMD headers in `helper/ffx` are unmodified copies from the same SDK. When the SDK version changes, update the headers and both DLLs together.

## Manual Verification

1. Copy `renodx-ffxi.addon32` into `...\SquareEnix\PlayOnlineViewer\` (with FFXI closed).
2. Launch FFXI via Ashita 4 and confirm **RenoDX for Final Fantasy XI** loads in ReShade (`Home` → Add-ons) with `D3D12CreateDevice` and `r10g10b10a2_unorm` swapchain upgrade in `ReShade.log`.
3. Verify HDR headroom (> `203` nits) on bright lanterns, sunlit terrain, and magic spells using Lilium's HDR Analysis while midtones remain neutral.
4. Verify **Game Brightness** and **UI Brightness** scale the 3D scene and 2D HUD / Ashita overlays independently, and confirm transparent UI (compass, chat fade, party window) stays legible over bright highlights.
5. Verify **Tone Mapper** (`Vanilla` / `RenoDRT` / `Prism`) and **Output Mode** (`HDR10` / `SDR`) switch cleanly at runtime.
6. In `SDR` output mode, resize or recreate the window and confirm the image stays SDR instead of switching to HDR10.
7. Repeat steps 3 and 4 with the background resolution equal to the window size, with a non-square background narrower than the window, and with the UI resolution equal to the window size.
8. Hit an enemy with **UI Brightness** at `100` and then `300`, and confirm the damage numbers follow the slider while hit sparks stay HDR. Repeat over a bright sky and over a dark background, and confirm the numbers have no dark or solid boxes around the glyphs.
9. Repeat step 8 with offensive spell damage, healing numbers and other pop-up text, and with spell effects on screen. Note anything that stays too bright or is newly dimmed.
10. Repeat step 8 without `renodx-devkit.addon32` loaded, then with the `Vanilla` tone mapper and in `SDR` output mode.
11. Stand near several characters with **UI Brightness** at `100` and then `300`, and confirm their names follow the slider. Repeat over a bright sky and over a dark background, with names partly hidden behind scenery, and confirm the glyph edges and occlusion look the same as before.
12. With names on screen, confirm that nearby world geometry and effects do not change with **UI Brightness**. Note any other in-world text or marker that does.
13. Repeat step 11 with the `Vanilla` tone mapper, where names stay at Game Brightness, and in `SDR` output mode.
14. Open the RenoDX overlay. Confirm the header has the preset, **Settings Mode** and **Reset All** controls, and the sidebar has **HDR**, **Graphics**, **Info**, **Performance** and **Discord**. A Debug build also has **Debug**, and a Release build does not. Confirm **HDR** shows the Display Output, Tone Mapping and Color Grading cards, and **Graphics** shows the Anti-Aliasing and General sections. Switch between `Simple`, `Intermediate` and `Advanced` and confirm **HDR** rows appear and disappear at once.
15. Change a value in `Preset #1`, switch to `Preset #2`, set a different value, and switch back. Confirm each preset keeps its own value. Restart the game and confirm `Preset #1` and **Settings Mode** are restored.
16. Select the `Off` preset. Confirm tone mapping and grading go to the vanilla look, and that every row, reset button and **Settings Mode** is locked while the preset control still works. Return to `Preset #1` and confirm its values are unchanged.
17. Confirm a row reset, **Reset Category** and **Reset All** restore defaults, that **Reset Category** leaves hidden rows alone, that **Output Mode** and **Peak Brightness** are never reset, and that **Reset All** keeps the **Graphics** settings. Confirm that in `SDR`, **Game Brightness** and **UI Brightness** are not reset.
18. Make the overlay narrow, then wide. Confirm the header controls move below the title instead of covering it, and that every row stays usable.
19. With no saved **Graphics** values, confirm **Anisotropic Filtering** is `16x`, **Anti-Aliasing Method** is `Off`, no restart notice is shown, and the image matches the previous version.
20. Change **Anisotropic Filtering**. Confirm the image does not change, the restart notice appears, and it disappears when the original value is selected again. Switch presets and confirm the value stays the same.
21. Restart with **Anisotropic Filtering** at `Off`, `2x`, `4x`, `8x` and `16x`. Compare ground textures at a shallow angle, and confirm the value is kept and no notice is shown.
22. After damage numbers have been shown, confirm `ReShade.log` has the `Overrode 0xA468F74B` line and no other `Overrode` line, and confirm damage numbers do not glow over bright areas and have no solid or dark boxes.
23. With no saved values, confirm **Tone Mapper** is `Prism` in `HDR10` and `Vanilla` in `SDR`. Select `Prism` in `SDR` and confirm both modes have **Primaries** `Neutral` and **Shoulder** `C-Infinity Rolloff`. Confirm **Gamma Correction** is `2.2` in `HDR10` and disabled in `SDR`. Confirm **Reset All** returns each mode to these defaults. Switch between `Prism` and every other tone mapper and confirm the image changes at once, with no black, flashing or wrongly colored pixels.
24. Check which rows appear:
    - `Simple`: **Contrast** and **Saturation** are the only Color Grading rows with every tone mapper, and **Tone Mapper** is hidden.
    - `Intermediate` with `Vanilla`: only **Exposure**, **Highlights** and **Shadows** are added to Color Grading.
    - `Intermediate` with `RenoDRT`: **Hue Shift**, **Highlight Saturation**, **Blowout** and **Flare** also appear, and each changes the image.
    - `Intermediate` with `Prism`: **Primaries**, **Highlight Definition**, **Shadow Softness**, **Deep Shadow**, **Highlight Saturation** and **Attenuation** appear. **Hue Shift**, **Blowout** and **Flare** are hidden.
    - `Advanced` with `RenoDRT`: **Hue Correction** also appears. Set it to `0` and confirm **Hue Shift** no longer changes the image. Set it back to `100` and confirm **Hue Shift** works again. Confirm **Hue Correction** is hidden with `Vanilla` and `Prism`.
    - `Advanced` with `Prism`: **Shoulder**, **Compression Strength** and **White Clip** also appear. Set **Shoulder** to `Reinhard` and confirm **Compression Strength** disappears.
25. With `Prism`, move each visible Color Grading slider, including **Attenuation**, and confirm each affects the scene. Use Lilium's HDR Analysis to confirm the scene does not exceed **Peak Brightness** with each **Gamma Correction** option.
26. Switch **Output Mode** to `SDR` and select `Prism`. Confirm **Gamma Correction** is disabled and the image looks correct without double-darkened shadows. Confirm launching in Windows SDR mode starts directly in `SDR`, and launching in Windows HDR mode starts in `HDR10`.
27. In `HDR10` and `Advanced`, select `RenoDRT` and change **Blowout**. Select `Prism`, change **Attenuation**, and use **Reset Category**. Confirm **Tone Mapper** stays on `Prism` and **Attenuation** is `50`. Select `RenoDRT` and confirm **Blowout** kept its changed value. Use **Reset Category** again and confirm **Tone Mapper** returns to `Prism`.
28. With `Prism`, repeat step 8, then select the `Off` preset and confirm the vanilla look returns.
29. Across UI sizes (`960×540`, `1024×720`, `1920×1080`, `3840×2160`, `5120×2880` with a 4K window and background, and with UI size equal to the window size using both the same and another background size): on character select at **Game Brightness** `203` with **UI Brightness** `120`, `203` and `300`, confirm hair and collar highlights match the scene; confirm the compass has no edges; confirm shadows, bars, chat and cursor glow look the same at every size and match Preset Off at Game = UI = `203`; confirm white text over bright sky and snow at UI `120` stays readable; confirm Preset Off at `1920×1080` and above no longer darkens text over shadows compared to `960×540`; open and close the map: no flash; switch presets and tone mappers with a menu open, zone, alt-tab and resize with no flash, missing or frozen interface; confirm `ReShade.log` has no `Highlights behind the interface are off` line (temporary fallback `while it is used` or `until restart`) and no UI buffer or composite pipeline creation error; confirm anti-aliasing on shows no regression.
30. With the background resolution equal to the window size, watch a cross-fade and a depth of field scene. Confirm brightness and color do not jump when the effect starts or ends.
31. With an unpatched `pol.exe`, confirm the **HDR** page shows **4GB Patch Missing** above **Output Mode**, **Info** shows **4GB Patch** as `Missing` in amber with what to do, and `ReShade.log` has one `The 4GB patch is missing` line. Apply the patch and restart. Confirm the notice and the log line are gone, and **Info** shows `On` in green. Confirm **Info** has no **Reset Category** button, is not dimmed with the `Off` preset, and its text wraps when the overlay is narrow.
32. With the patch applied, a 4K window and Lilium's HDR Analysis enabled, play for a while and change zones. Then switch **Output Mode** 10 times, waiting for the effects to load each time. Confirm the game does not crash and the image is correct in both modes.
33. In `Preset #1`, set **Contrast** to `60` in `HDR10` and `40` in `SDR`, and pick a different **Tone Mapper** in each. Switch **Output Mode** several times and confirm each mode keeps its own values. Repeat in `Preset #2` and `Preset #3`, and confirm all six sets of values stay separate.
34. Restart the game with Windows HDR on, then with it off. Confirm the values from step 33 are restored in each mode.
35. While the game runs, turn Windows HDR off and on. If **Output Mode** changes, confirm the values change with it. Confirm nothing from one mode appears in the other.
36. Use **Reset All** in `SDR`. Confirm only the SDR values return to their defaults, and that the `HDR10` values, including **Game Brightness**, **UI Brightness** and **Gamma Correction**, are unchanged. Then use **Reset All** in `HDR10` and confirm the SDR values are unchanged.
37. In each output mode, select the `Off` preset and confirm the vanilla look. Then, with `Off` selected, turn Windows HDR off or on so that **Output Mode** changes, select `Preset #1`, and confirm the values are the ones saved for the new mode.

### DLAA

Steps marked **Debug build** need the Debug addon. Do not load a Debug `renodx-devkit.addon32` with the Release addon.

In these steps and on the Debug page, turning **DLAA** on or off means setting **Anti-Aliasing Method** to `DLAA` or `Off`.

1. Start the game with **DLAA** off. Confirm the image, HDR, Prism and the UI are unchanged, and `ReShade.log` has no `ffxi_split` or `ffxi_helper` line.
2. Turn **DLAA** on. Confirm the image does not change, the restart notice appears in **Graphics**, **Info** shows `Restart Needed`, and no helper runs. Turn it off and confirm the notice disappears.
3. Turn it on and restart the game. Confirm `ReShade.log` has one `ffxi_helper: Ready` line, **Info** shows `Active` in a 3D scene, and there is no restart notice.
4. Turn **DLAA** off and on several times while playing. Confirm the scene switches cleanly, the helper leaves Task Manager after each off, and a new `ffxi_helper: Ready` line appears after each on. No restart notice may appear.
5. End `renodx-ffxi-helper.exe` in Task Manager while playing. Confirm the game continues with the original scene and no shaking, `ReShade.log` has one line about it, and **Info** shows `Helper Stopped`. Up to a few frames that were in flight can show an older scene. Turn **DLAA** off and on and confirm `Active` returns.
6. Exit the game and confirm the helper is gone from Task Manager.
7. Move `renodx-ffxi-helper.exe` away and start the game with **DLAA** on. Confirm the original scene, `Helper Stopped` and one error line.
8. Select the `Off` preset, then use **Reset All** in `Preset #1`. Confirm **DLAA** stays on both times. Use **Reset Category** in **Graphics** and confirm it turns off.
9. Confirm `ReShade.log` has `ffxi_split` timing lines with `skips=0` and no errors, and that frame pacing with `relimiter.addon32` is unchanged. A `Skipped` line gives the reason a frame was not split. `gpu_gap` covers the whole added GPU time: the copies, the helper's work and both waits.
10. **Debug build**: set **Helper Mode** to `Copy`. Confirm the image is identical to **DLAA** off and panning the camera has no added lag in town, outdoors, in combat, while zoning, in menus and after a window resize or alt-tab.
11. With `DevHelperMode=1` saved in `ReShade.ini`, start a Release build with **DLAA** on. Confirm the normal scene with DLAA, not the depth view.
12. With **DLAA** off, confirm **DLAA Preset** is greyed out. Turn **DLAA** on and confirm the list has E, F, J, K, L and M, with K selected.
13. With `nvngx_dlss.dll` 310.9.16, stand still and select each preset. Confirm at most a short pause, no black or old picture, and no lasting shaking. Confirm **Info** stays `Active`, and `renodx-ffxi-helper.log` has one `DLSS preset ... is ready` line with the right letter for each change. Every time must be well below 2000 ms, also with a `4096×4096` background.
14. Change the preset several times in quick succession, also while the camera moves and while zoning. Confirm the helper keeps running.
15. Select `F`, restart the game, and confirm `F` is still selected and the helper log starts with preset F only. Turn **DLAA** off and on and confirm the same.
16. Use the new addon with a helper from before `FSR 3` was added. Confirm the original scene, `Helper Stopped`, and a protocol version line in the helper log. Repeat with the old addon and the new helper.
17. Open **Performance** with **DLAA** on in a 3D scene. Confirm `Measuring...` for a moment, then values that change about twice a second. Compare **Anti-Aliasing**, **Object Motion** and **Anti-Aliasing Frame** with `gpu_gap_avg`, `cpu_avg` of `ffxi_motion` and `cpu_avg` of `ffxi_split` in `ReShade.log`. They should be close.
18. Confirm the log lines still appear at the same rate, with the page open and closed.
19. Turn **DLAA** off. Confirm its rows and **Object Motion** show `Off` within a second. Turn it on and confirm `N/A` until the scene is processed, then values.
20. Switch to another page or close the overlay for a while, and return. Confirm `Measuring...` first, with no old numbers.
21. Select the `Off` preset and make the overlay narrow. Confirm the page is not dimmed, has no **Reset Category**, and all numbers stay readable.
22. Confirm **DLAA or FSR** is the largest part, and that the four parts together equal **Anti-Aliasing**.
23. Change **DLAA Preset** with the page open. Confirm the **DLAA or FSR** time changes, the helper keeps running, and the page recovers.
24. End `renodx-ffxi-helper.exe` in Task Manager with the page open. Confirm the game continues and all anti-aliasing rows show `N/A` within a second, not 0 and not frozen values. Turn **DLAA** off and on and confirm the values return.
25. Use the new addon with the old helper. Confirm `Helper Stopped` on **Info** and `N/A` here.
26. In a still scene, compare `gpu_gap_avg` in `ReShade.log` with the page open and closed. A small difference is expected.
27. With names, damage numbers and a full chat log, confirm **Scene Draws**, **Scene Text** and **Interface Draws** show values. Hide the interface and confirm **Interface Draws** falls.
28. In a crowded place without moving, compare `cpu_avg` in the log and the frame rate with the page open and closed. Alternate several times, because players walking by change both.

### FSR

These checks are for an NVIDIA RTX GPU.

1. Start with a saved **DLAA** on. Confirm **Anti-Aliasing Method** shows `DLAA` and works as before.
2. While playing, select `FSR 3`. Confirm the original scene for a few seconds, then `Active` on **Info** and smooth scenery edges. **DLAA Preset** is greyed out. `renodx-ffxi-helper.log` has `FSR 3.1.6 is available` and no DLSS line.
3. Stand still and compare `Off` and `FSR 3`. Confirm the picture does not shake, shift or change in brightness, and that thin edges are sharp, not doubled.
4. Pan the camera, run, fight, cast spells, and watch windmills and walking characters. Compare with `DLAA`. Note trails behind particles and spells.
5. Zone, teleport, open menus, resize the window and alt-tab. Confirm no old picture stays.
6. Select `FSR 4`. Confirm `Unavailable` on **Info**, the original scene and no shaking. The helper log lists the offered versions. Select `FSR 3` and confirm it becomes `Active`. Then switch between all four options several times, also quickly. Confirm no shaking, and that only one helper runs afterward.
7. Open **Performance** with `FSR 3`. Confirm all rows have values and the parts add up to **Anti-Aliasing**. Compare **DLAA or FSR** with DLAA `K`.
8. Close the game, move `nvngx_dlss.dll` away and start with `FSR 3`. Confirm `Active`. Select `DLAA` and confirm `Unavailable`. Put the file back.
9. Close the game, move one AMD DLL away and start with `FSR 3`. Confirm `Unavailable`, the original scene and no shaking. Select `DLAA` and confirm it works. Repeat with the other DLL, then put both back.
10. With `FSR 3`, end `renodx-ffxi-helper.exe` in Task Manager. Confirm the original scene and `Helper Stopped`. Select `DLAA` and confirm it starts.
11. Restart with `FSR 3` saved. Confirm it is still selected and becomes `Active`.
12. With a `4096x4096` background, play for about 15 minutes with `FSR 3`. Confirm no crash and no new error in `ReShade.log`.

### Debug Page (Debug builds)

**Helper Mode** (**Debug** page, `Anti-Aliasing` by default) needs **Anti-Aliasing**. It selects what `renodx-ffxi-helper.exe` returns:

- **Copy**: the scene, unchanged.
- **Depth Debug**: the scene depth. The far plane is magenta. Other surfaces go from black at 1 world unit from the camera to white at 1000.
- **Motion Debug**: motion since the last frame. Dark gray is no motion. The color is the direction, and it is brighter and more saturated at higher speeds, up to 64 pixels per frame. White marks an invalid value. Scenery shows camera motion. With **Object Motion Vectors** on, characters and moving scenery, such as doors, ships and windmills, show their own motion.
- **Anti-Aliasing**: the scene, anti-aliased with the selected method. While it runs, the addon moves the viewport of Scene Buffer draws by less than half a pixel, differently in each frame. When the method is unavailable, the scene is unchanged and there is no movement. Name plates and damage numbers are drawn on top of the result, without the movement. Turn off **Nameplates After Anti-Aliasing** (on by default) to send them through anti-aliasing with the scene.

**Object Motion Vectors** (**Debug** page, on by default) works in `Motion Debug` and `Anti-Aliasing`. Characters and other models that the game animates on the CPU then also write motion vectors to a texture, and so does scenery that moves, such as doors, ships, lifts and windmills. The helper uses them instead of camera motion where the model is visible. They include walking and animation. `ReShade.log` has these `ffxi_motion` lines:

- `Motion vectors for vertex shader ... with pixel shader ...`: a shader pair that writes motion vectors, once per pipeline.
- `No motion vectors for vertex shader ... with pixel shader ...`: a pair that keeps the game's own shaders, with the reason.
- `draws=... matched=... patched=... cpu_avg=... cpu_max=... clipped=... copied_avg=... uncounted=... counted=... dropped=... scenery_draws=... scenery_moving=... scenery_unsure=... scenery_patched=...`: totals since the last such line, after every 120 splits. `draws` can have their own motion, `matched` were also found in the frame before, and `patched` wrote motion vectors, including scenery. `clipped` have only camera motion in the next frame, because their vertices did not fit in the copy. `uncounted` have no known vertex count, so 4096 vertices are copied for each of them. They still have their own motion, but it would be wrong for a model that uses more vertices. `counted` are the index ranges that were read, which takes a few frames after a model first appears, and `dropped` are the counts discarded because the game changed or destroyed the index buffer. `scenery_draws` are scenery draws that were checked for movement, which are not part of `draws`. `scenery_moving` moved within the last 30 frames, `scenery_unsure` are those without a certain match in the frame before, and `scenery_patched` wrote motion vectors. The CPU times and the copied vertices are per frame.

The addon reads the view and projection matrices from the first scene draw that has a complete camera, and copies the scene depth buffer to a texture shared with the helper. A frame without a camera or without depth is shown unchanged. This is expected on the first frames. `no_camera` in the `ffxi_split` timing lines counts the frames without a camera.

1. Start the game with **DLAA** on and **Helper Mode** at `Copy`. Confirm the image is unchanged and `ReShade.log` has no `Scene depth skipped` or `The scene depth buffer is` line.
2. Select `Depth Debug`. Confirm distant scenery has clean shading that is not blank, flickering or overwritten by shadows. Note whether the sky is magenta.
3. Select `Motion Debug`. Stand still and confirm the screen is an even dark gray. Pan the camera in each direction and confirm the scenery and sky light up smoothly, with the opposite color for the opposite direction and no white pixels.
4. Zone or teleport in `Motion Debug`. Confirm at most a brief return to dark gray, with no motion colors that stay.
5. End `renodx-ffxi-helper.exe` in Task Manager in `Motion Debug`. Confirm the original scene returns, then turn **DLAA** `Off` and `On` and confirm the debug view returns.
6. Compare `gpu_gap_avg` in the `ffxi_split` timing lines between the modes at `3840×2160`.
7. Copy `nvngx_dlss.dll` next to the helper, restart the game and select `Anti-Aliasing`. Confirm `renodx-ffxi-helper.log` has `DLAA is available` and `ReShade.log` has `anti-aliasing available`.
8. Stand still and switch between `Copy` and `Anti-Aliasing`. Confirm jagged scenery edges become smooth without shaking, blur or a shifted border, and that lanterns, spells and the sky keep their brightness. Confirm the interface does not move.
9. Pan the camera in `Anti-Aliasing`. Confirm scenery stays sharp and stable.
10. In `Anti-Aliasing`, zone or teleport, fight, open menus, select the `Off` preset, resize the window and alt-tab. Confirm no old picture stays on screen.
11. End `renodx-ffxi-helper.exe` in Task Manager in `Anti-Aliasing`. Confirm the original scene returns without shaking.
12. Move `nvngx_dlss.dll` away, restart the game and select `Anti-Aliasing`. Confirm the original scene, one `The selected anti-aliasing is unavailable` line in `ReShade.log`, and that the other modes still work.
13. Stand near several characters and switch between `Copy` and `Anti-Aliasing`. Confirm names are equally sharp and bright, do not shake, and scenery is still anti-aliased. Repeat with names partly behind scenery. Slight shimmer at the hiding edge is expected.
14. In `Anti-Aliasing`, fight and confirm damage numbers are sharp and scenery stays anti-aliased while they show. Check the `misses anti-aliasing` lines in `ReShade.log`, and note any shader pair other than the effect particles in **Known Limitations**.
15. In `Anti-Aliasing`, turn the camera so that names appear and disappear, and confirm no flash, shake or old picture. Confirm the `ffxi_split` timing lines still have `skips=0` and there is no `Scene text goes through anti-aliasing` line.
16. With names on screen in `Anti-Aliasing`, repeat steps 10 to 12.
17. In `Anti-Aliasing`, turn **Nameplates After Anti-Aliasing** off and on. Confirm names get softer and then sharp again, with no flash or shake. Confirm the setting is locked in the other modes.
18. In `Motion Debug`, stand still and watch characters walk by. With **Object Motion Vectors** on, confirm they have color and their surroundings are dark gray. Turn it off and confirm they are dark gray too.
19. In `Motion Debug` with the setting on, run with your own character and follow it with the camera. Confirm it is close to dark gray and the ground has color.
20. In `Anti-Aliasing`, watch walking and fighting characters with the setting off and on. Confirm they smear less with it on, do not flicker, and that scenery looks the same.
21. With the setting on, repeat step 10 and end the helper as in step 11. Confirm no wrong motion or old picture stays.
22. Confirm the `ffxi_motion` lines have `patched` above 0, `matched` close to `draws` while standing in town, and `clipped=0`, also while `uncounted` is above 0. After a few seconds of standing still, `uncounted` is close to 0. Note `cpu_avg`, `copied_avg`, and `gpu_gap_avg` with the setting off and on.
23. In Ceizak Battlegrounds at K-7, face the city in `Motion Debug` and look around. Confirm the screen is gray or has motion colors, not the normal picture, and that the `ffxi_split` timing lines have `no_camera=0`.
24. Stand still at the windmills in Jeuno in `Motion Debug` with the setting on. Confirm sails and wheels have color that is brighter toward the tips, while their towers and surroundings stay dark gray, and that a wheel that stops turns dark gray. Confirm `scenery_patched` is above 0 and close to `scenery_moving`, and `scenery_unsure` is near 0. Select `Anti-Aliasing` and confirm the sails smear less than with the setting off.
25. In `Motion Debug`, stand still and watch a door, a lift and a ship move. Confirm they have color while their surroundings stay dark gray, and that `scenery_moving` is 0 when nothing moves.
26. Open the **Info** page and check the **Anti-Aliasing** row:
    - With **Helper Mode** at `Copy`, or **DLAA** off, confirm `Off`.
    - Start the game with **DLAA** off and turn it on. Confirm `Restart Needed`.
    - Restart with **DLAA** on and **Helper Mode** at `Anti-Aliasing`. Confirm `Waiting for 3D Scene` until a 3D scene is shown, perhaps `Starting` for a moment, and then a steady `Active` in town, in combat and while the camera moves.
    - End `renodx-ffxi-helper.exe` in Task Manager while a 3D scene is shown. Confirm `Helper Stopped`. Turn **DLAA** `Off` and `On` and confirm `Active` returns.
    - Close the game, move `nvngx_dlss.dll` away and start the game. Confirm `Unavailable` once a 3D scene is shown. Put the file back afterward.
