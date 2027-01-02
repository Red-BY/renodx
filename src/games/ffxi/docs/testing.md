# RenoDX for Final Fantasy XI: Manual Verification

See the [README](../README.md) for requirements and [technical.md](./technical.md) for how the mod works.

1. Copy `renodx-ffxi.addon32` into `...\SquareEnix\PlayOnlineViewer\` (with FFXI closed).
2. Launch FFXI via Ashita 4 and confirm **RenoDX for Final Fantasy XI** loads in ReShade (`Home` → Add-ons) with `D3D12CreateDevice` and `r10g10b10a2_unorm` swapchain upgrade in `ReShade.log`.
3. Verify HDR headroom (> `203` nits) on bright lanterns, sunlit terrain, and magic spells using Lilium's HDR Analysis while midtones remain neutral.
4. Verify **Game Brightness** and **UI Brightness** scale the 3D scene and 2D HUD / Ashita overlays independently, and confirm transparent UI (compass, chat fade, party window) stays legible over bright highlights.
5. Verify **Tone Mapper** (`Vanilla` / `RenoDRT` / `Prism`) and **Output Mode** (`HDR10` / `SDR`) switch cleanly at runtime.
6. In `SDR` output mode, restart the game and confirm the image stays SDR instead of switching to HDR10.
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
29. Across UI sizes (`960×540`, `1024×720`, `1920×1080`, `3840×2160`, `5120×2880` with a 4K window and background, and with UI size equal to the window size using both the same and another background size): on character select at **Game Brightness** `203` with **UI Brightness** `120`, `203` and `300`, confirm hair and collar highlights match the scene; confirm the compass has no edges; confirm shadows, bars, chat and cursor glow look the same at every size and match Preset Off at Game = UI = `203`; confirm white text over bright sky and snow at UI `120` stays readable; confirm Preset Off at `1920×1080` and above no longer darkens text over shadows compared to `960×540`; open and close the map: no flash; switch presets and tone mappers with a menu open, zone and alt-tab with no flash, missing or frozen interface; confirm `ReShade.log` has no `Highlights behind the interface are off` line (temporary fallback `while it is used` or `until restart`) and no UI buffer or composite pipeline creation error; confirm anti-aliasing on shows no regression.
30. With the background resolution equal to the window size, watch a cross-fade and a depth of field scene. Confirm brightness and color do not jump when the effect starts or ends.
31. With an unpatched `pol.exe`, confirm the **HDR** page shows **4GB Patch Missing** above **Output Mode**, **Info** shows **4GB Patch** as `Missing` in amber with what to do, and `ReShade.log` has one `The 4GB patch is missing` line. Apply the patch and restart. Confirm the notice and the log line are gone, and **Info** shows `On` in green. Confirm **Info** has no **Reset Category** button, is not dimmed with the `Off` preset, and its text wraps when the overlay is narrow.
32. With the patch applied, a 4K window and Lilium's HDR Analysis enabled, play for a while and change zones. Then switch **Output Mode** 10 times, waiting for the effects to load each time. Confirm the game does not crash and the image is correct in both modes.
33. In `Preset #1`, set **Contrast** to `60` in `HDR10` and `40` in `SDR`, and pick a different **Tone Mapper** in each. Switch **Output Mode** several times and confirm each mode keeps its own values. Repeat in `Preset #2` and `Preset #3`, and confirm all six sets of values stay separate.
34. Restart the game with Windows HDR on, then with it off. Confirm the values from step 33 are restored in each mode.
35. While the game runs, turn Windows HDR off and on. If **Output Mode** changes, confirm the values change with it. Confirm nothing from one mode appears in the other.
36. Use **Reset All** in `SDR`. Confirm only the SDR values return to their defaults, and that the `HDR10` values, including **Game Brightness**, **UI Brightness** and **Gamma Correction**, are unchanged. Then use **Reset All** in `HDR10` and confirm the SDR values are unchanged.
37. In each output mode, select the `Off` preset and confirm the vanilla look. Then, with `Off` selected, turn Windows HDR off or on so that **Output Mode** changes, select `Preset #1`, and confirm the values are the ones saved for the new mode.
38. After a change to the replacement shaders, compare the same views before and after with `Vanilla`, `Prism` and the `Off` preset: a town and an outdoor area with fog, water or metal with reflections, foliage and other cut-out textures, character equipment, spell effects, names and damage numbers, and the interface. Confirm there is no visible difference and `ReShade.log` has no new error. Repeat once with **Anti-Aliasing Method** on and confirm moving characters have no new trails.
39. Open **Info** and confirm the **Credits** card is below **Status**, its text wraps when the overlay is narrow, and it is not dimmed with the `Off` preset.
40. In `HDR10` with `Prism`, stand near a character with the game's blur effect, such as the trust Selh'teus, and turn the effect off and on. Confirm its highlights are equally bright both ways in Lilium's HDR Analysis. Repeat with `Vanilla` and in `SDR`, and watch a character fade in and out. Confirm no jump in brightness.

