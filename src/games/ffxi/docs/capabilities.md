# RenoDX for Final Fantasy XI: Capability Inventory

What the addon uses from RenoDX and ReShade, and why. Update it when a capability is added or removed. See [technical.md](./technical.md) for how each part works and [testing.md](./testing.md) for the checks. Step numbers refer to the first list in testing.md unless another section is named.

**Keep** means the game needs it. **Unresolved** means it is in use, but whether the game still needs it has not been tested.

## Backend

| Capability | Evidence and consumer | Decision | Verification |
|---|---|---|---|
| Direct3D 12, 32-bit | dgVoodoo2 `OutputAPI = d3d12_fl12_0`. `ReShade.log` shows `D3D12CreateDevice` in `pol.exe` | Keep. No other API is supported | Step 2 |
| `ps_5_1` replacement shaders | dgVoodoo2 generates `ps_5_1` with register spaces | Keep | Steps 3 and 38 |
| Shader settings in `b13, space50` | The game's shaders use `b3, space1`. `ReShade.log` shows the added root constants | Keep | Any setting changes the image |
| 64-bit helper program | DLAA and FSR need a 64-bit process | Keep, optional | `DLAA` section |

## Flags and Tracking

| Capability | Evidence and consumer | Decision | Verification |
|---|---|---|---|
| `force_pipeline_cloning` | Replacements are applied as cloned pipelines, so the original pipeline stays available to the interface and object motion code | Unresolved: not tested without it | Steps 3 and 16 |
| `allow_multiple_push_constants` | Allows the added root constants when a game layout already has its own | Unresolved: no such layout has been recorded | Set it to `false` in a Debug build. `Pipeline layout already has push constants` in `ReShade.log` proves the need |
| `use_descriptor_tables`, `trace_descriptor_tables` | The `0x8C5BA69F` callback and the interface composite read the texture bound to `t0` | Keep | Steps 7 and 29 |
| `EnableSubobjectCaching` | `OnReplaceSceneText` and the interface code read the blend state of the bound pipeline | Keep | Steps 8 and 29 |
| `use_snapshot` | `scene_split.hpp` restores the command list state after it submits a list early | Keep, only when anti-aliasing is on at launch | `DLAA` section, steps 1 to 4 |
| `use_resource_cloning` | The swap chain proxy and the upgraded views | Keep | Step 2 |
| `SetUseHDR10`, `set_color_space = false` | HDR10 output. The color space waits until the display state is known | Keep | Steps 6 and 26 |

## Resources and Proxy Shaders

| Capability | Evidence and consumer | Decision | Verification |
|---|---|---|---|
| `r16g16b16a16_typeless` upgrade, `1024×720` and larger | dgVoodoo2 views these targets as `unorm`, which clips at `1.0`. Float views keep highlights | Keep | Step 3 |
| Swap chain proxy shaders | `SwapChainPass` encodes the float display buffer to HDR10 or SDR | Keep | Steps 5 and 6 |
| The addon's `UNORM16` UI buffer and `interface_*` shaders | Interface layers need the original clamp at 0 and 1, which the float upgrade removes | Keep | Step 29 |
| 20 replacement shaders | Each clips RGB at `1.0`, or draws the interface. See [Shader Files](./technical.md#shader-files) | Keep | Step 38 |
| `depth_copy.cs_5_1.hlsl` | Copies the game's depth for the helper | Keep, anti-aliasing only | `DLAA` section |

## ReShade Events

| Events | Consumer | Decision | Verification |
|---|---|---|---|
| `create_sampler` | Anisotropic Filtering | Keep | Steps 20 and 21 |
| `create_pipeline` | `MAX` blend for damage numbers, and the check for unsupported interface blends | Keep | Step 22 |
| `init_swapchain`, `present` | Display detection, output mode, per-frame state | Keep | Steps 6, 34 and 35 |
| `init_command_list`, `destroy_command_list`, `reset_command_list`, `close_command_list` | State of each command list for the interface and anti-aliasing | Keep | Step 29 |
| `bind_render_targets_and_depth_stencil`, `clear_render_target_view`, `barrier`, `bind_viewports`, `bind_scissor_rects`, `bind_pipeline_states` | Redirect the interface to the addon's UI buffer and restore the game's state | Keep | Step 29 |
| `destroy_resource`, `destroy_pipeline`, `destroy_pipeline_layout`, `destroy_device` | Release what the addon created | Keep | Steps 6 and 32 |
| Draw callbacks `ON_INTERFACE_DRAW`, `ON_INTERFACE_COMPOSITE` | Headroom for highlights behind the interface | Keep | Step 29 |
| In `scene_split.hpp`, always on: command queue, command list, query, render pass and barrier events | Know when a command list can be split, also when anti-aliasing is turned on later | Keep | `DLAA` section, step 1 |
| In `scene_split.hpp`, only when anti-aliasing is on at launch: resource, copy, bind, clear and draw events | Camera, depth and object motion | Keep | `DLAA` section |

## Settings and Shared Fields

Every field of `ShaderInjectData` is written by `addon.cpp` and read by a shader. Every setting has a consumer.

| Setting or field | Consumer | Neutral or off value | Decision |
|---|---|---|---|
| **Output Mode** (`swap_chain_output_preset`) | `SwapChainPass`, `SyncOutputMode` | Follows Windows HDR | Keep |
| **Peak**, **Game** and **UI Brightness** (`peak_white_nits`, `diffuse_white_nits`, `graphics_white_nits`) | Tone mappers, `RenderIntermediatePass`, `SwapChainPass`, headroom check | HDR10 only | Keep |
| **Tone Mapper** (`tone_map_type`) | `0x8C5BA69F`, and `IsUnclamped` in the other shaders | `Vanilla` | Keep |
| **Gamma Correction** (`gamma_correction`) | `RenderIntermediatePass`, Prism peak | `Off` | Keep |
| **Exposure**, **Highlights**, **Shadows**, **Contrast**, **Saturation** | `ToneMapPass` and Prism | `1`, then `50` for the others | Keep |
| **Highlight Saturation** | `RenoDRT` and Prism | `50` | Keep |
| **Hue Correction**, **Hue Shift**, **Blowout**, **Flare** | `RenoDRT` only, and shown only with it | No effect with the default tone mappers | Keep |
| **Primaries**, **Shoulder**, **Compression Strength**, **White Clip**, **Attenuation**, **Highlight Definition**, **Shadow Softness**, **Deep Shadow** | Prism only, and shown only with it | See [Default Look](./technical.md#default-look) | Keep |
| `custom_is_scene_blit`, `custom_scene_text_mode` | Set before each draw by the shader callbacks. Not settings | `0` | Keep |
| **Anisotropic Filtering** | `OnCreateSampler` | `Off` | Keep |
| **Anti-Aliasing Method**, **DLAA Preset** | `scene_split.hpp` and the helper | `Off` | Keep |
| **Helper Mode**, **Nameplates After Anti-Aliasing**, **Object Motion Vectors** | Debug page, Debug builds only | Defaults match Release | Keep |
| **Settings Mode** | Which rows the overlay shows | `Simple` | Keep |
