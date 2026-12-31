# Builds the FFXI release zip. See "Release Package" in ../docs/technical.md.
param(
  [Parameter(Mandatory = $true)] [string]$DlssDll,
  [Parameter(Mandatory = $true)] [string]$FsrDir,
  [Parameter(Mandatory = $true)] [string]$DgVoodooDir
)

$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path "$PSScriptRoot\..\..\..\..").Path
$DlssDll = (Resolve-Path $DlssDll).Path
$FsrDir = (Resolve-Path $FsrDir).Path
$DgVoodooDir = (Resolve-Path $DgVoodooDir).Path

# nvngx_dlss.dll 310.9.16, AMD FSR SDK 2.4.0 and dgVoodoo2 2.87.8, unmodified.
foreach ($file in @(
    @($DlssDll, 'D00B5B0AB29C3CA101B70C3A5ECB3A01B7EF33766A3383A28A18623083E6123E'),
    @("$FsrDir\amd_fidelityfx_loader_dx12.dll", 'E2191D3C0828BE45EB8AFFD4E3EC0378F2293ADC345B772A7170EDCF3B021ECB'),
    @("$FsrDir\amd_fidelityfx_upscaler_dx12.dll", 'AAD4FCCCCB29084A655F9A4F9F613BD22C8C03FB4A0F8840148CC6543B4CCACE'),
    @("$DgVoodooDir\MS\x86\D3D8.dll", 'B146E52AB045CE870174CA888A14C3E40B43CF3C7F3C4321737066B63DB5FF93'),
    @("$DgVoodooDir\dgVoodoo.conf", '45CC0EB8E6ED4F067ACA1B2E4AC1268DFBD164BBBD06D264C53E8A60642C4DBF'))) {
  if ((Get-FileHash -LiteralPath $file[0] -Algorithm SHA256).Hash -ne $file[1]) {
    throw "Not the expected official file: $($file[0])"
  }
}

if (-not (Select-String -Path "$repo\build\ffxi-helper\CMakeCache.txt" -Pattern '^CMAKE_BUILD_TYPE:.*=Release$' -Quiet)) {
  throw 'build\ffxi-helper is not a Release build.'
}

Push-Location $repo
try {
  $changes = git status --porcelain
  if ($LASTEXITCODE -ne 0 -or $changes) { throw 'Commit or remove all changes first.' }
  $commit = git rev-parse --short=9 HEAD
  if ($LASTEXITCODE -ne 0) { throw 'Could not read the commit.' }

  # Builds only what is out of date, so the addon and the helper always match.
  cmake --build build/ffxi-helper
  if ($LASTEXITCODE -ne 0) { throw 'The helper is out of date. Build it in an x64 prompt first.' }
  cmake --build --preset clang-x86-release --target ffxi
  if ($LASTEXITCODE -ne 0) { throw 'The addon build failed.' }
} finally {
  Pop-Location
}

$addon = "$repo\build32\Release\renodx-ffxi.addon32"
$version = (Get-Item $addon).VersionInfo.FileVersion
# The zip name never changes, because the download link depends on it.
$stage = "$repo\build32\ffxi-release\renodx-ffxi"
if (Test-Path $stage) { Remove-Item $stage -Recurse -Force }
New-Item -ItemType Directory -Path $stage | Out-Null
Copy-Item -Destination $stage -LiteralPath @(
  $addon,
  "$repo\build\ffxi-helper\renodx-ffxi-helper.exe",
  $DlssDll,
  "$FsrDir\amd_fidelityfx_loader_dx12.dll",
  "$FsrDir\amd_fidelityfx_upscaler_dx12.dll",
  "$DgVoodooDir\MS\x86\D3D8.dll",
  "$PSScriptRoot\renodx-ffxi-install.txt",
  "$PSScriptRoot\renodx-ffxi-notices.txt",
  "$PSScriptRoot\renodx-ffxi-nvidia-license.txt")

# The hash check above fixes the line numbers. Dithering is also a [GlideExt] key, so a search by name is not enough.
$conf = [System.IO.File]::ReadAllLines("$DgVoodooDir\dgVoodoo.conf")
foreach ($change in @(
    @(27, 'OutputAPI', 'd3d12_fl12_0'),
    @(30, 'FullScreenMode', 'false'),
    @(120, 'PresentationModel', 'flip_discard'),
    @(202, 'VRAM', '4096'),
    @(215, 'dgVoodooWatermark', 'false'),
    @(320, 'Dithering', 'disabled'),
    @(323, 'Default3DRenderFormat', 'argb16161616'))) {
  $line, $key, $value = $change
  if ($conf[$line - 1] -notmatch "^$key\s*= ") { throw "Line $line of dgVoodoo.conf is not $key." }
  $conf[$line - 1] = $Matches[0] + $value
}
[System.IO.File]::WriteAllLines("$stage\dgVoodoo.conf", $conf)
[System.IO.File]::WriteAllLines("$stage\renodx-ffxi-version.txt", @('RenoDX for Final Fantasy XI', "Version: $version", "Commit: $commit"))

# No released file may contain a local path. Latin-1 keeps every byte, so this also finds UTF-16 text.
$latin1 = [System.Text.Encoding]::GetEncoding(28591)
foreach ($file in Get-ChildItem $stage) {
  $content = $latin1.GetString([System.IO.File]::ReadAllBytes($file.FullName))
  foreach ($path in @(':\Users\', ':/Users/', $env:USERPROFILE, $repo, $repo.Replace('\', '/'))) {
    foreach ($text in @($path, $latin1.GetString([System.Text.Encoding]::Unicode.GetBytes($path)))) {
      if ($content.IndexOf($text, [System.StringComparison]::OrdinalIgnoreCase) -ge 0) {
        throw "Local path in $($file.Name)."
      }
    }
  }
}

Compress-Archive -Path "$stage\*" -DestinationPath "$stage.zip" -Force
Remove-Item $stage -Recurse -Force
"Version: $version"
"Commit: $commit"
"SHA-256: $((Get-FileHash "$stage.zip" -Algorithm SHA256).Hash)"