## DLAA

Steps marked **Debug build** need the Debug addon. Do not load a Debug `renodx-devkit.addon32` with the Release addon.

In these steps and on the Debug page, turning **DLAA** on or off means setting **Anti-Aliasing Method** to `DLAA` or `Off`.

1. Start the game with **DLAA** off. Confirm the image, HDR, Prism and the UI are unchanged, and `ReShade.log` has no `ffxi_split` or `ffxi_helper` line.
2. Turn **DLAA** on. Confirm the image does not change, the restart notice appears in **Graphics**, **Info** shows `Restart Needed`, and no helper runs. Turn it off and confirm the notice disappears.
3. Turn it on and restart the game. Confirm `ReShade.log` has one `ffxi_helper: Ready` line, **Info** shows `Active` in a 3D scene, and there is no restart notice.
4. Turn **DLAA** off and on several times while playing. Confirm the scene switches cleanly, the helper leaves Task Manager after each off, and a new `ffxi_helper: Ready` line appears after each on. No restart notice may appear.
5. End `renodx-ffxi-helper.exe` in Task Manager while playing. Confirm the game continues with the original scene and no shaking, `ReShade.log` has one line about it, and **Info** shows `Helper Stopped`. Up to a few frames that were in flight can show an older scene. Turn **DLAA** off and on and confirm `Active` returns. Then test a helper that hangs: in a 3D scene, open Resource Monitor, right-click `renodx-ffxi-helper.exe` on the **CPU** tab and select **Suspend Process**. Confirm the picture freezes for about 2 to 3 seconds and then continues with the original scene, **Info** shows `Helper Stopped`, and `ReShade.log` has one `The helper stopped responding` line. Turn **DLAA** off and on, confirm `Active` returns, and repeat 5 times, because the result can depend on timing. If the picture is still frozen after 10 seconds, end the helper in Task Manager.
6. Exit the game and confirm the helper is gone from Task Manager.
7. Move `renodx-ffxi-helper.exe` away and start the game with **DLAA** on. Confirm the original scene, `Helper Stopped` and one error line.
8. Select the `Off` preset, then use **Reset All** in `Preset #1`. Confirm **DLAA** stays on both times. Use **Reset Category** in **Graphics** and confirm it turns off.
9. Confirm `ReShade.log` has `ffxi_split` timing lines with `skips=0` and no errors, and that frame pacing with `relimiter.addon32` is unchanged. These lines appear only while the helper gets frames, not while it starts or after it stopped. A `Skipped` line gives the reason a frame was not split. `gpu_gap` covers the whole added GPU time: the copies, the helper's work and both waits.
10. **Debug build**: set **Helper Mode** to `Copy`. Confirm the image is identical to **DLAA** off and panning the camera has no added lag in town, outdoors, in combat, while zoning, in menus and after alt-tab.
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
29. Turn the game's blur effect on and stand near a character that has it, such as the trust Selh'teus or a summon. Confirm its edges are as smooth as with the effect off, also while it walks and attacks. The character can look slightly softer. Turn the effect off and confirm the character still looks as before.
30. Watch characters fade in and out, for example by walking toward and away from a crowd. Confirm no shaking, doubled edges or flash at the start and end of the fade.
31. With Portfix, repeat step 29 with `/portfix halo` on and off, and once without Portfix. Confirm the character's edges stay smooth each time. With the halo fix off, the blocky outline is the game's own.
32. Let a character with the effect walk in front of and behind other characters and scenery, also with several such characters on screen. Confirm correct edges, and that no character takes over the movement of another one.
33. At night, stand near lanterns and turn the camera. Confirm their glow does not flicker more than with **DLAA** off.

