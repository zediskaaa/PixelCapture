# Builds the release, runs the unit tests, and creates dist\PixelCapture (portable) and the installer.
param([switch]$SkipTests)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
& "$PSScriptRoot\build.ps1" -Config release -Test:(-not $SkipTests)
. "$PSScriptRoot\env.ps1"

$bin = "$root\build\release\bin"
$stage = "$root\dist\PixelCapture"
if (Test-Path $stage) { Remove-Item -Recurse -Force $stage }
New-Item -ItemType Directory -Force $stage, "$stage\licenses" | Out-Null
Copy-Item "$bin\PixelCapture.exe", "$bin\pixelcapture-cli.exe", "$bin\*.dll" $stage
Copy-Item -Recurse "$bin\platforms", "$bin\imageformats", "$bin\camera" $stage

# The Visual C++ runtime travels with the application, so nothing else has to be installed.
$crt = Get-ChildItem "$env:VCToolsRedistDir\x64" -Directory -Filter 'Microsoft.VC*.CRT' | Select-Object -First 1
if (-not $crt) { throw 'The Visual C++ runtime files were not found' }
foreach ($dll in 'msvcp140', 'msvcp140_1', 'msvcp140_2', 'msvcp140_atomic_wait', 'vcruntime140', 'vcruntime140_1') {
    Copy-Item "$($crt.FullName)\$dll.dll" $stage
}

Copy-Item "$root\LICENSE" "$stage\LICENSE.txt"
Copy-Item "$root\THIRD_PARTY.md" "$stage\licenses"
$share = "$root\vcpkg_installed\x64-windows-release\share"
foreach ($p in 'amd-amf', 'brotli', 'bzip2', 'dav1d', 'double-conversion', 'fastfeat', 'ffmpeg', 'ffnvcodec', 'freetype', 'harfbuzz',
               'libjpeg-turbo', 'libpng', 'libvpl', 'md4c', 'pcre2', 'qtbase', 'svt-av1', 'x264', 'x265', 'zlib') {
    Copy-Item "$share\$p\copyright" "$stage\licenses\$p.txt"
}

$iscc = "$env:LOCALAPPDATA\Programs\Inno Setup 6\ISCC.exe", "${env:ProgramFiles(x86)}\Inno Setup 6\ISCC.exe" | Where-Object { Test-Path $_ } | Select-Object -First 1
if (-not $iscc) { throw 'Inno Setup 6 is missing. Run scripts\setup.ps1 -InstallTools' }
$version = (Get-Content "$root\vcpkg.json" -Raw | ConvertFrom-Json).version
& $iscc /Qp "/DAppVersion=$version" "$root\installer\PixelCapture.iss"
if ($LASTEXITCODE -ne 0) { throw 'The installer could not be built' }
$setup = Get-Item "$root\dist\PixelCapture-$version-setup.exe"
Write-Host "Created $($setup.FullName) ($([math]::Round($setup.Length / 1MB, 1)) MB)"
