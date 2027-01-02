# RenoDX for Final Fantasy XI: Technical Notes

See the [README](../README.md) for requirements and installation, [testing.md](./testing.md) for in-game checks, and the [glossary](../GLOSSARY.md) for terms. File names without a folder are in `src/games/ffxi`.

dgVoodoo2 makes the D3D12 shaders from Direct3D 8 fixed-function state, so shader hashes depend on the dgVoodoo2 version and backend.

## How It Works

1. `Default3DRenderFormat = argb16161616` allocates 64-bit `r16g16b16a16_typeless` render targets; `addon.cpp` upgrades full-size display and 3D scene targets (`min_dimensions = 1024×720`) from `r16g16b16a16_unorm` views to `r16g16b16a16_float`, leaving tiny dynamic textures untouched. The game's UI buffer may be upgraded too, so the interface is drawn into the addon's own `UNORM16` buffer instead.
2. Twenty-one dgVoodoo2-generated `ps_5_1` shaders are replaced. See [Shader Files](#shader-files). Nineteen unclamp RGB (`D3DTOP_MODULATE2X`, `MODULATE4X`, specular, bump lighting, cubemap reflections) while keeping alpha clamped to `[0, 1]`; `0x607B2AA1` and `0xBCE32EDA` keep their original clamps and scale RGB when the UI buffer has headroom. `0xC20F73D9` limits RGB to the texel value or 1.0, whichever is higher, so that any interface draw with an ordinary texture would stay unchanged. The Vanilla tone mapper keeps the original saturation points.
3. `SceneBlitModulate2x_0x8C5BA69F.ps_5_1.hlsl` serves several kinds of draw. `addon.cpp` classifies each one from the bound render target, the texture bound to `t0`, the vertex shader, and the resource last blitted to the display buffer (the Scene Buffer):
   - **Scene → Display blit** (window-sized target, `t0` is an upgraded render target, drawn with the screen-space vertex shader `0x150A0E4C`, and the target is not the Scene Buffer): decodes sRGB, applies the selected tone mapper, and encodes via `RenderIntermediatePass`. `Prism` (default in `HDR10`) calls `prism.hlsl` directly. `Vanilla` (default in `SDR`) and `RenoDRT` use RenoDX `ToneMapPass`, and `RenoDRT` always uses the `Neutwo` method.
   - **UI background** (after the display blit in the same frame, `t0` is the Scene Buffer, drawn with `0x150A0E4C` into any target other than the display buffer): takes the same path as the display blit into the addon's `UNORM16` UI buffer. When headroom is active (non-Vanilla HDR with **Peak Brightness** above **UI Brightness**), both the scene copy and `0x607B2AA1`/`0xBCE32EDA` interface layers divide RGB by `8` so highlights fit below `1.0`, and `0x41CE20BC` is replaced by a two-draw composite that limits each texel before filtering (`MIN` limited to `max(scene, 1)`, then `MAX` limited to `1`) so scene highlights stay behind transparent interface without letting additive layers exceed the display or brighten filtered glyph edges. Without headroom (Vanilla, SDR, Preset Off, or peak at or below UI white), RGB stays unscaled and clips at `[0, 1]`. When UI size equals the window size, the game draws `0x607B2AA1`/`0xBCE32EDA` layers straight onto the `float16` display buffer; on the first such draw the addon copies the display buffer into its own `UNORM16` buffer (divided by `8` whenever a preset is active, unscaled only with Preset Off), redirects the layers there, and composites back (`MIN` then `MAX`, preserving negative wide-gamut values) before any other shader, a barrier on the display buffer, or the end of the command list. A `0xBCE32EDA` draw that uses a color as blend factor does not open the copy, and closes an open one; it and later layers then draw unscaled onto the display buffer until the game next binds a render target.
   - **SDR draws** (ordinary textures drawn to the display buffer, or any other draw to a non-square target narrower than the window that is not the Scene Buffer): clamps to SDR `[0, 1]` so UI panels do not blow out over HDR highlights.
   - **3D scene draws** (everything else, such as a `4096×4096` Scene Buffer): outputs unclamped RGB.
4. Battle damage numbers are drawn into the Scene Buffer before tone mapping, with `0xA468F74B` and vertex shader `0x150A0E4C`. World particles use the same pixel shader with a different vertex shader and stay unclamped. For the numbers, `addon.cpp` sets a per-draw flag, and the shader clamps them to SDR and rescales them so the display blit puts them at **UI Brightness**. `OnCreatePipeline` switches their `SRC_ALPHA + ONE` blend to `MAX`, so they cannot add up with the scene into an HDR highlight; the blend is fixed when the pipeline is created, so it stays on with Preset Off. With anti-aliasing on, they are drawn after it, so they stay sharp.
5. Character name plates are also drawn into the Scene Buffer, with `0x020AB888` and the same vertex shader. They get the same per-draw flag, clamp and rescale. Their normal alpha blend is unchanged. With anti-aliasing on, they are also drawn after it. The blur around a character uses the same two shaders. It is recognized by its texture, which is a render target, keeps the original clamps, and follows **Game Brightness**. Its texels are limited to 1.0 first, because Portfix draws it from the float image.
6. `OnCreateSampler` upgrades two groups of samplers to anisotropic filtering at the level set by **Anisotropic Filtering** (default 16×): every mipmapped sampler (`max_lod > 0`), and every bilinear sampler (`0x14`, including the `4096×4096 → 3840×2160` scene downsample blit). Mipmapped `MAG=POINT` samplers (`0x1`) are included, so those textures are also smoothed up close. Point samplers without mips (`0x0`, `0x10`: map, slider brackets, logo, text) are untouched.
7. `SwapChainPass` encodes the final display buffer to **HDR10 (PQ)** or **SDR** via the runtime **Output Mode** toggle. On swapchain initialization (falling back to the first present if display info is not yet available), `addon.cpp` queries the display via `GetDisplayInfo` and updates **Output Mode** when Windows display HDR state has changed since the last detection (`HDR10` when Windows HDR is active, `SDR` otherwise). **Gamma Correction** defaults to `2.2` in `HDR10`, and is disabled and forced off in `SDR`. Each preset keeps separate **Tone Mapping** and **Color Grading** values for `HDR10` and `SDR`. The SDR values use the same config keys with `SDR` at the end, for example `ToneMapTypeSDR`. `SyncOutputMode` switches the keys when the output mode changes. **Tone Mapper** defaults to `Prism` in `HDR10` and `Vanilla` in `SDR`. The brightness settings are shared, apply only in `HDR10`, and are not reset in `SDR`. Values saved by older versions are used for `HDR10`.
8. `settings_ui.hpp` draws the settings overlay in the Falcom Engine+ style. It replaces only the drawing code: settings, presets and saved values still come from `src/utils/settings.hpp`. **HDR** holds the Display Output, Tone Mapping and Color Grading sections, and **Graphics** holds the Anti-Aliasing and General sections, with the settings in items 9 and 10. **Info** shows status and credits, and **Performance** shows what the addon's work costs. Debug builds also have a **Debug** page with test settings. A new section appears under **HDR** unless its name is added to `CATEGORIES` or to the Graphics sections in `is_active_row`.
9. **Anisotropic Filtering** changes state that is fixed when a sampler is created. `DllMain` reads it once at startup, so changes apply after a game restart, and the overlay shows a notice until then. It is global: presets, Preset Off and **Reset All** do not change it. **Off** leaves the game's own sampler state unmodified.
10. **Anti-Aliasing Method** (`Off` by default) sends the 3D scene through the 64-bit `renodx-ffxi-helper.exe`, which anti-aliases it at its own resolution with NVIDIA DLAA or AMD FSR. To do this, `scene_split.hpp` submits dgVoodoo2's D3D12 command list before the first name plate or damage number, or before the scene is drawn to the display buffer when there is none, and then reopens it with the same state. The state tracking this needs is added at startup only when anti-aliasing is on, so turning it on for the first time needs a game restart. After that it can be turned off and on while playing. The tracking stays until the next start. Switching to another method starts a new helper, so the original scene shows for a few seconds. The setting's config key is `DLAA` (`0` Off, `1` DLAA, `2` FSR 3, `3` FSR 4). For FSR, the helper loads AMD's two DLLs from its own folder and uses the newest version of the selected FSR that AMD offers for the GPU. FSR 4 is offered only on supported Radeon GPUs. There is no automatic change to the other one. `renodx-ffxi-helper.log` shows the version. FSR sharpening is off. Presets, Preset Off and **Reset All** do not change **Anti-Aliasing Method**. **DLAA Preset** (default `K`) selects the DLSS model and applies without a restart: the helper replaces only the DLSS feature and starts a new history. The list holds the presets that give different images in `nvngx_dlss.dll` 310.9.16. All other presets are the same as `K`. With DLL 310.3.0, `L` and `M` are also the same as `K`. Check this again when the DLL version changes.
11. **Performance** measures only while the page is open and refreshes twice a second. **Frame** is the time between presents, and **Frame Share** is each row's average divided by the average frame time, not the FPS that turning a feature off would gain. **Anti-Aliasing** (GPU) is the time between two timestamps in the game's queue; it includes the scene, depth and vertex copies, waiting for the helper, and any other GPU work in between, and GPU times rise when the GPU lowers its clock at low load. Under it, the helper reports **DLAA or FSR** (the selected method itself), **Motion Vectors**, and **Color Conversion** (sRGB decode and encode), and **Copies and Waiting** is the rest of **Anti-Aliasing** (not below 0, with no maximum because the parts come from slightly different frames); replace the addon and `renodx-ffxi-helper.exe` together. **Object Motion** (CPU) covers `UpdateObjectMotion` and the scenery comparison, not pipeline lookup, bind callbacks or extra driver work; its GPU cost runs inside the game's own draws and cannot be isolated. **Anti-Aliasing Frame** (CPU) starts after the checks, the state snapshot and `PrepareFrame`. **Scene Draws**, **Scene Text** and **Interface Draws** (CPU) time only this addon's own shader callbacks, not the shared RenoDX code that calls them. GPU frame time, the GPU cost of tone mapping and interface draws, the swap chain proxy and shared RenoDX code (`src/mods`, `src/utils`) are not measured.

## Default Look

In `HDR10`, the default is `Prism` with `Neutral` primaries, the `C-Infinity Rolloff` shoulder and **Gamma Correction** at `2.2`. In `SDR`, it is `Vanilla` without gamma correction.

The `HDR10` default differs from `Vanilla` because Prism keeps highlights that the original clips at `1.0` and compresses them to fit **Peak Brightness**. It adds no grade of its own: **Exposure** is `1`, **Highlights**, **Shadows**, **Contrast**, **Saturation**, **Highlight Saturation**, **Highlight Definition** and **Shadow Softness** are `50`, which is a factor of 1, and **Deep Shadow** is `0`. **Attenuation** `50` is Prism's own default. It is part of the highlight compression and makes bright colors less saturated.

The settings were compared with `Vanilla` in screenshots and judged by eye. One indoor scene with fog was also measured from two HDR10 screenshots, both with **Gamma Correction** at `2.2`: up to 100 nits, the median luminance of `Prism` was within 1% of `Vanilla`. Only luminance was compared, not color.

For the original look, use the `Off` preset, which also turns off grading and **Gamma Correction**. The `Vanilla` tone mapper restores the original clamps, but grading still applies, and so does **Gamma Correction** in `HDR10`. Neither changes **Anisotropic Filtering** (`16x` by default, `Off` for the original filtering), or the `MAX` blend for damage numbers described above.

## Shader Files

File names are `{Name}_{CRC32}.ps_5_1.hlsl`. The name says what the shader computes. A use is listed only where the addon code identifies it.

| Hash | Name | Computes | Proven use |
|---|---|---|---|
| `0x8C5BA69F` | `SceneBlitModulate2x` | texture × vertex color × 2 | `SCENE_BLIT_PS_HASH`: display blit, scene copies, 3D and SDR draws |
| `0x607B2AA1` | `InterfaceModulate2xAlphaTest` | the same, with alpha test | `INTERFACE_PS_HASH`: interface layers |
| `0xBCE32EDA` | `InterfaceFillAlphaTest` | vertex color, alpha test | `INTERFACE_FILL_PS_HASH`: untextured interface layers |
| `0xC20F73D9` | `SceneImageModulate2xAlphaTest` | vertex color × texture × 2, alpha test | Draws the image of a character with a blur effect or a fade into the scene |
| `0x020AB888` | `NamePlateModulate2xAlpha4xAlphaTest` | texture × vertex color × 2, alpha × 4, alpha test | `NAME_PLATE_PS_HASH`: name plates. World draws share it |
| `0xA468F74B` | `DamageNumberModulate2xFactor2xTableFog` | texture × vertex color × 2, × factor × 2, table fog | `DAMAGE_NUMBER_PS_HASH`: damage numbers. Particles share it |
| `0x89787B71` | `Modulate2xFactor2x` | texture × vertex color × 2, × factor × 2 | |
| `0xC2FAB68B` | `Modulate2xFactor2xTableFog` | the same, table fog | |
| `0x4B592F3A` | `Modulate2xFactor2xAlphaTestTableFog` | the same colors, alpha from texture and factor, alpha test, table fog | |
| `0x17E85B0E` | `Modulate2xAlpha4xVertexFog` | texture × vertex color × 2, alpha × 4, vertex fog | |
| `0x5B565211` | `Modulate2xAlpha4xAlphaTestVertexFog` | the same, alpha test | |
| `0xAEB7F7F9` | `Modulate2xAlpha4xTableFog` | texture × vertex color × 2, alpha × 4, table fog | |
| `0x37CCC159` | `ModulateFactor4xTableFog` | texture × vertex color, × factor × 4, table fog | |
| `0x01129797` | `FactorModulate4x` | texture × factor, × vertex color × 4 | |
| `0x1C3239E8` | `FactorModulate4xTableFog` | the same, table fog | |
| `0x34E58142` | `UntexturedFactor2x` | vertex color × factor × 2 | |
| `0x73034FE9` | `UntexturedFactor2xTableFog` | the same, table fog | |
| `0x32F8ACA8` | `CubemapReflectionAlphaTestTableFog` | texture plus cubemap reflection, alpha test, table fog | |
| `0xB69C7584` | `BumpLighting` | normal map lighting | |
| `0x4D0594FE` | `BumpLightingVertexFog` | the same, vertex fog | |
| `0x18587776` | `BumpLightingAlphaTestVertexFog` | the same, alpha test | |

Each file keeps the decompiled original body, its registers and its statement order. Every addition is marked `// CUSTOM:` and only overrides the result of an original clamp, the output or, for the blur around a character in `0x020AB888`, the texel. `common.hlsli` holds the declarations that dgVoodoo2 shares between shaders, and the code used by several files.

3Dmigoto's `cmd_Decompiler.exe` cannot read `ps_5_1` operands. To make a new baseline:

1. Dump the original shader with the DevKit. Its CRC32 must match the hash in the file name.
2. Disassemble it. Rewrite the declarations and register names to `ps_5_0` without changing an instruction, for example `CB3[3][9]` to `cb3[9]` and `T0[1]` to `t1`.
3. Assemble and decompile the result with `cmd_Decompiler.exe`. It needs `d3dcompiler_46.dll` from its own zip file next to it.
4. Put the register arrays and spaces back. Change conditions on `cb3` such as `cb3[9].www ? a : b` to `asuint(cb3[9].www) ? a : b`, because the original tests bits and not a float.
5. Compile it as `ps_5_1` and compare its assembly with the original before adding custom code. dgVoodoo2 does not use Microsoft's compiler, so the instruction order differs. The inputs, resources, constants, clamps, alpha test and output must agree.

Keep dumped files outside `src/games/ffxi`. The build also picks up `.cso` files from hidden folders.

## Known Limitations

- **Window-sized display buffer**: The final blit is recognized only when the game's display buffer has the same size as the swapchain.
- **Background resolution equal to the window size**: Depth of field and cross-fades draw a copy of the scene back into the Scene Buffer. They are recognized by that target, so an effect in the first frame after the Scene Buffer is created can be tone mapped twice.
- **Highlights behind transparent UI**: When headroom is off (Vanilla, SDR, Preset Off, peak at or below UI white, temporarily while an unsupported draw logs `Unsupported interface draw: pixel shader 0x... Highlights behind the interface are off while it is used.`, or until restart after an unsupported blend, which logs `Highlights behind the interface are off until restart`, or an unsupported composite pipeline), scene parts brighter than UI Brightness are clipped in each channel behind transparent UI. With headroom on, subtractive shadows over highlights are weaker than in the original (a `0.5` shadow over `2.0` leaves `1.5`, where a clipped copy left `0.5`), and a layer blended over text that already passed UI white can look slightly brighter than the original.
- **UI background order**: Before the first switch to the addon's UI buffer, a scene copy without a display blit before it in the same frame is not recognized and is treated by its size. None was seen in 280 recorded frames.
- **Extra scene targets**: Non-square effect targets that are narrower than the window and are not the Scene Buffer are clamped to SDR.
- **First frame**: When the Scene Buffer is window-sized, or non-square and narrower than the window, `0x8C5BA69F` scene draws are clamped until the first final blit after that buffer is created. The interface also uses the game's UI buffer for its first frame until the first scene copy after the composite registers it.
- **Unreadable `t0` descriptor**: Classification falls back to target size only.
- **Still clamped at 1.0**: `0x5AA5078C`, `0x8E52541A`, `0x222C20ED`, `0x53DC6BA5` and `0xB765752A` are non-fogged `MODULATE2X` shaders that may draw UI. Each needs DevKit identification before it is replaced.
- **Blur around characters**: It keeps the original limit of 1.0, so the blur itself has no HDR highlights. The character does.
- **Damage number and name plate brightness**: Both are still tone mapped and graded with the scene. They can end up slightly below UI Brightness. With `RenoDRT`, a 1000-nit peak and default brightness, white is about 2% lower. Lower peaks and higher UI Brightness increase the difference.
- **Damage numbers and name plates in Vanilla**: The Vanilla tone mapper keeps both at Game Brightness. The `MAX` blend for damage numbers is fixed when the pipeline is created, so it also applies in Vanilla and with Preset Off, where the additive layer can look slightly dimmer than the original.
- **Other scene text**: Melee and offensive spell damage numbers were confirmed in game to follow UI Brightness. Healing numbers were not tested. Other pop-up text may use other shaders and stay HDR. Any other draw that uses one of the two shader pairs is also limited to UI Brightness.
- **Anisotropic Filtering reach**: UI draws that use a bilinear sampler are upgraded too. For the `4096×4096 → 3840×2160` scene blit, 2×, 4×, 8× and 16× should look the same, and only **Off** should differ.
- **Prism and in-world text**: Prism compresses highlights earlier than `RenoDRT`, so damage numbers and name plates end up further below UI Brightness.
- **Names behind scenery in Anti-Aliasing**: Names are drawn without jitter but are tested against the jittered scene depth. Names partly behind scenery can shimmer slightly at the edge that hides them.
- **Object motion for one frame**: A character has only camera motion in its first frame, and sometimes for one more frame when the game changes its index buffer. When the number of identical models changes, some of them can have wrong motion for one frame. Scenery that starts to move, such as a door or a windmill that appears, also has only camera motion for one frame.
- **Identical moving objects close together**: When it is not certain which one was which in the last frame, they have only camera motion.
- **Objects with many copies**: Scenery such as plants that is drawn more than 16 times in one frame can have only camera motion.
- **Characters with a blur effect or a fade**: The game draws them into an image of their own first. They are anti-aliased and have their own motion there. The blur around them has only camera motion, and the scene behind a see-through character gets the character's motion, so both can leave faint trails.
- **Ships**: Their own motion has not been checked in game.
- **Draws after scene text in Anti-Aliasing**: Anything drawn into the Scene Buffer after the first name plate or damage number is not anti-aliased. `ReShade.log` has one `misses anti-aliasing` line for each different shader pair if this happens. Effect particles (`0x0705E76E` with `0xA468F74B`) are known to do this in combat. A solid-color draw of 4 vertices without a texture (vertex shader `0x150A0E4C` with pixel shader `0x92F0B3B9`) was logged once, between screenshots of two different areas. It is probably the fade when changing areas, but this is not confirmed.
- **FSR**: Only `FSR 3` on an NVIDIA GPU has been tested in game. `FSR 4`, and AMD and Intel GPUs, are untested. Particles, spells and other transparent effects can leave trails, because FSR gets no mask for them.

## Prism

`prism.hlsl` is an unmodified copy of [Prism](https://oopydoopy.github.io/Prism-Primary-Tool/) v1.1.1 by OopyDoopy (MIT). Do not edit it. The FFXI wiring is in `SceneBlitModulate2x_0x8C5BA69F.ps_5_1.hlsl`, `shared.h` and `addon.cpp`. **Primaries** (`Intermediate` and `Advanced`, when `Prism` is selected) switches between `Prism Default` and tool-generated `Neutral` (`0°` Oklab hue drift) primaries, and **Shoulder** (`Advanced`) switches between `Reinhard` and `C-Infinity Rolloff`. The defaults are `Neutral` and `C-Infinity Rolloff` in both output modes. As in the Prism tool, **White Clip** (`Advanced`, 1 to 100, default 100) applies to both shoulders, and **Compression Strength** (`Advanced`, 1 to 5, default 1.5) appears only with `C-Infinity Rolloff`. Input and output gamut are fixed to BT709. The tool's Prism Default preset sets the strength to 5, but its Reinhard shoulder ignores that value, so **Primaries** does not change it here.

### Tuning Prism primaries

1. Install `EXRCapture.addon32` next to the game.
2. In `SceneBlitModulate2x_0x8C5BA69F.ps_5_1.hlsl`, temporarily replace `tonemapped = renodx::draw::ToneMapPass(linear_color);` with `tonemapped = linear_color;` and rebuild, so that `RenoDRT` shows the scene without tone mapping. Note your current settings, then set **Output Mode** to `HDR10`, **Tone Mapper** to `RenoDRT`, **Gamma Correction** to `Off`, **Peak Brightness** to `4000` and **Game Brightness** to `80`.
3. In the capture addon, select HDR10 PQ/BT.2020 as the source and set SDR reference white to `80`. A value of `1.0` in the EXR is then game white. Highlights are clipped at 50 times game white.
4. Capture several scenes with bright and saturated colors. The capture includes the UI, so hide it if possible.
5. Load the EXR files in the [web tool](https://oopydoopy.github.io/Prism-Primary-Tool/), tune the primaries, and select **Download RenoDX HLSL**.
6. Undo the change from step 2. Then replace `prism.hlsl` with the download and rebuild. If the new version changes `CreateResolved`, update its call in `SceneBlitModulate2x_0x8C5BA69F.ps_5_1.hlsl`. Update the version above.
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

[Anti-Aliasing Files](../README.md#anti-aliasing-files) lists the DLLs that go next to the helper. Never commit them. The release zip includes them, unmodified.

- **DLAA**: The `external/DLSS` submodule has an older `nvngx_dlss.dll`, in which presets `L` and `M` are the same as `K`. Never put that older DLL in a release. NGX writes its logs to `%LOCALAPPDATA%\renodx-ffxi-helper`.
- **FSR**: The AMD headers in `helper/ffx` are unmodified copies from the same SDK as the DLLs. When the SDK version changes, update the headers and both DLLs together.

### Release Package

`release/package.ps1` makes `build32/ffxi-release/renodx-ffxi.zip`, which Git ignores. It does not upload anything. The name must not change, because the download link in the README depends on it.

1. Download the DLLs listed in [Anti-Aliasing Files](../README.md#anti-aliasing-files), and extract the official [dgVoodoo2 2.87.8](https://github.com/dege-diosg/dgVoodoo2/releases/tag/v2.87.8) zip. Keep both outside the repository.
2. Commit all changes, and build the helper from an **x64** prompt.
3. From an **x86** VS 2022 Developer Prompt with LLVM on `PATH`, run:

   ```powershell
   powershell -ExecutionPolicy Bypass -File src/games/ffxi/release/package.ps1 -DlssDll <path to nvngx_dlss.dll> -FsrDir <folder with both AMD DLLs> -DgVoodooDir <dgVoodoo2 folder>
   ```

The script checks the downloads, builds the addon and makes `dgVoodoo.conf` from the dgVoodoo2 default. It stops if the helper is out of date or a file contains a local path. When DLSS, FSR or dgVoodoo2 changes, update the hashes and line numbers in the script, the texts in `release/` and the README together.