## FSR

These checks are for an NVIDIA RTX GPU.

1. Start with a saved **DLAA** on. Confirm **Anti-Aliasing Method** shows `DLAA` and works as before.
2. While playing, select `FSR 3`. Confirm the original scene for a few seconds, then `Active` on **Info** and smooth scenery edges. **DLAA Preset** is greyed out. `renodx-ffxi-helper.log` has `FSR 3.1.6 is available` and no DLSS line.
3. Stand still and compare `Off` and `FSR 3`. Confirm the picture does not shake, shift or change in brightness, and that thin edges are sharp, not doubled.
4. Pan the camera, run, fight, cast spells, and watch windmills and walking characters. Compare with `DLAA`. Note trails behind particles and spells.
5. Zone, teleport, open menus and alt-tab. Confirm no old picture stays.
6. Select `FSR 4`. Confirm `Unavailable` on **Info**, the original scene and no shaking. The helper log lists the offered versions. Select `FSR 3` and confirm it becomes `Active`. Then switch between all four options several times, also quickly. Confirm no shaking, and that only one helper runs afterward.
7. Open **Performance** with `FSR 3`. Confirm all rows have values and the parts add up to **Anti-Aliasing**. Compare **DLAA or FSR** with DLAA `K`.
8. Close the game, move `nvngx_dlss.dll` away and start with `FSR 3`. Confirm `Active`. Select `DLAA` and confirm `Unavailable`. Put the file back.
9. Close the game, move one AMD DLL away and start with `FSR 3`. Confirm `Unavailable`, the original scene and no shaking. Select `DLAA` and confirm it works. Repeat with the other DLL, then put both back.
10. With `FSR 3`, end `renodx-ffxi-helper.exe` in Task Manager. Confirm the original scene and `Helper Stopped`. Select `DLAA` and confirm it starts.
11. Restart with `FSR 3` saved. Confirm it is still selected and becomes `Active`.
12. With a `4096x4096` background, play for about 15 minutes with `FSR 3`. Confirm no crash and no new error in `ReShade.log`.
13. Repeat DLAA steps 29 to 33 with `FSR 3`.

## Debug Page (Debug builds)

**Helper Mode** (**Debug** page, `Anti-Aliasing` by default) needs **Anti-Aliasing**. It selects what `renodx-ffxi-helper.exe` returns:

- **Copy**: the scene, unchanged.
- **Depth Debug**: the scene depth. The far plane is magenta. Other surfaces go from black at 1 world unit from the camera to white at 1000.
- **Motion Debug**: motion since the last frame. Dark gray is no motion. The color is the direction, and it is brighter and more saturated at higher speeds, up to 64 pixels per frame. White marks an invalid value. Scenery shows camera motion. With **Object Motion Vectors** on, characters and moving scenery, such as doors, ships and windmills, show their own motion.
- **Anti-Aliasing**: the scene, anti-aliased with the selected method. While it runs, the addon moves the viewport of scene draws by less than half a pixel, differently in each frame. When the method is unavailable, the scene is unchanged and there is no movement. Name plates and damage numbers are drawn on top of the result, without the movement. Turn off **Nameplates After Anti-Aliasing** (on by default) to send them through anti-aliasing with the scene.

