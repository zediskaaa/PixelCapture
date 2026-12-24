# Installs what is needed to build PixelCapture. Safe to run again; finished steps are skipped.
#   -InstallTools   also installs missing tools (Build Tools, Git, Inno Setup) with winget
param([switch]$InstallTools)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent

function Install-Tool([string]$Name, [string]$Id, [string]$Override) {
    if (-not $InstallTools) { throw "$Name is missing. Install it, or run: scripts\setup.ps1 -InstallTools" }
    $arguments = @('install', '--id', $Id, '--exact', '--accept-source-agreements', '--accept-package-agreements')
    if ($Override) { $arguments += @('--override', $Override) }
    & winget @arguments
    if ($LASTEXITCODE -ne 0) { throw "winget could not install $Name" }
}

$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vs = if (Test-Path $vswhere) { & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath }
if (-not $vs) {
    Install-Tool 'Visual Studio Build Tools 2022' 'Microsoft.VisualStudio.2022.BuildTools' `
        '--passive --wait --add Microsoft.VisualStudio.Workload.VCTools --add Microsoft.VisualStudio.Component.Windows11SDK.22621 --includeRecommended'
}
if (-not (Get-Command git -ErrorAction SilentlyContinue)) { Install-Tool 'Git' 'Git.Git'; $env:PATH += ";$env:ProgramFiles\Git\cmd" }
$iscc = "$env:LOCALAPPDATA\Programs\Inno Setup 6\ISCC.exe", "${env:ProgramFiles(x86)}\Inno Setup 6\ISCC.exe" | Where-Object { Test-Path $_ }
if (-not $iscc) {
    if ($InstallTools) { Install-Tool 'Inno Setup' 'JRSoftware.InnoSetup' }
    else { Write-Warning 'Inno Setup 6 is missing. It is only needed for scripts\package.ps1.' }
}

if (-not $env:VCPKG_ROOT) { $env:VCPKG_ROOT = 'C:\vcpkg' }
if (-not (Test-Path "$env:VCPKG_ROOT\vcpkg.exe")) {
    if (-not (Test-Path "$env:VCPKG_ROOT\.git")) {
        git clone https://github.com/microsoft/vcpkg.git $env:VCPKG_ROOT
        if ($LASTEXITCODE -ne 0) { throw 'vcpkg could not be downloaded' }
    }
    & "$env:VCPKG_ROOT\bootstrap-vcpkg.bat" -disableMetrics
    if ($LASTEXITCODE -ne 0) { throw 'vcpkg could not be prepared' }
}

. "$PSScriptRoot\env.ps1"
Write-Host 'Building Qt and FFmpeg. The first run takes 15 to 60 minutes, later runs use the cache.'
& "$env:VCPKG_ROOT\vcpkg.exe" install --x-manifest-root=$root --x-install-root="$root\vcpkg_installed" `
    --triplet=x64-windows-release --host-triplet=x64-windows-release --disable-metrics
if ($LASTEXITCODE -ne 0) { throw 'Dependencies could not be built. See the log named above.' }
Write-Host 'Ready. Next: scripts\build.ps1'
