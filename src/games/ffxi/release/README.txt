RenoDX for Final Fantasy XI

WHAT YOU NEED
- Final Fantasy XI. Tested with Ashita 4. The vanilla client and Windower may
  also work, but are untested.
- NTCore's 4GB Patch: https://ntcore.com/software/4gb-patch/
- ReShade 6.8.0 or newer with full add-on support: https://reshade.me/
  Tested with 6.9.1.
- For DLAA: an NVIDIA RTX GPU.
- For FSR 3 and FSR 4: the Microsoft Visual C++ Redistributable (x64):
  https://aka.ms/vc14/vc_redist.x64.exe
- For FSR 4: a Radeon RX 6000 or newer. FSR 4 is untested.

dgVoodoo2 2.87.8 is included. Newer versions are untested.

INSTALL
1. Extract all files from this zip into the folder
   ...\SquareEnix\PlayOnlineViewer. It contains pol.exe.
2. Run the 4GB Patch and select pol.exe in this folder.
3. Run the ReShade installer, select the same pol.exe, and choose
   DirectX 10/11/12. The folder must then contain dxgi.dll. If you already use
   ReShade there, keep it and your ReShade.ini.
4. Set the game's window mode to Borderless Window.
5. Start the game and press Home to open ReShade. RenoDX is on the Add-ons tab.
   Its Info page shows if the 4GB Patch is on.

ANTI-ALIASING
It is off at first. Select Anti-Aliasing Method on the Graphics page, then restart
the game. Use DLAA on NVIDIA RTX GPUs. FSR 3 works on a wide variety of GPUs. All
anti-aliasing on AMD and Intel GPUs is untested.

UPDATE
1. If you changed dgVoodoo.conf, do not replace it. Extract all other files and
   check that your file has the settings below.
2. Always replace renodx-ffxi.addon32 and renodx-ffxi-helper.exe together.
   Anti-aliasing does not work with files from different versions.

Your RenoDX settings are in ReShade.ini. An update does not change them.

SETTINGS IN DGVOODOO.CONF
These differ from the dgVoodoo2 defaults:
[General]     OutputAPI = d3d12_fl12_0
[General]     FullScreenMode = false
[GeneralExt]  PresentationModel = flip_discard
[DirectX]     VRAM = 4096
[DirectX]     dgVoodooWatermark = false
[DirectXExt]  Dithering = disabled
[DirectXExt]  Default3DRenderFormat = argb16161616

PROBLEMS
Report problems in the RenoDX Discord: https://discord.com/invite/renodx
Include the version from renodx-ffxi-version.txt, ReShade.log, and
renodx-ffxi-helper.log if you use anti-aliasing.

UNINSTALL
Delete the files that came with this zip from the folder. ReShade and the 4GB
Patch are separate and stay installed.

LICENSES
DLAA uses NVIDIA DLSS. FSR 3 and FSR 4 use the AMD FSR SDK. The NVIDIA and AMD
DLLs and dgVoodoo2 are not under the RenoDX MIT License. This mod is not
affiliated with or endorsed by NVIDIA or AMD. dgVoodoo2 is by Dege:
https://github.com/dege-diosg/dgVoodoo2
See renodx-ffxi-notices.txt and renodx-ffxi-nvidia-license.txt.
