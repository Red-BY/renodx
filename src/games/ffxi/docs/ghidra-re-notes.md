# Final Fantasy XI — Ghidra RE Notes (`FFXiMain.dll`)

Static reverse-engineering notes from `FFXiMain.dll` (image base `0x10000000`, 32-bit x86 Direct3D 8, analyzed in Ghidra project `FFXI:/FFXiMain_unpacked.dll` with 14,506 functions).

## 1. Binary Packaging (`POL1`)

- On disk, `.text` (`VAddr = 0x00001000`, `VSize = 0x00328D2E`) has `RawSize = 0`.
- The compressed `.text` image is stored in the `POL1` section (`VAddr = 0x00A00000`, `RawPtr = 0x000AF600`, `RawSize = 0x001E6C00`).
- Entry point RVA `0x00BE6950` runs an LZSS decompressor (`0x10BE69EB..0x10BE6A37`, MSB-first flag byte, 12-bit distance + 4-bit length+3, `distance == 0` terminator) into `.text` and jumps to OEP RVA `0x00317E6F`.
- Unpacking `POL1` offline into a static analysis copy outside the game folder exposes the full `.text` section without attaching to the running process.

## 2. Core D3D8 Wrapper (`CDx`)

- Global `CDx*`: `DAT_1045781c`
- `IDirect3DDevice8*`: `*(g_CDx + 0x0C)` (created via `Direct3DCreate8(0xDC)` in `FUN_100031F0` → `FUN_100033C0`).
- Render-target stack depth: `*(uint8_t*)(g_CDx + 0x158)`
  - `FUN_10009730` — `CDx::BeginScene()`
  - `FUN_10009740` — `CDx::EndScene()`
  - `FUN_10009720` — `CDx::Present()`
  - `FUN_10009F20` / `FUN_10009E20` / `FUN_1000A800` — push texture render target (`GetSurfaceLevel(0)` → `SetRenderTarget` → `SetViewport`)
  - `FUN_1000A0A0` — push surface render target
  - `FUN_1000A2B0` / `FUN_1000A1D0` — pop render target (restores backbuffer `g_CDx + 0x90` / `0x94` when depth reaches 0)
  - `FUN_1000BD50` — `CDx::SetTransform(type, matrix)` (caches `WORLD` at `+0x93C`, `VIEW` at `+0x97C`, `PROJECTION` at `+0x9BC`)
  - `FUN_1000CB20` — `CDx::DrawPrimitive`
  - `FUN_1000CC00` — `CDx::DrawIndexedPrimitive`
  - `FUN_1000CD00` — `CDx::DrawPrimitiveUP`

## 3. Main Frame Loop (`FUN_10011A00`)

Exact per-frame render order:

1. `FUN_10009730()` — `BeginScene()`.
2. `FUN_10009920()` — reset default D3D8 render states.
3. `FUN_1000A800(g_CDx + 0x194, ...)` — push **Scene Buffer** RT and clear color + depth (`FUN_1000A390`).
4. 3D scene execution via the task list `FUN_10074D20` (zone scenery, characters, effects, scene text).
5. **Optional Depth of Field / blur** (`g_CDx + 0x1C0`): pushes secondary RT, copies Scene Buffer (`g_CDx + 0x194`) via `FUN_1000A4F0`, pops RT, draws blurred quad back into Scene Buffer via `FUN_1000AAB0`.
6. **Optional cross-fade** (`FUN_10012F40`, `DAT_10457AC0`): copies Scene Buffer to secondary RT and alpha-blends it back into Scene Buffer via `FUN_1000A4F0`.
   - Both (5) and (6) sample an upgraded RT back into the Scene Buffer *before* the display blit; M2 (`addon.cpp`) guards `0x8C5BA69F` draws targeting the known `scene_buffer_handle` so they are never misclassified as the display blit when background resolution equals window size.
7. Screen tint/flash (`FUN_100132B0`) and scene overlay (`FUN_101D21C0`).
8. `FUN_1000A1D0(0, 0)` — pop Scene Buffer RT (back to **Display Buffer**).
9. `FUN_1000C0B0(g_CDx + 0x190, ...)` — **Scene Buffer → Display Buffer blit**.
10. **Conditional UI Buffer** (`g_CDx + 0x1E0` / `0x1E8`):
    - If UI resolution ≠ window size (`g_CDx + 0x1E0 != 0`): pushes UI Buffer, copies Scene Buffer (`g_CDx + 0x194`) into UI Buffer via `FUN_1000A4F0` (strictly after the display blit), draws all UI, pops UI Buffer, and composites onto Display Buffer via `FUN_1000ABE0` (`0x41CE20BC`, `ALPHAFUNC = GREATER`, `ALPHAREF = 0`).
    - If UI resolution == window size (`g_CDx + 0x1E0 == 0`): skips pushing UI Buffer and draws all UI directly onto the Display Buffer.
11. Post-UI overlays (`FUN_1000A820`, cursor/letterbox), then `FUN_10009740()` (`EndScene`) and `FUN_10009720()` (`Present`).

## 4. Cameras (`CDx::SetTransform` — 61 call sites total)