**Object Motion Vectors** (**Debug** page, on by default) works in `Motion Debug` and `Anti-Aliasing`. Characters and other models that the game animates on the CPU then also write motion vectors to a texture, and so does scenery that moves, such as doors, ships, lifts and windmills. The helper uses them instead of camera motion where the model is visible. They include walking and animation. `ReShade.log` has these `ffxi_motion` lines:

- `Motion vectors for vertex shader ... with pixel shader ...`: a shader pair that writes motion vectors, once per pipeline.
- `No motion vectors for vertex shader ... with pixel shader ...`: a pair that keeps the game's own shaders, with the reason.
- `draws=... matched=... patched=... cpu_avg=... cpu_max=... clipped=... copied_avg=... uncounted=... counted=... dropped=... scenery_draws=... scenery_moving=... scenery_unsure=... scenery_patched=...`: totals since the last such line, after every 120 splits. `draws` can have their own motion, `matched` were also found in the frame before, and `patched` wrote motion vectors, including scenery. `clipped` have only camera motion in the next frame, because their vertices did not fit in the copy. `uncounted` have no known vertex count, so 4096 vertices are copied for each of them. They still have their own motion, but it would be wrong for a model that uses more vertices. `counted` are the index ranges that were read, which takes a few frames after a model first appears, and `dropped` are the counts discarded because the game changed or destroyed the index buffer. `scenery_draws` are scenery draws that were checked for movement, which are not part of `draws`. `scenery_moving` moved within the last 30 frames, `scenery_unsure` are those without a certain match in the frame before, and `scenery_patched` wrote motion vectors. The CPU times and the copied vertices are per frame.

The addon reads the view and projection matrices from the first scene draw that has a complete camera, and copies the scene depth buffer to a texture shared with the helper. A frame without a camera or without depth is shown unchanged. This is expected on the first frames. `no_camera` in the `ffxi_split` timing lines counts the frames without a camera. The game also uses the scene depth buffer with a second window-sized target, for a visibility test (vertex shader `0x150A0E4C` with pixel shader `0x0A37509C`). That test does not write depth. Characters with a blur effect or a fade are drawn into that same target first, with depth, and have jitter and their own motion there.

1. Start the game with **DLAA** on and **Helper Mode** at `Copy`. Confirm the image is unchanged and `ReShade.log` has no `Scene depth skipped` or `The scene depth buffer is cleared` line.
2. Select `Depth Debug`. Confirm distant scenery has clean shading that is not blank, flickering or overwritten by shadows. Note whether the sky is magenta.
3. Select `Motion Debug`. Stand still and confirm the screen is an even dark gray. Pan the camera in each direction and confirm the scenery and sky light up smoothly, with the opposite color for the opposite direction and no white pixels.
4. Zone or teleport in `Motion Debug`. Confirm at most a brief return to dark gray, with no motion colors that stay.
5. End `renodx-ffxi-helper.exe` in Task Manager in `Motion Debug`. Confirm the original scene returns, then turn **DLAA** `Off` and `On` and confirm the debug view returns.
6. Compare `gpu_gap_avg` in the `ffxi_split` timing lines between the modes at `3840×2160`.
7. Copy `nvngx_dlss.dll` next to the helper, restart the game and select `Anti-Aliasing`. Confirm `renodx-ffxi-helper.log` has `DLAA is available` and `ReShade.log` has `anti-aliasing available`.
8. Stand still and switch between `Copy` and `Anti-Aliasing`. Confirm jagged scenery edges become smooth without shaking, blur or a shifted border, and that lanterns, spells and the sky keep their brightness. Confirm the interface does not move.
9. Pan the camera in `Anti-Aliasing`. Confirm scenery stays sharp and stable.
10. In `Anti-Aliasing`, zone or teleport, fight, open menus, select the `Off` preset and alt-tab. Confirm no old picture stays on screen.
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
27. In `Motion Debug`, watch a character with the game's blur effect walk while the camera stands still. Confirm it lights up like other characters. Repeat with one that fades in or out.