- **Main scene camera**: `FUN_10015510` sets `VIEW` and `PROJECTION`; `FUN_1017CBD0` re-sets `PROJECTION` from `FUN_10015270()`.
- **All non-scene cameras**:
  - `FUN_10033800` / `FUN_10033A70` — shadow/RTT perspective (`D3DXMatrixPerspectiveFovLH` with aspect `1.0`).
  - `FUN_101CA460` — UI/portrait/compass camera.
  - `FUN_10011A00` — DoF quad view matrix (`param_1 + 0x94`).
  - `FUN_10054E70` — `D3DXMatrixLookAtLH` helper.
  - `FUN_10251030` — `dancer` module view matrix.

## 5. Exhaustive 3D Draw & Object Motion Audit

- **Indexed CPU-skinned models (`FUN_1002DC10`)**: characters, NPCs, monsters, pets, mounts (`DrawIndexedPrimitive`, upload-heap VBs). Covered by character object motion.
- **Zone scenery & moving sub-zones (`FUN_1017CBD0` → `FUN_1017DF70` → `FUN_1017E080` / `FUN_1017F4E0`)**:
  - Static terrain plus moving sub-zones (ships/ferries/airships via slot 1 `param_4 = 1`, multiplying `param_3 + 0x40` by `param_1 + 0x38E1C`).
  - Uses both fixed-function FVF `0x152` and programmable VS variants (`light_count = 0..4`). Covered by M1 + Amendment A1.
- **Zone sub-objects & interactive entities (`FUN_1017C4A0` → `FUN_10185460`; `0x100C4DB8` → `FUN_10185B80`)**:
  - Windmills, big wheels, doors, lifts: default-heap VBs, `CDx::SetTransform(D3DTS_WORLD, obj + 0x40)`, fixed-function FVF, `CDx::DrawPrimitive` (unindexed).
  - dgVoodoo2 emits distinct VS hashes per lighting/fog/FVF state, which is why Amendment A1 classifies scenery pipelines structurally (depth-write + `PatchVertexShader`) instead of by VS hash list.
- **Swaying grass (`FUN_1029D100` / `FUN_1028C280` in `dancer`)**:
  - Multi-stream indexed default-heap VBs (two `stride 12` position streams morphed for wind sway + color + normal/UV) with per-frame buffer cycling. Excluded from object motion (`draw.is_indexed == is_scenery`); uses camera motion.
- **Translucent / non-depth-writing effects**:
  - `FUN_10043F40`, `FUN_10184E20`, `FUN_10183DC0`, `FUN_10186350`/`66A0`/`7360`, `FUN_10085150`/`6300`/`69F0` — particles, spell effects, decals, ground shadows, sky/weather, Home Point crystal glow (no depth write). Intentionally excluded from motion vectors.
- **Unindexed dynamic-VB model path (`FUN_100224D0`)**:
  - Legacy/unindexed `D3DLOCK_DISCARD` upload-heap `DrawPrimitive` path; currently skipped by `draw.is_indexed == is_scenery`. Revisit only if a specific unindexed moving model is observed without motion.

## 6. `D3DTOP_MODULATE2X` / `MODULATE4X` Audit

- 32 functions across `FFXiMain.dll` set `D3DTSS_COLOROP = D3DTOP_MODULATE2X` or `MODULATE4X`, including several 2D/UI/overlay paths (`FUN_10161B70`, `FUN_10120880`, `FUN_1000C0B0`, `FUN_1000A820`, `FUN_10011A00`, `FUN_100132B0`, `FUN_1021EBD0`, `FUN_1025F220`).
- Confirms the 5 remaining clamped non-fogged `MODULATE2X` shaders cannot be blindly unclamped globally without RT/pass gating.

## 7. Characters with a Blur Effect or a Fade (`FUN_1002B6E0`)

`FUN_1002B6E0` draws one character. It uses a separate image when the character has a blur list and game setting `200` is on, or when its color alpha is not `0x80` (fading).

1. `FUN_1001D240` pushes the scene-sized image `DAT_10457F00` with the current depth surface and clears color only. `FUN_1001D0A0` creates the image.
2. `FUN_1002C360` draws the model, with depth test and depth write on. Each part also goes into the shadow target.
3. `FUN_1001D350` pops the image.
4. With a blur list, `FUN_10038A80` copies the image to the 256×256 target `DAT_1047CB08`, and `FUN_10038E10` draws N quads from that copy into the Scene Buffer, offset in a circle and tinted. The last one is opaque and alpha tested. Portfix draws these quads from the full-size image instead.
5. `FUN_1001D3B0` draws the full-size image into the Scene Buffer with the fade's alpha.

All quads are `DrawPrimitiveUP` strips of 4 vertices (`XYZRHW | DIFFUSE | TEX1`) without depth test or depth write.

- **Seen in a recording** of three fading characters: the model uses `0x4CE3AA3B` with `0x4B592F3A` and the scene camera, as in the normal path, and the last paste uses `0x150A0E4C` with `0xC20F73D9`. A blur was not recorded.
- **Shared image**: The visibility test for lights (`0x150A0E4C` with `0x0A37509C`) draws into the same image.
- **Second output**: When `FUN_1000D660` returns true, the game also fills `DAT_10457F04` and `DAT_1047CB0C`. These targets were in no recording.
